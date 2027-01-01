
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

#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "common.h"
#include "glx.h"
#include "file.h"
#include "hashtable.h"
#include "font.h"
#include "stb_truetype.h"
#include "utils.h"

/* Codepoint ranges to bake. Latin-1 plus common symbol blocks so chat
   like "☆" (U+2606) and arrows render properly. */
static const struct { int first; int count; } font_ranges[] = {
	{ 0x0020, 0x00E0 }, /* Basic Latin + Latin-1 Supplement */
	{ 0x2000, 0x0070 }, /* General Punctuation */
	{ 0x2070, 0x0030 }, /* Super/Subscripts */
	{ 0x20A0, 0x0030 }, /* Currency */
	{ 0x2100, 0x0050 }, /* Letterlike */
	{ 0x2150, 0x0040 }, /* Number Forms */
	{ 0x2190, 0x0070 }, /* Arrows */
	{ 0x2200, 0x0100 }, /* Mathematical */
	{ 0x2300, 0x0100 }, /* Misc Technical */
	{ 0x2500, 0x0080 }, /* Box Drawing */
	{ 0x2580, 0x0020 }, /* Block Elements */
	{ 0x25A0, 0x0060 }, /* Geometric Shapes */
	{ 0x2600, 0x0100 }, /* Misc Symbols (incl. ☆ U+2606) */
	{ 0x2700, 0x00C0 }, /* Dingbats */
	{ 0x2B00, 0x0100 }, /* Misc Symbols and Arrows */
};
#define FONT_RANGE_COUNT ((int)(sizeof(font_ranges) / sizeof(font_ranges[0])))

/* Every other letter is drawn when it is first needed, into a second texture
   of the same font and size: from the selected font, else from Fixedsys (it has
   Cyrillic, Greek, Polish and the shaped Arabic letters), else from
   unifont.bin: GNU Unifont's Chinese, Japanese and Korean, one 16x16 bitmap
   of 32 bytes each, in the order of these ranges. */
static const struct { int first; int count; } unifont_ranges[] = {
	{ 0x3000, 0x0100 }, /* CJK punctuation, Hiragana, Katakana */
	{ 0x3130, 0x0060 }, /* Hangul Compatibility Jamo */
	{ 0x4E00, 0x5200 }, /* CJK Unified Ideographs */
	{ 0xAC00, 0x2BA4 }, /* Hangul Syllables */
	{ 0xFF00, 0x0060 }, /* Fullwidth forms */
};
#define UNIFONT_RANGE_COUNT ((int)(sizeof(unifont_ranges) / sizeof(unifont_ranges[0])))
#define FONT_EXTRA_CELLS 16   /* to a side of the texture */
#define FONT_EXTRA_GLYPHS (FONT_EXTRA_CELLS * FONT_EXTRA_CELLS)

struct font_extra {
	GLuint texture_id;
	int cell, size;
	int count;
	unsigned generation; /* changes when the texture is begun anew */
	struct font_extra_glyph {
		unsigned cp;
		int w, h;
		float xoff, yoff, advance;
	} glyphs[FONT_EXTRA_GLYPHS];
};

/* The glyph geometry of a string is uploaded to the GPU on every frame.
   One glyph takes 12 floats in each array: six vertices of two floats
   each, for the positions and for the texture coordinates. */
#define FONT_BUFFER_FLOATS (2048 * 8)
static float* font_vertex_buffer;
/* Normalised [0,1] texture coordinates. They used to be fixed point shorts
   scaled by 8192 with a matching GL_TEXTURE matrix; that matrix is per-context
   global state, so leaving it installed silently divided the texture
   coordinates of every other textured draw in the frame. */
static float* font_coords_buffer;
/* One buffer holds the vertices and the coordinates of a string back to
   back, so the whole string reaches the GPU in a single glBufferData
   call instead of a buffer store plus two buffer updates. */
static float* font_upload_buffer;
static enum font_type font_current_type = FONT_FIXEDSYS;

static void* font_data_fixedsys;
static void* font_data_smallfnt;
static void* font_data_fantasy;
static unsigned char* font_data_unifont; /* NULL: not installed */

static HashTable fonts_backed;

struct __attribute__((packed)) font_backed_id {
	enum font_type type;
	float size;
};

struct font_backed_data {
	struct font_backed_id id;
	stbtt_packedchar* cdata;
	int range_offset[FONT_RANGE_COUNT];
	int total_chars;
	GLuint texture_id;
	int w, h;
	struct font_extra* extra;
};

