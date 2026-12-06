/* The Tower Defense mode presentation: the pak's Store/intro.txt, parsed
 * once into blocks the HUD draws. XRspades raises the page once a match
 * and again on the /tips chat command, which never reaches the wire; the
 * same words and flags live here. KyroSpades is GPL-3.0-or-later. See
 * LICENSE.
 */
#ifndef SMOKE_EXT_INTRO_H
#define SMOKE_EXT_INTRO_H

#include <stdbool.h>

enum smoke_intro_kind {
    SMOKE_INTRO_WORDS = 0, /* a block of the mode's own words */
    SMOKE_INTRO_HEADING,   /* one uppercase line, its own row */
    SMOKE_INTRO_CARD,      /* "Name - description", name then words */
};

#define SMOKE_INTRO_MAX 40
#define SMOKE_INTRO_TEXT_MAX 640

struct smoke_intro_piece {
    unsigned char kind; /* enum smoke_intro_kind */
    char text[SMOKE_INTRO_TEXT_MAX]; /* NUL-terminated */
};

/* Loads Store/intro.txt on first use. True when the pak ships a page
   with at least one block to show. */
bool smoke_ext_intro_available(void);

/* The parsed page, in the file's own order; NULL past the end. */
const struct smoke_intro_piece* smoke_ext_intro_get(int index);

/* The page wants raising: /tips sets the flag, the HUD reads it back. */
bool smoke_ext_intro_take_request(void);

/* True when text is the /tips command, spaces around it forgiven, and
   the pak ships a page; the caller then keeps it off the wire. */
bool smoke_ext_intro_intercept_chat(const char* text);

#endif
