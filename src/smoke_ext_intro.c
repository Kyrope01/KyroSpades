/* The Tower Defense mode presentation, the pak's own words: TowerDefense/store/intro.txt
 * parsed once into the blocks the HUD draws. The '#' comment lines are
 * passed over, a blank line is the seam between blocks, one all-uppercase
 * line is a heading and "Name - words" on a block's first line is one
 * special's card - the same reading XRspades' ModeIntroWindow gives the
 * file. KyroSpades is GPL-3.0-or-later. See LICENSE.
 */

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "log.h"
#include "file.h"
#include "smoke_ext_intro.h"

/* One block holds at most this many lines; a longer one keeps its
   first ones. */
#define INTRO_BLOCK_LINES 24

static bool tried = false;
static bool available = false;
static bool requested = false;
static int piece_count = 0;
static struct smoke_intro_piece pieces[SMOKE_INTRO_MAX];

/* Trims spaces and tabs off both ends of the line. */
static void trim(const char** s, size_t* len) {
    while(*len > 0 && ((*s)[0] == ' ' || (*s)[0] == '\t')) {
        (*s)++;
        (*len)--;
    }
    while(*len > 0 && ((*s)[*len - 1] == ' ' || (*s)[*len - 1] == '\t'))
        (*len)--;
}

/* Appends src to the piece's text, a separator between what already
   stands there, and never a byte past the end. */
static void piece_append(struct smoke_intro_piece* piece, char sep,
                         const char* src, size_t len) {
    size_t used = strlen(piece->text);
    if(used + 1 >= sizeof(piece->text)) return;
    if(used > 0) piece->text[used++] = sep;
    if(len > sizeof(piece->text) - 1 - used) len = sizeof(piece->text) - 1 - used;
    memcpy(piece->text + used, src, len);
    piece->text[used + len] = '\0';
}

/* A section heading: one line alone, every letter in it an uppercase
   one. */
static int is_heading(const char* s, size_t len) {
    int letters = 0;
    for(size_t k = 0; k < len; ++k) {
        if(s[k] >= 'a' && s[k] <= 'z') return 0;
        if(s[k] >= 'A' && s[k] <= 'Z') letters = 1;
    }
    return letters;
}

/* One block of the page, in the file's own words. */
static void flush_block(const char** lines, const size_t* lens, int count) {
    if(count <= 0 || piece_count >= SMOKE_INTRO_MAX) return;
    struct smoke_intro_piece* piece = &pieces[piece_count];
    memset(piece, 0, sizeof(*piece));
    const char* first = lines[0];
    size_t first_len = lens[0];
    trim(&first, &first_len);
    /* One special's card: "Name - the words" on the first line. */
    const char* dash = NULL;
    for(size_t k = 0; k + 3 <= first_len; ++k) {
        if(first[k] == ' ' && first[k + 1] == '-' && first[k + 2] == ' ') {
            dash = first + k;
            break;
        }
    }
    if(dash) {
        piece->kind = SMOKE_INTRO_CARD;
        piece_append(piece, '\n', first, (size_t)(dash - first));
        piece_append(piece, '\n', dash + 3, first_len - (size_t)(dash - first) - 3);
        for(int k = 1; k < count; ++k) {
            const char* s = lines[k];
            size_t l = lens[k];
            trim(&s, &l);
            piece_append(piece, ' ', s, l);
        }
    } else if(count == 1 && is_heading(first, first_len)) {
        piece->kind = SMOKE_INTRO_HEADING;
        piece_append(piece, '\n', first, first_len);
    } else {
        piece->kind = SMOKE_INTRO_WORDS;
        for(int k = 0; k < count; ++k) {
            const char* s = lines[k];
            size_t l = lens[k];
            trim(&s, &l);
            piece_append(piece, '\n', s, l);
        }
    }
    if(piece->text[0] == '\0') return; /* nothing the page can show */
    piece_count++;
}

/* The page's own reading of the file: the '#' lines are passed over,
   a blank line is the seam. */
static void parse_page(const char* bytes, size_t size) {
    const char* line_ptr[INTRO_BLOCK_LINES];
    size_t line_len[INTRO_BLOCK_LINES];
    int block_lines = 0;
    const char* p = bytes;
    const char* end = bytes + size;
    while(p < end) {
        const char* nl = memchr(p, '\n', (size_t)(end - p));
        const char* ls = p;
        size_t ll = nl ? (size_t)(nl - p) : (size_t)(end - p);
        p = nl ? nl + 1 : end;
        if(ll > 0 && ls[ll - 1] == '\r') ll--;
        const char* ts = ls;
        size_t tl = ll;
        trim(&ts, &tl);
        if(tl > 0 && ts[0] == '#') continue; /* a comment, passed over */
        if(tl == 0) {
            flush_block(line_ptr, line_len, block_lines);
            block_lines = 0;
        } else if(block_lines < INTRO_BLOCK_LINES) {
            line_ptr[block_lines] = ls;
            line_len[block_lines] = ll;
            block_lines++;
        }
    }
    flush_block(line_ptr, line_len, block_lines);
    /* The file opens with the page's own title; the window's title says
       it already, so the first block goes with it. */
    if(piece_count > 0 && strcmp(pieces[0].text, "TOWER DEFENSE") == 0) {
        memmove(&pieces[0], &pieces[1],
                sizeof(pieces[0]) * (size_t)(piece_count - 1));
        piece_count--;
    }
}

static void smoke_ext_intro_load(void) {
    tried = true;
    size_t size = 0;
    unsigned char* bytes = file_load_sized("TowerDefense/store/intro.txt", &size);
    if(!bytes) {
        log_info("Mode intro: no TowerDefense/store/intro.txt, the page stays down");
        return;
    }
    parse_page((const char*)bytes, size);
    free(bytes);
    available = piece_count > 0;
    log_info("Mode intro: %d blocks read from TowerDefense/store/intro.txt", piece_count);
}

bool smoke_ext_intro_available(void) {
    if(!tried) smoke_ext_intro_load();
    return available;
}

const struct smoke_intro_piece* smoke_ext_intro_get(int index) {
    if(!tried) smoke_ext_intro_load();
    if(index < 0 || index >= piece_count) return NULL;
    return &pieces[index];
}

bool smoke_ext_intro_take_request(void) {
    bool out = requested;
    requested = false;
    return out;
}

bool smoke_ext_intro_intercept_chat(const char* text) {
    if(!text) return false;
    while(*text == ' ' || *text == '\t') text++;
    size_t len = strlen(text);
    while(len > 0 && (text[len - 1] == ' ' || text[len - 1] == '\t')) len--;
    if(len != 5 || memcmp(text, "/tips", 5) != 0) return false;
    if(!smoke_ext_intro_available()) return false;
    requested = true;
    return true;
}