/* The atlas cache is bounded. The HUD asks for a handful of sizes, but
   nothing stops a caller from asking for a new one every frame, and
   every atlas costs a texture and a packed glyph table. The least
   recently used atlas is dropped once the cache is full. */
#define FONT_CACHE_MAX 32
static struct font_backed_data* font_cache_order[FONT_CACHE_MAX];
static int font_cache_count;

void font_init() {
	font_vertex_buffer = malloc(FONT_BUFFER_FLOATS * sizeof(float));
	CHECK_ALLOCATION_ERROR(font_vertex_buffer)
	font_coords_buffer = malloc(FONT_BUFFER_FLOATS * sizeof(float));
	CHECK_ALLOCATION_ERROR(font_coords_buffer)
	font_upload_buffer = malloc(FONT_BUFFER_FLOATS * 2 * sizeof(float));
	CHECK_ALLOCATION_ERROR(font_upload_buffer)

	font_data_fixedsys = file_load("fonts/Fixedsys.ttf");
	CHECK_ALLOCATION_ERROR(font_data_fixedsys)
	font_data_smallfnt = file_load("fonts/Terminal.ttf");
	CHECK_ALLOCATION_ERROR(font_data_smallfnt)
	font_data_fantasy  = file_load("fonts/ft88.ttf");
	CHECK_ALLOCATION_ERROR(font_data_fantasy)
	if(file_exists("fonts/unifont.bin")) {
		int expected = 0;
		for(int i = 0; i < UNIFONT_RANGE_COUNT; i++) expected += unifont_ranges[i].count * 32;
		if(file_size("fonts/unifont.bin") == expected)
			font_data_unifont = file_load("fonts/unifont.bin");
	}

	font_cache_count = 0;
	ht_setup(&fonts_backed, sizeof(struct font_backed_id), sizeof(struct font_backed_data), 8);
}

void font_select(enum font_type type) {
	font_current_type = type;
}

/* Decode one codepoint, advance s. Returns 0 at terminator, 0xFFFD on
   malformed bytes (and advances 1 byte to make progress). */
static unsigned font_utf8_next(const char** s) {
	const unsigned char* p = (const unsigned char*)*s;
	unsigned c = *p;
	if(c == 0) return 0;
	if(c < 0x80) { *s = (const char*)(p + 1); return c; }
	int extra; unsigned cp;
	if((c & 0xE0) == 0xC0)      { cp = c & 0x1F; extra = 1; }
	else if((c & 0xF0) == 0xE0) { cp = c & 0x0F; extra = 2; }
	else if((c & 0xF8) == 0xF0) { cp = c & 0x07; extra = 3; }
	else                        { *s = (const char*)(p + 1); return 0xFFFD; }
	p++;
	for(int i = 0; i < extra; i++) {
		if((p[i] & 0xC0) != 0x80) { *s = (const char*)p; return 0xFFFD; }
		cp = (cp << 6) | (p[i] & 0x3F);
	}
	*s = (const char*)(p + extra);
	return cp;
}

static int font_glyph_index(struct font_backed_data* f, unsigned cp) {
	for(int i = 0; i < FONT_RANGE_COUNT; i++) {
		int first = font_ranges[i].first;
		int cnt   = font_ranges[i].count;
		if((int)cp >= first && (int)cp < first + cnt)
			return f->range_offset[i] + ((int)cp - first);
	}
	return -1;
}

static void font_extra_free(struct font_extra* e) {
	if(!e) return;
	glDeleteTextures(1, &e->texture_id);
	free(e);
}

static struct font_extra* font_extra_create(float h) {
	int max_size = 0;
	glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_size);
	struct font_extra* e = calloc(1, sizeof(*e));
	CHECK_ALLOCATION_ERROR(e)
	e->cell = (int)ceilf(h * 1.25F) + 2;
	e->size = e->cell * FONT_EXTRA_CELLS;
	if(e->size > max_size) { /* (letters 100 px high on a very old driver) */
		free(e);
		return NULL;
	}
	glGenTextures(1, &e->texture_id);
	glBindTexture(GL_TEXTURE_2D, e->texture_id);
#ifdef GLX_PROGRAMMABLE
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, e->size, e->size, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
#else
	glTexImage2D(GL_TEXTURE_2D, 0, GL_ALPHA, e->size, e->size, 0, GL_ALPHA, GL_UNSIGNED_BYTE, NULL);
