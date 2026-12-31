/*
	Copyright (c) 2017-2020 ByteBit

	This file is part of KyroSpades.

	KyroSpades is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.

	KyroSpades is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with KyroSpades.  If not, see <http://www.gnu.org/licenses/>.
*/

#include "zip.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#ifdef _WIN32
	#define _CRT_NONSTDC_NO_DEPRECATE
	#define _CRT_SECURE_NO_WARNINGS
	#include <direct.h>
	#include <io.h>
#else
	#include <sys/stat.h>
	#include <sys/types.h>
	#include <unistd.h>
#endif

#include <libdeflate.h>

#define ZIP_SIGNATURE_END_OF_CENTRAL_DIRECTORY 0x06054b50u
#define ZIP_SIGNATURE_CENTRAL_DIRECTORY 0x02014b50u
#define ZIP_SIGNATURE_LOCAL_FILE 0x04034b50u

#define ZIP_METHOD_STORED 0
#define ZIP_METHOD_DEFLATE 8

/* An archive entry never needs to be bigger than this. */
#define ZIP_MAX_ENTRY_SIZE ((size_t)512 * 1024 * 1024)

static void zip_set_error(char* err, size_t err_size, const char* fmt, ...) {
	if(!err || err_size == 0)
		return;
	va_list args;
	va_start(args, fmt);
	vsnprintf(err, err_size, fmt, args);
	va_end(args);
}

static unsigned int zip_read_u16(const unsigned char* p) {
	return (unsigned int) p[0] | ((unsigned int) p[1] << 8);
}

static unsigned int zip_read_u32(const unsigned char* p) {
	return (unsigned int) p[0] | ((unsigned int) p[1] << 8) | ((unsigned int) p[2] << 16) | ((unsigned int) p[3] << 24);
}

/* Creates every directory along `path`, including the last one. */
/* Whether the character separates the parts of a path. A backslash only
   does so on Windows; everywhere else it is an ordinary character in a
   file name, so "a\..\b" is one file name there and not a walk out of
   the directory. */
static int zip_is_separator(char c) {
	if(c == '/')
		return 1;
#ifdef _WIN32
	if(c == '\\')
		return 1;
#endif
	return 0;
}

static int zip_make_directories(const char* path) {
	char buffer[1024];
	size_t length = strlen(path);
	if(length == 0 || length >= sizeof(buffer))
		return -1;
	memcpy(buffer, path, length + 1);

	for(size_t i = 1; i < length; i++) {
		if(!zip_is_separator(buffer[i]))
			continue;
		char saved = buffer[i];
		buffer[i] = 0;
#ifdef _WIN32
		_mkdir(buffer);
#else
		mkdir(buffer, 0755);
#endif
		buffer[i] = saved;
	}

	/* The last component of the path has no slash behind it, so the
	   loop above never reached it. */
#ifdef _WIN32
	_mkdir(buffer);
#else
	mkdir(buffer, 0755);
#endif
	return 0;
}

/* Whether the path contains a component that is exactly "..". A path with
   such a component can walk out of the directory it is meant to stay in.
   "a/../b" is such a path, "a/..b" is not. */
static int zip_path_has_parent_component(const char* path) {
	if(!path)
		return 0;
	size_t length = strlen(path);
	size_t start = 0;
	while(start <= length) {
		size_t end = start;
		while(end < length && !zip_is_separator(path[end]))
			end++;
		if(end - start == 2 && path[start] == '.' && path[start + 1] == '.')
			return 1;
		if(end >= length)
			break;
		start = end + 1;
	}
	return 0;
}
/* Rejects paths that would escape the destination directory. */
static int zip_path_is_safe(const char* name) {
	if(!name || !*name)
		return 0;
	if(name[0] == '/' || name[0] == '\\')
		return 0;
	if(zip_path_has_parent_component(name))
		return 0;
#ifdef _WIN32
	/* On Windows a drive letter would also escape, and a backslash is a
	   separator. On the other systems both are ordinary characters in a
	   file name, and refusing them would reject archives that are
	   perfectly safe. */
	if(strlen(name) > 1 && name[1] == ':')
		return 0;
#endif
	return 1;
}

/* Rejects link targets that would escape the destination directory.

   A link is stored in the archive as a path relative to the directory the
   link itself lives in. A relative target without a ".." component can
   only ever point inside the destination, so it is safe. An absolute
   target, or one that walks up, could point anywhere on the disk -- and
   an entry that comes after the link in the archive would then be written
   through it. */
static int zip_link_target_is_safe(const char* target) {
	if(!target || !*target)
		return 0;
	if(target[0] == '/' || target[0] == '\\')
		return 0;
#ifdef _WIN32
	if(strlen(target) > 1 && target[1] == ':')
		return 0;
#endif
	if(zip_path_has_parent_component(target))
		return 0;
	return 1;
}

