/* Smoke protocol extension (ID 0x3F, packet 0x7F, version 3, server to
 * client): smokes, horde path trails, turrets, the core, the store and the
 * boss ride this channel. This module parses and stores sub packets 0
 * (Smoke), 1 (Clear) and 2 (Path); the rest is dropped until the phases
 * that render them land. KyroSpades is GPL-3.0-or-later. See LICENSE.
 */
#ifndef SMOKE_EXT_H
#define SMOKE_EXT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SMOKE_EXT_ID 0x3F
#define SMOKE_PACKET_ID 0x7F
/* The version this module implements and claims. The server sends the
   path sub from v2 and the turret subs from v3. */
#define SMOKE_IMPLEMENTED_VERSION 2

/* Ids are one byte, and 0 is a valid id on the wire. */
#define SMOKE_MAX 256
#define SMOKE_PATH_MAX 255

#define SMOKE_SUB_SMOKE 0
#define SMOKE_SUB_CLEAR 1
#define SMOKE_SUB_PATH 2

enum smoke_style {
    SMOKE_STYLE_CLOUD = 0,
    SMOKE_STYLE_COLUMN = 1,
    SMOKE_STYLE_GROUND = 2,
    SMOKE_STYLE_BLAST = 3,
    SMOKE_STYLE_SPRAY = 4,
};

/* One smoke the server put in the world: drawn only, it changes nothing
   the server simulates. */
struct smoke {
    bool active;
    uint8_t id;
    uint8_t style;
    float x, y, z;
    uint8_t radius; /* blocks */
    uint8_t red, green, blue, opacity; /* 255ths */
    float seconds_left; /* from duration, sent in tenths */
    float fade_seconds;
    bool hiss; /* flags bit 0 */
};

/* One path: the server's line of march as its turns. The first point is
   absolute, the rest are byte deltas from the point before. */
struct smoke_path {
    bool active;
    uint8_t id;
    uint8_t red, green, blue;
    int point_count;
    int16_t x[SMOKE_PATH_MAX];
    int16_t y[SMOKE_PATH_MAX];
    int16_t z[SMOKE_PATH_MAX];
};

void smoke_ext_reset_connection(void);
void smoke_ext_set_negotiated(bool enabled);
bool smoke_ext_negotiated(void);

/* data points at the sub byte: the dispatcher in network.c consumes the
   packet id before calling. The whole packet is parsed before any of it
   is applied: a bad packet changes nothing and is dropped, never a
   disconnect. */
bool smoke_ext_receive(const uint8_t* data, size_t len);

/* Ages every smoke. A renderer reads the state between calls. */
void smoke_ext_update(float dt);

/* Ages the smokes, then emits their particles: cloud puffs and path
   crumbs. Call once per physics step. */
void smoke_ext_render(float dt);

int smoke_ext_count(void);
const struct smoke* smoke_ext_get(int index);
int smoke_ext_path_count(void);
const struct smoke_path* smoke_ext_path_get(int index);

#endif