#endif
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glBindTexture(GL_TEXTURE_2D, 0);
	return e;
}

static const unsigned char* unifont_find(unsigned cp) {
	const unsigned char* p = font_data_unifont;
	for(int i = 0; p && i < UNIFONT_RANGE_COUNT; i++) {
		unsigned first = (unsigned)unifont_ranges[i].first, count = (unsigned)unifont_ranges[i].count;
		if(cp >= first && cp < first + count)
			return p + (cp - first) * 32;
		p += count * 32;
	}
	return NULL;
}

/* A 16x16 bitmap as coverage of size x size, by area: at 16, 32, ... the
   pixels are the font's own. */
static void unifont_scale(const unsigned char* bits, unsigned char* out, int size, int stride) {
	float step = 16.0F / size;
	for(int y = 0; y < size; y++) {
		for(int x = 0; x < size; x++) {
			float x0 = x * step, x1 = x0 + step, y0 = y * step, y1 = y0 + step, sum = 0.0F;
			for(int j = (int)y0; j < 16 && j < y1; j++) {
				unsigned row = (unsigned)bits[j * 2] << 8 | bits[j * 2 + 1];
				for(int i = (int)x0; i < 16 && i < x1; i++)
					if(row >> (15 - i) & 1)
						sum += (fminf(x1, i + 1) - fmaxf(x0, i)) * (fminf(y1, j + 1) - fmaxf(y0, j));
			}
			out[y * stride + x] = (unsigned char)(fminf(sum / (step * step), 1.0F) * 255.0F + 0.5F);
		}
	}
}

static void* font_file(enum font_type type);

/* An Arabic letter that stands alone has a code of its own among the shaped
   ones. Fixedsys has it only as the plain letter, which looks the same. */
static const unsigned short arabic_alone[] = {
	0xFE80, 0xFE81, 0xFE83, 0xFE85, 0xFE87, 0xFE89, 0xFE8D, 0xFE8F, 0xFE93, 0xFE95, 0xFE99, 0xFE9D,
	0xFEA1, 0xFEA5, 0xFEA9, 0xFEAB, 0xFEAD, 0xFEAF, 0xFEB1, 0xFEB5, 0xFEB9, 0xFEBD, 0xFEC1, 0xFEC5,
	0xFEC9, 0xFECD, 0xFED1, 0xFED5, 0xFED9, 0xFEDD, 0xFEE1, 0xFEE5, 0xFEE9, 0xFEED, 0xFEEF, 0xFEF1
};
static unsigned arabic_plain(unsigned cp) {
	for(unsigned i = 0; i < sizeof(arabic_alone) / sizeof(arabic_alone[0]); i++)
		if(arabic_alone[i] == cp)
			return i < 26 ? 0x621 + i : 0x641 + i - 26;
	return cp;
}

/* A letter from outside font_ranges, drawn now if it has not been. NULL if no
   font has it. */
static struct font_extra_glyph* font_extra_find(struct font_backed_data* font, unsigned cp, int* slot) {
	struct font_extra* e = font->extra;
	for(int i = 0; e && i < e->count; i++) {
		if(e->glyphs[i].cp == cp) {
			*slot = i;
			return &e->glyphs[i];
		}
	}

	stbtt_fontinfo info;
	int index = 0;
	enum font_type tries[2] = { font->id.type, FONT_FIXEDSYS };
	for(int i = 0; i < 2 && !index; i++) {
		const unsigned char* file = font_file(tries[i]);
		if(stbtt_InitFont(&info, file, 0))
			index = stbtt_FindGlyphIndex(&info, (int)cp);
		if(!index && arabic_plain(cp) != cp)
			index = stbtt_FindGlyphIndex(&info, (int)arabic_plain(cp));
	}
	const unsigned char* bits = index ? NULL : unifont_find(cp);
	if(!index && !bits)
		return NULL;

	if(!e && !(e = font->extra = font_extra_create(font->id.size)))
		return NULL;
	if(e->count == FONT_EXTRA_GLYPHS) { /* full: the letters in use come back as they are met */
		e->count = 0;
		e->generation++;
	}
	*slot = e->count++;
	struct font_extra_glyph* g = &e->glyphs[*slot];
	memset(g, 0, sizeof(*g));
	g->cp = cp;

