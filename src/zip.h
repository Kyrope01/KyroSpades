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

#ifndef ZIP_H
#define ZIP_H

#include <stddef.h>

/* Extracts a zip archive into `dest_dir`.

   The release archives the updater downloads are plain zip files, so the
   game needs to be able to unpack them. Only the two methods that matter
   are supported: stored (0) and deflate (8), which is what `zip -9`
   produces and what libdeflate decompresses.

   Entries with an absolute path or with ".." in them are rejected: an
   archive must never be able to write outside the directory it is
   extracted into.

   Returns 0 on success and a negative value on failure, with a human
   readable reason in `err`. */
int zip_extract(const char* zip_path, const char* dest_dir, char* err, size_t err_size);

#endif