static int zip_write_file(const char* path, const unsigned char* data, size_t size, unsigned int unix_mode) {
	FILE* file = fopen(path, "wb");
	if(!file)
		return -1;
	if(size > 0 && fwrite(data, 1, size, file) != size) {
		fclose(file);
		return -1;
	}
	if(fclose(file) != 0)
		return -1;

#ifndef _WIN32
	/* Keep the permissions the archive recorded, so that the extracted
	   executable stays executable. */
	if(unix_mode)
		chmod(path, (mode_t) (unix_mode & 0777));
#else
	(void) unix_mode;
#endif
	return 0;
}

#ifndef _WIN32
static int zip_write_symlink(const char* path, const char* target) {
	remove(path);
	if(symlink(target, path) != 0)
		return -1;
	return 0;
}
#endif

int zip_extract(const char* zip_path, const char* dest_dir, char* err, size_t err_size) {
	if(!zip_path || !dest_dir) {
		zip_set_error(err, err_size, "invalid arguments");
		return -1;
	}

	FILE* file = fopen(zip_path, "rb");
	if(!file) {
		zip_set_error(err, err_size, "could not open '%s'", zip_path);
		return -1;
	}

	if(fseek(file, 0, SEEK_END) != 0) {
		fclose(file);
		zip_set_error(err, err_size, "could not read '%s'", zip_path);
		return -1;
	}
	long file_size = ftell(file);
	if(file_size < 22) {
		fclose(file);
		zip_set_error(err, err_size, "'%s' is not a zip archive", zip_path);
		return -1;
	}

	/* The end of central directory record sits at the end of the file,
	   followed by an optional comment of up to 64 KB. */
	long search_start = file_size - 22 - 65535;
	if(search_start < 0)
		search_start = 0;
	long search_length = file_size - search_start;

	unsigned char* tail = (unsigned char*) malloc((size_t) search_length);
	if(!tail) {
		fclose(file);
		zip_set_error(err, err_size, "out of memory");
		return -1;
	}
	if(fseek(file, search_start, SEEK_SET) != 0 || fread(tail, 1, (size_t) search_length, file) != (size_t) search_length) {
		free(tail);
		fclose(file);
		zip_set_error(err, err_size, "could not read '%s'", zip_path);
		return -1;
	}

	long end_offset = -1;
	/* The end of central directory record is followed by the comment of
	   the archive, and that comment reaches to the end of the file. A
	   signature that lies somewhere else -- inside the comment, for
	   example -- would name a record whose length does not add up, so
	   it is not the record of this archive.

	   The file is searched from the front, so that a record that was
	   planted inside the comment cannot take the place of the real
	   one: the real one comes first. A record is only taken when the
	   directory it names also ends where the record begins. */
	for(long i = 0; i + 22 <= search_length; i++) {
		if(zip_read_u32(tail + i) != ZIP_SIGNATURE_END_OF_CENTRAL_DIRECTORY)
			continue;

		unsigned int comment_length = zip_read_u16(tail + i + 20);
		if(i + 22 + (long) comment_length != search_length)
			continue;

		long record_position = search_start + i;
		unsigned int directory_size = zip_read_u32(tail + i + 12);
		unsigned int directory_offset = zip_read_u32(tail + i + 16);
		if((long) directory_offset + (long) directory_size != record_position)
			continue;

		end_offset = i;
		break;
	}
	if(end_offset < 0) {
		free(tail);
		fclose(file);
		zip_set_error(err, err_size, "'%s' is not a zip archive", zip_path);
		return -1;
	}

	unsigned int entry_count = zip_read_u16(tail + end_offset + 10);
	unsigned int directory_size = zip_read_u32(tail + end_offset + 12);
	unsigned int directory_offset = zip_read_u32(tail + end_offset + 16);
	free(tail);

	if(directory_size == 0 && entry_count == 0) {
		fclose(file);
		zip_set_error(err, err_size, "'%s' is empty", zip_path);
		return -1;
	}
	if(directory_size > ZIP_MAX_ENTRY_SIZE) {
		fclose(file);
		zip_set_error(err, err_size, "the archive directory is too large");
		return -1;
	}
	if(entry_count == 0xFFFF) {
		/* The real number of entries is in the ZIP64 record, which
		   is not read. Guessing would install an incomplete build. */
		fclose(file);
		zip_set_error(err, err_size, "'%s' uses ZIP64, which is not supported", zip_path);
		return -1;
	}

	unsigned char* directory = (unsigned char*) malloc(directory_size);
	if(!directory) {
		fclose(file);
		zip_set_error(err, err_size, "out of memory");
		return -1;
	}
	if(fseek(file, (long) directory_offset, SEEK_SET) != 0 || fread(directory, 1, directory_size, file) != directory_size) {
		free(directory);
		fclose(file);
		zip_set_error(err, err_size, "could not read the archive directory");
		return -1;
	}

	struct libdeflate_decompressor* decompressor = libdeflate_alloc_decompressor();
	if(!decompressor) {
		free(directory);
		fclose(file);
		zip_set_error(err, err_size, "out of memory");
		return -1;
	}

	int result = 0;
	size_t position = 0;
	unsigned int handled = 0;

	while(handled < entry_count && position + 46 <= directory_size) {
		const unsigned char* header = directory + position;
		if(zip_read_u32(header) != ZIP_SIGNATURE_CENTRAL_DIRECTORY) {
			zip_set_error(err, err_size, "'%s' has a damaged archive directory", zip_path);
			result = -1;
			break;
		}

		unsigned int made_by = zip_read_u16(header + 4);
		unsigned int method = zip_read_u16(header + 10);
		unsigned int compressed_size = zip_read_u32(header + 20);
		unsigned int uncompressed_size = zip_read_u32(header + 24);
		unsigned int name_length = zip_read_u16(header + 28);
		unsigned int extra_length = zip_read_u16(header + 30);
		unsigned int comment_length = zip_read_u16(header + 32);
		unsigned int external_attributes = zip_read_u32(header + 38);
		unsigned int local_offset = zip_read_u32(header + 42);

		if(position + 46 + name_length > directory_size) {
			zip_set_error(err, err_size, "'%s' has a damaged archive directory", zip_path);
			result = -1;
			break;
		}

		char name[512];
		if(name_length >= sizeof(name)) {
			zip_set_error(err, err_size, "an archive entry has an unusable name");
			result = -1;
			break;
		}
		memcpy(name, header + 46, name_length);
		name[name_length] = 0;

		position += 46 + name_length + extra_length + comment_length;
		handled++;

		if(!zip_path_is_safe(name)) {
			zip_set_error(err, err_size, "the archive contains an unsafe path: %s", name);
			result = -1;
			break;
		}

		/* The Unix mode lives in the upper half of the external
		   attributes when the archive was made on a Unix system. */
		unsigned int unix_mode = 0;
		if((made_by >> 8) == 3)
			unix_mode = (external_attributes >> 16) & 0xffff;

		char path[1024];
		int path_length = snprintf(path, sizeof(path), "%s/%s", dest_dir, name);
		if(path_length < 0 || (size_t) path_length >= sizeof(path)) {
			zip_set_error(err, err_size, "an archive entry has an unusable path: %s", name);
			result = -1;
			break;
		}

		/* A backslash is a separator only on Windows. On the other
		   systems it is an ordinary character in a file name, and a
		   file whose name ends in one is a file, not a directory. */
		int is_directory = name_length > 0 && zip_is_separator(name[name_length - 1]);
		if(is_directory || (unix_mode & 0xf000) == 0x4000) {
			if(zip_make_directories(path) != 0) {
				zip_set_error(err, err_size, "could not create '%s'", path);
				result = -1;
				break;
			}
			continue;
		}

		/* The local file header holds the real sizes and the extra
		   fields, which may differ from the central directory. */
		unsigned char local_header[30];
		if(fseek(file, (long) local_offset, SEEK_SET) != 0 || fread(local_header, 1, sizeof(local_header), file) != sizeof(local_header) || zip_read_u32(local_header) != ZIP_SIGNATURE_LOCAL_FILE) {
			zip_set_error(err, err_size, "the archive entry '%s' is damaged", name);
			result = -1;
			break;
		}
		unsigned int local_name_length = zip_read_u16(local_header + 26);
		unsigned int local_extra_length = zip_read_u16(local_header + 28);
		long data_offset = (long) local_offset + 30 + local_name_length + local_extra_length;
		if(local_offset > (unsigned long) file_size || data_offset < 30
		   || (unsigned long) data_offset > (unsigned long) file_size
		   || (unsigned long) compressed_size > (unsigned long) file_size - (unsigned long) data_offset) {
			zip_set_error(err, err_size, "the archive entry '%s' runs past the end of the archive", name);
			result = -1;
			break;
		}

		if(compressed_size > ZIP_MAX_ENTRY_SIZE || uncompressed_size > ZIP_MAX_ENTRY_SIZE) {
			zip_set_error(err, err_size, "the archive entry '%s' is too large", name);
			result = -1;
			break;
		}

		unsigned char* compressed = NULL;
		unsigned char* plain = NULL;

		if(method == ZIP_METHOD_STORED) {
			/* A stored entry is not compressed, so the two sizes
			   have to be the same. When they are not, the
			   directory lies about the entry, and the file that
			   comes out would not be the file that went in. */
			if(compressed_size != uncompressed_size) {
				zip_set_error(err, err_size, "the archive entry '%s' has a wrong size", name);
				result = -1;
				break;
			}
		} else if(method != ZIP_METHOD_DEFLATE) {
			zip_set_error(err, err_size, "the archive entry '%s' uses an unsupported compression method", name);
			result = -1;
			break;
		}

		/* Allocate even for a zero-length entry: libdeflate is handed these
		   buffers with a zero length, and a NULL pointer there is not part of
		   its contract. */
		{
			compressed = (unsigned char*) malloc(compressed_size > 0 ? compressed_size : 1);
			if(!compressed) {
				zip_set_error(err, err_size, "out of memory");
				result = -1;
				break;
			}
			if(compressed_size > 0 && (fseek(file, data_offset, SEEK_SET) != 0 || fread(compressed, 1, compressed_size, file) != compressed_size)) {
				free(compressed);
				zip_set_error(err, err_size, "could not read the archive entry '%s'", name);
				result = -1;
				break;
			}
		}

		plain = (unsigned char*) malloc(uncompressed_size > 0 ? uncompressed_size : 1);
		if(!plain) {
			free(compressed);
			zip_set_error(err, err_size, "out of memory");
			result = -1;
			break;
		}

		if(method == ZIP_METHOD_DEFLATE) {
			size_t actual_size = 0;
			enum libdeflate_result decompress_result = libdeflate_deflate_decompress(decompressor, compressed, compressed_size, plain, uncompressed_size, &actual_size);
			if(decompress_result != LIBDEFLATE_SUCCESS || actual_size != uncompressed_size) {
				free(compressed);
				free(plain);
				zip_set_error(err, err_size, "could not decompress the archive entry '%s'", name);
				result = -1;
				break;
			}
		} else if(uncompressed_size > 0) {
			memcpy(plain, compressed, uncompressed_size);
		}

		free(compressed);

		/* Create the directory the entry lives in. */
		char* slash = strrchr(path, '/');
		if(slash) {
			*slash = 0;
			zip_make_directories(path);
			*slash = '/';
		}

		int is_symlink = (unix_mode & 0xf000) == 0xa000;
#ifndef _WIN32
		if(is_symlink) {
			/* A symlink entry stores its target as the file content. */
			if(uncompressed_size >= 512) {
				/* A target that does not fit cannot be checked
				   properly, so it is refused rather than cut. */
				free(plain);
				zip_set_error(err, err_size, "the archive entry '%s' has an unusable link target", name);
				result = -1;
				break;
			}
			char target[512];
			size_t target_length = plain ? uncompressed_size : 0;
			if(target_length > 0)
				memcpy(target, plain, target_length);
			target[target_length] = 0;
			free(plain);

			/* A link that points out of the destination would let a
			   later entry in the same archive be written through it,
			   straight to some other place on the disk. Only a
			   relative target that never walks up is safe. */
			if(!zip_link_target_is_safe(target)) {
				zip_set_error(err, err_size, "the archive contains an unsafe link: %s", name);
				result = -1;
				break;
			}

			if(zip_write_symlink(path, target) != 0) {
				zip_set_error(err, err_size, "could not create the link '%s'", path);
				result = -1;
				break;
			}
			continue;
		}
#else
		if(is_symlink) {
			/* Windows has no symlinks in the archives we build. */
			free(plain);
			continue;
		}
#endif

		int write_result = zip_write_file(path, plain, uncompressed_size, unix_mode);
		free(plain);
		if(write_result != 0) {
			zip_set_error(err, err_size, "could not write '%s'", path);
			result = -1;
			break;
		}
	}

	libdeflate_free_decompressor(decompressor);
	free(directory);
	fclose(file);

	if(result == 0 && handled == 0) {
		zip_set_error(err, err_size, "'%s' contains no usable entries", zip_path);
		return -1;
	}
	if(result == 0 && handled != entry_count) {
		/* The directory says there are more entries than there are.
		   Installing a part of the build would give a game without
		   some of its files and no hint that anything is missing. */
		zip_set_error(err, err_size, "'%s' has a damaged archive directory (%u of %u entries)", zip_path, handled, entry_count);
		return -1;
	}
	if(result == 0 && position != directory_size) {
		/* The directory holds more entries than the record says. The
		   extra ones are not part of the archive, and the record is
		   what says how the archive was made. */
		zip_set_error(err, err_size, "'%s' has a damaged archive directory (%u entries were expected)", zip_path, entry_count);
		return -1;
	}
	return result;
}