	int cell = e->cell;
	unsigned char* bitmap = calloc((size_t)cell * cell, 1);
	CHECK_ALLOCATION_ERROR(bitmap)
	if(index) {
		float scale = stbtt_ScaleForPixelHeight(&info, font->id.size);
		int advance, bearing, x0, y0, x1, y1;
		stbtt_GetGlyphHMetrics(&info, index, &advance, &bearing);
		stbtt_GetGlyphBitmapBox(&info, index, scale, scale, &x0, &y0, &x1, &y1);
		g->w = x1 - x0 < cell - 1 ? x1 - x0 : cell - 1;
		g->h = y1 - y0 < cell - 1 ? y1 - y0 : cell - 1;
		g->xoff = (float)x0;
		g->yoff = (float)y0;
		g->advance = advance * scale;
		if(g->w > 0 && g->h > 0)
			stbtt_MakeGlyphBitmap(&info, bitmap, g->w, g->h, cell, scale, scale, index);
	} else {
		/* (font_find() asks for the small font half as high again) */
		int size = (int)(font->id.size / (font->id.type == FONT_SMALLFNT ? 1.5F : 1.0F) + 0.5F);
		if(size < 1) size = 1;
		g->w = g->h = size;
		g->yoff = -floorf(size * 14.0F / 16.0F + 0.5F);
		g->advance = (float)size;
		unifont_scale(bits, bitmap, size, cell);
	}

	glBindTexture(GL_TEXTURE_2D, e->texture_id);
	int cx = *slot % FONT_EXTRA_CELLS * cell, cy = *slot / FONT_EXTRA_CELLS * cell;
#ifdef GLX_PROGRAMMABLE
	unsigned char* rgba = malloc((size_t)cell * cell * 4);
	CHECK_ALLOCATION_ERROR(rgba)
	memset(rgba, 255, (size_t)cell * cell * 4);
	for(int i = 0; i < cell * cell; i++) rgba[i * 4 + 3] = bitmap[i];
	glTexSubImage2D(GL_TEXTURE_2D, 0, cx, cy, cell, cell, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
	free(rgba);
#else
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	glTexSubImage2D(GL_TEXTURE_2D, 0, cx, cy, cell, cell, GL_ALPHA, GL_UNSIGNED_BYTE, bitmap);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
#endif
	glBindTexture(GL_TEXTURE_2D, 0);
	free(bitmap);
	return g;
}

static bool font_extra_has(const struct font_extra* e, unsigned cp) {
	for(int i = 0; i < e->count; i++)
		if(e->glyphs[i].cp == cp) return true;
	return false;
}

/* Where the next letter of a string goes, and the texture it is in; x moves
   on past it. 0: there is nothing to draw. */
static GLuint font_place(struct font_backed_data* font, unsigned cp, float* x, float* y, stbtt_aligned_quad* q) {
	int idx = font_glyph_index(font, cp);
	if(idx < 0 && cp > 0xFF) {
		int slot;
		struct font_extra_glyph* g = font_extra_find(font, cp, &slot);
		if(g) {
			struct font_extra* e = font->extra;
			q->x0 = floorf(*x + g->xoff + 0.5F);
			q->y0 = floorf(*y + g->yoff + 0.5F);
			q->x1 = q->x0 + g->w;
			q->y1 = q->y0 + g->h;
			q->s0 = (float)(slot % FONT_EXTRA_CELLS * e->cell) / e->size;
			q->t0 = (float)(slot / FONT_EXTRA_CELLS * e->cell) / e->size;
			q->s1 = q->s0 + (float)g->w / e->size;
			q->t1 = q->t0 + (float)g->h / e->size;
			*x += g->advance;
			return e->texture_id;
		}
	}
	if(idx < 0) idx = font_glyph_index(font, '?');
	if(idx < 0) return 0;
	stbtt_GetPackedQuad(font->cdata, font->w, font->h, idx, x, y, q, 1);
	return font->texture_id;
}

/* Move an atlas to the end of the recency list. */
static void font_cache_touch(struct font_backed_data* f) {
	for(int i = 0; i < font_cache_count; i++) {
		if(font_cache_order[i] != f)
			continue;
		for(int j = i; j + 1 < font_cache_count; j++)
			font_cache_order[j] = font_cache_order[j + 1];
		font_cache_order[font_cache_count - 1] = f;
		return;
	}
}

static void font_cache_forget(struct font_backed_data* f) {
	for(int i = 0; i < font_cache_count; i++) {
		if(font_cache_order[i] != f)
			continue;
		for(int j = i; j + 1 < font_cache_count; j++)
			font_cache_order[j] = font_cache_order[j + 1];
		font_cache_count--;
		return;
	}
}

/* Drop the least recently used atlas. The copy of the entry is taken
   before the table is touched: erasing the node frees the value that
   the pointer refers to. */
static void font_cache_evict_oldest(void) {
	if(font_cache_count <= 0)
		return;
	struct font_backed_data* oldest = font_cache_order[0];
	if(!oldest)
		return;
	struct font_backed_id old_id = oldest->id;
	GLuint old_tex = oldest->texture_id;
	stbtt_packedchar* old_cdata = oldest->cdata;
	struct font_extra* old_extra = oldest->extra;
	font_cache_forget(oldest);
	ht_erase(&fonts_backed, &old_id);
	glDeleteTextures(1, &old_tex);
	free(old_cdata);
	font_extra_free(old_extra);
}

static void* font_file(enum font_type type) {
	switch(type) {
		case FONT_FIXEDSYS: return font_data_fixedsys;
		case FONT_SMALLFNT: return font_data_smallfnt;
		case FONT_FANTASY:  return font_data_fantasy;
		default: return NULL;
	}
}

static struct font_backed_data* font_find(float h) {
	if(font_current_type == FONT_SMALLFNT)
		h *= 1.5F;

	struct font_backed_id id = (struct font_backed_id) { .type = font_current_type, .size = h };
	struct font_backed_data* f_cached = ht_lookup(&fonts_backed, &id);
	if(f_cached) {
		font_cache_touch(f_cached);
		return f_cached;
	}

	void* file = font_file(font_current_type);
	if(!file) return NULL;

	int total = 0;
	for(int i = 0; i < FONT_RANGE_COUNT; i++) total += font_ranges[i].count;

	struct font_backed_data f;
	f.id = id;
	f.total_chars = total;
	f.extra = NULL;
	f.cdata = malloc(total * sizeof(stbtt_packedchar));
	CHECK_ALLOCATION_ERROR(f.cdata)

	stbtt_pack_range ranges[FONT_RANGE_COUNT];
	int off = 0;
	for(int i = 0; i < FONT_RANGE_COUNT; i++) {
		ranges[i].font_size                        = h;
		ranges[i].first_unicode_codepoint_in_range = font_ranges[i].first;
		ranges[i].array_of_unicode_codepoints      = NULL;
		ranges[i].num_chars                        = font_ranges[i].count;
		ranges[i].chardata_for_range               = f.cdata + off;
		f.range_offset[i] = off;
		off += font_ranges[i].count;
	}

	/* The atlas has to fit into a texture the driver accepts. A texture
	   above the limit is not created at all, so the growth is capped at
	   the reported maximum and a font that does not fit is refused
	   instead of uploaded as a broken atlas. */
	int max_size = 0;
	glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_size);
	if(max_size < 256)
		max_size = 256;

	f.w = 256;
	f.h = 256;
	if(f.w > max_size) f.w = max_size;
	if(f.h > max_size) f.h = max_size;
	void* temp_bitmap = NULL;
	int packed = 0;
	while(1) {
		void* grown = realloc(temp_bitmap, (size_t)f.w * (size_t)f.h);
		if(!grown) {
			free(temp_bitmap);
			free(f.cdata);
			return NULL;
		}
		temp_bitmap = grown;
		stbtt_pack_context spc;
		if(!stbtt_PackBegin(&spc, temp_bitmap, f.w, f.h, 0, 1, NULL)) {
			free(temp_bitmap); free(f.cdata); return NULL;
		}
		int ok = stbtt_PackFontRanges(&spc, file, 0, ranges, FONT_RANGE_COUNT);
		stbtt_PackEnd(&spc);
		if(ok) {
			packed = 1;
			break;
		}
		/* Grow the shorter side, never past the maximum texture size. */
		if(f.h > f.w) {
			if(f.w >= max_size) break;
			f.w = (f.w * 2 > max_size) ? max_size : f.w * 2;
		} else {
			if(f.h >= max_size) break;
			f.h = (f.h * 2 > max_size) ? max_size : f.h * 2;
		}
	}
	if(!packed) {
		log_error("font: the atlas of size %f does not fit into a %dx%d texture", h, max_size, max_size);
		free(temp_bitmap);
		free(f.cdata);
		return NULL;
	}

	log_info("font texsize: %i:%ipx [size %f] type: %i", f.w, f.h, h, font_current_type);

	glGenTextures(1, &f.texture_id);
	glBindTexture(GL_TEXTURE_2D, f.texture_id);
#ifdef GLX_PROGRAMMABLE
	size_t texel_count = (size_t)f.w * (size_t)f.h;
	unsigned char* rgba = malloc(texel_count * 4);
	CHECK_ALLOCATION_ERROR(rgba)
	for(size_t i = 0; i < texel_count; i++) {
		rgba[i * 4 + 0] = 255;
		rgba[i * 4 + 1] = 255;
		rgba[i * 4 + 2] = 255;
		rgba[i * 4 + 3] = ((const unsigned char*)temp_bitmap)[i];
	}
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, f.w, f.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
	free(rgba);
#else
	glTexImage2D(GL_TEXTURE_2D, 0, GL_ALPHA, f.w, f.h, 0, GL_ALPHA, GL_UNSIGNED_BYTE, temp_bitmap);
#endif
	/* Sampler state belongs to the texture object, not to the draw call.
	   font_render() used to re-specify these four parameters for every string
	   (~90 strings/frame in the HUD = ~360 redundant driver calls per frame
	   for values that never change after upload). */
	/* Glyph bitmaps are rasterized at their exact draw height and placed on
	   integer pixels, so nearest filtering keeps them crisp at every UI scale. */
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glBindTexture(GL_TEXTURE_2D, 0);

	free(temp_bitmap);

	/* Make room before the new atlas goes in, so the cache never grows
	   past its bound. */
	while(font_cache_count >= FONT_CACHE_MAX)
		font_cache_evict_oldest();

	if(ht_insert(&fonts_backed, &id, &f) != HT_INSERTED) {
		glDeleteTextures(1, &f.texture_id);
		free(f.cdata);
		return NULL;
	}
	struct font_backed_data* stored = ht_lookup(&fonts_backed, &id);
	if(!stored) {
		ht_erase(&fonts_backed, &id);
		glDeleteTextures(1, &f.texture_id);
		free(f.cdata);
		return NULL;
	}
	font_cache_order[font_cache_count++] = stored;
	return stored;
}

float font_length(float h, char* text) {
	struct font_backed_data* font = font_find(h);
	if(!font) return 0.0F;

	stbtt_aligned_quad q;
	float y = h * 0.75F;
	float x = 0.0F;
	float length = 0.0F;
	const char* s = text;
	for(;;) {
		unsigned cp = font_utf8_next(&s);
		if(cp == 0) break;
		if(cp == '\n') { length = fmax(length, x); x = 0.0F; continue; }
		font_place(font, cp, &x, &y, &q);
	}
	return fmax(length, x) + h * 0.125F;
}

size_t font_fit(enum font_type type, float h, const char* text, float width) {
	if(!font_data_fixedsys) return strcspn(text, "\n"); /* (before font_init) */
	enum font_type before = font_current_type;
	font_current_type = type;
	struct font_backed_data* font = font_find(h);
	font_current_type = before;
	if(!font) return strcspn(text, "\n");

	stbtt_aligned_quad q;
	float x = 0.0F, y = 0.0F;
	size_t space = 0;
	const char* s = text;
	for(;;) {
		const char* at = s;
		unsigned cp = font_utf8_next(&s);
		if(cp == 0 || cp == '\n') return (size_t)(at - text);
		if(cp <= 7) continue; /* (a colour of the chat) */
		if(cp == ' ') space = (size_t)(at - text);
		font_place(font, cp, &x, &y, &q);
		if(x > width && cp != ' ' && at != text)
			return space ? space : (size_t)(at - text);
	}
}

bool font_remove_callback(void* key, void* value, void* user) {
	struct font_backed_data* f = (struct font_backed_data*)value;
	glDeleteTextures(1, &f->texture_id);
	free(f->cdata);
	f->cdata = NULL;
	font_extra_free(f->extra);
	f->extra = NULL;
	return true;
}

void font_reset() {
	ht_iterate_remove(&fonts_backed, NULL, font_remove_callback);
	/* The entries the callback freed are gone: the recency list must not
	   keep pointers to them. */
	font_cache_count = 0;
}

/* Draw a finished run of glyphs: the buffers hold `k` floats of
   vertices and the same number of coordinates. */
static void font_draw_glyphs(GLuint texture, int k) {
	if(k == 0)
		return;

#if defined(GLX_PROGRAMMABLE)
#ifdef OPENGL_ES
	if(gles_version >= 2) {
#else
	{
#endif
		static GLuint font_stream_vbo = 0;
		glx_use_default_shader();
		glx_default_shader_set_draw_state(0, 1, 0);
		/* Texture coordinates are already normalised; keep the scale neutral so a
		   stale value from another pass cannot distort the glyph atlas. */
		glx_default_shader_set_texcoord_scale(1.0F);

		glActiveTexture(GL_TEXTURE0);
		glBindTexture(GL_TEXTURE_2D, texture);
		/* Sampler state is set once in font_backed_load(). */
		glEnable(GL_BLEND);
		glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

		if(!font_stream_vbo)
			glGenBuffers(1, &font_stream_vbo);
		glBindBuffer(GL_ARRAY_BUFFER, font_stream_vbo);
		size_t vertex_bytes = (size_t)k * sizeof(float);
		size_t coord_bytes = (size_t)k * sizeof(float);
		/* The vertices and the coordinates are copied back to back into
		   one staging buffer, so the whole string is uploaded with a
		   single call instead of a buffer store plus two updates. */
		memcpy(font_upload_buffer, font_vertex_buffer, vertex_bytes);
		memcpy(font_upload_buffer + k, font_coords_buffer, coord_bytes);
		glBufferData(GL_ARRAY_BUFFER, vertex_bytes + coord_bytes, font_upload_buffer, GL_STREAM_DRAW);
		glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, (void*)0);
		glEnableVertexAttribArray(0);
		glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, 0, (void*)vertex_bytes);
		glEnableVertexAttribArray(2);

		glx_stats_draw();
		glDrawArrays(GL_TRIANGLES, 0, k / 2);

		glDisableVertexAttribArray(0);
		glDisableVertexAttribArray(2);
		glBindBuffer(GL_ARRAY_BUFFER, 0);
		glDisable(GL_BLEND);
		glBindTexture(GL_TEXTURE_2D, 0);
		return;
	}
#endif
#ifndef OPENGL_CORE
	glDisableClientState(GL_COLOR_ARRAY);
	glDisableClientState(GL_NORMAL_ARRAY);
	glActiveTexture(GL_TEXTURE0);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

	glEnable(GL_TEXTURE_2D);
	glBindTexture(GL_TEXTURE_2D, texture);
	/* Sampler state is set once in font_backed_load(). */
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

	glEnableClientState(GL_VERTEX_ARRAY);
	glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	glVertexPointer(2, GL_FLOAT, 0, font_vertex_buffer);
	glTexCoordPointer(2, GL_FLOAT, 0, font_coords_buffer);
	glDrawArrays(GL_TRIANGLES, 0, k / 2);
	glDisableClientState(GL_TEXTURE_COORD_ARRAY);
	glDisableClientState(GL_VERTEX_ARRAY);

	glDisable(GL_BLEND);
	glBindTexture(GL_TEXTURE_2D, 0);
	glDisable(GL_TEXTURE_2D);
#endif
}

/* The glyphs of a string, written into the shared buffers. Each glyph
   is written once per offset, so an outline can be drawn from the same
   geometry the text itself is drawn from: the glyph is looked up and
   placed once, and the copies are the same quads moved by a pixel.
   The buffers hold FONT_BUFFER_FLOATS components and we write 12 per
   glyph; a run that outgrows them is drawn in as many pieces as it
   needs, so a long string is never cut short. */
static void font_render_offsets(struct font_backed_data* font, float x, float y, float h,
                                char* text, const float* offsets, int offset_count) {
	size_t k = 0;
	GLuint texture = font->texture_id;
	float x2 = x;
	float y2 = h * 0.75F;
	const char* s = text;
	for(;;) {
		unsigned cp = font_utf8_next(&s);
		if(cp == 0) break;
		if(cp == '\n') { x2 = x; y2 += h; continue; }

		/* A full extra texture is begun anew: what was placed from it has to
		   be drawn first. */
		if(font->extra && font->extra->count == FONT_EXTRA_GLYPHS && texture == font->extra->texture_id
		   && !font_extra_has(font->extra, cp)) {
			font_draw_glyphs(texture, (int)k);
			k = 0;
		}
		stbtt_aligned_quad q;
		GLuint from = font_place(font, cp, &x2, &y2, &q);
		if(!from) continue;
		if(from != texture) {
			font_draw_glyphs(texture, (int)k);
			k = 0;
			texture = from;
		}

		for(int o = 0; o < offset_count; ++o) {
			/* The vertex/coord buffers hold FONT_BUFFER_FLOATS components and we write 12 per glyph.
			   Without this guard, a long string (more likely on a wide landscape
			   surface where text wraps less) overruns the buffer and segfaults the
			   render thread (SEGV_ACCERR). What does fit is drawn, and the rest
			   of the string follows in the next piece. */
			if(k + 12 > FONT_BUFFER_FLOATS) {
				font_draw_glyphs(texture, (int)k);
				k = 0;
			}
			const float ox = offsets[o * 2];
			const float oy = offsets[o * 2 + 1];

			font_coords_buffer[k + 0] = q.s0;
			font_coords_buffer[k + 1] = q.t1;
			font_coords_buffer[k + 2] = q.s1;
			font_coords_buffer[k + 3] = q.t1;
			font_coords_buffer[k + 4] = q.s1;
			font_coords_buffer[k + 5] = q.t0;

			font_coords_buffer[k + 6] = q.s0;
			font_coords_buffer[k + 7] = q.t1;
			font_coords_buffer[k + 8] = q.s1;
			font_coords_buffer[k + 9] = q.t0;
			font_coords_buffer[k + 10] = q.s0;
			font_coords_buffer[k + 11] = q.t0;

			font_vertex_buffer[k + 0] = q.x0 + ox;
			font_vertex_buffer[k + 1] = -q.y1 + y + oy;
			font_vertex_buffer[k + 2] = q.x1 + ox;
			font_vertex_buffer[k + 3] = -q.y1 + y + oy;
			font_vertex_buffer[k + 4] = q.x1 + ox;
			font_vertex_buffer[k + 5] = -q.y0 + y + oy;

			font_vertex_buffer[k + 6] = q.x0 + ox;
			font_vertex_buffer[k + 7] = -q.y1 + y + oy;
			font_vertex_buffer[k + 8] = q.x1 + ox;
			font_vertex_buffer[k + 9] = -q.y0 + y + oy;
			font_vertex_buffer[k + 10] = q.x0 + ox;
			font_vertex_buffer[k + 11] = -q.y0 + y + oy;
			k += 12;
		}
	}

	font_draw_glyphs(texture, (int)k);
}

void font_render(float x, float y, float h, char* text) {
	struct font_backed_data* font = font_find(h);
	if(!font) return;
	/* Text is textured: submit any batched solid quads first so the HUD keeps
	   its painter's-order semantics. */
	glx_client_state_invalidate();
	glx_batch2d_flush();

	static const float here[2] = {0.F, 0.F};
	font_render_offsets(font, x, y, h, text, here, 1);
}

void font_render_outlined(float x, float y, float h, char* text, float a) {
	struct font_backed_data* font = font_find(h);
	if(!font) return;
	/* Text is textured: submit any batched solid quads first so the HUD keeps
	   its painter's-order semantics. */
	glx_client_state_invalidate();
	glx_batch2d_flush();

	float color[4];
	glx_get_current_color(color);

	/* The outline: the same glyph four times, once each way. The glyphs are
	   placed once and the copies are the same quads moved by a pixel, so an
	   outlined string costs two draws instead of five. */
	static const float outline[8] = {-1.F, 0.F, 1.F, 0.F, 0.F, -1.F, 0.F, 1.F};
	glColor4f(0.F, 0.F, 0.F, a);
	font_render_offsets(font, x, y, h, text, outline, 4);

	/* The text itself, in its own colour. */
	glColor4f(color[0], color[1], color[2], color[3]);
	static const float here[2] = {0.F, 0.F};
	font_render_offsets(font, x, y, h, text, here, 1);
}

void font_render_shadow(float x, float y, float h, char* text, float a) {
	float color[4];
	glx_get_current_color(color);

	glColor4f(0.F, 0.F, 0.F, a);
	font_render(x, y - 1.F, h, text);
	font_render(x, y - 2.F, h, text);

	glColor4f(color[0], color[1], color[2], color[3]);
	font_render(x, y, h, text);
}

void font_centered(float x, float y, float h, char* text) {
	font_render(x - font_length(h, text) / 2.0F, y, h, text);
}

void font_centered_shadow(float x, float y, float h, char* text, float a) {
	font_render_shadow(x - font_length(h, text) / 2.0F, y, h, text, a);
}
