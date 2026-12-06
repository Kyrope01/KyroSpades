/* Smoke protocol extension (ID 0x3F, packet 0x7F, version 3, server to
 * client): smokes, horde path trails, turrets, the core and the store
 * ride this channel. This module parses and stores sub packets 0
 * (Smoke), 1 (Clear), 2 (Path), 3 (Turrets), 4 (TurretShot), 5 (Core)
 * and 6 (Store); the boss subs are dropped until the phase that
 * renders them lands. KyroSpades is GPL-3.0-or-later. See LICENSE.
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
#define SMOKE_IMPLEMENTED_VERSION 3

/* Ids are one byte, and 0 is a valid id on the wire. */
#define SMOKE_MAX 256
#define SMOKE_PATH_MAX 255

#define SMOKE_SUB_SMOKE 0
#define SMOKE_SUB_CLEAR 1
#define SMOKE_SUB_PATH 2
#define SMOKE_SUB_TURRETS 3
#define SMOKE_SUB_TURRET_SHOT 4
#define SMOKE_SUB_CORE 5
#define SMOKE_SUB_STORE 6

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

/* One turret the server owns: its blocks, its aim and its damage stay
   the server's, the client only draws. Coordinates are wire values
   (x, y horizontal, z = map layer, smaller z is higher); the renderer
   converts them. */
struct smoke_turret {
    bool active;
    uint8_t id;    /* 1..255; 0 is never a turret's name */
    uint8_t level; /* 1..3 */
    int16_t x, y;  /* the pillar's own column */
    uint8_t z;     /* the pillar's LOWER block layer */
    bool locked;   /* 1 while the gun is on a walker */
    uint8_t yaw_pack;   /* 128 steps around, 0 = wire +Y */
    uint8_t pitch_pack; /* 127 steps, -80 climb..+80 descent */
};

void smoke_ext_reset_connection(void);
unsigned smoke_ext_generation(void); /* counts resets: renderers key per-connection state on it */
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

/* The server's turrets, as the last Turrets sub says them: the list
   replaces everything, so what it does not name is not standing. */
int smoke_ext_turret_count(void);
const struct smoke_turret* smoke_ext_turret_get(int index);

/* Pops one queued TurretShot id, oldest first. Returns false when the
   queue is empty. */
bool smoke_ext_shot_pop(uint8_t* id);

/* The core's cell, wire units: x, y horizontal and z = the plane of
   the column's top. Returns false until the first Core sub. */
bool smoke_ext_core(int16_t* x, int16_t* y, int16_t* z);

/* The store's own word, as the sixth sub packet carries it: one purse
   a player, the wave's own state and the core's cell, sent on change
   and every five seconds. The prices are the server's charge, by the
   catalogue's index; owned levels are the times bought. */
#define SMOKE_STORE_ITEMS 64
struct smoke_store_pair {
    uint8_t index;
    uint8_t level;
};
struct smoke_store_price {
    uint8_t index;
    uint16_t price;
};
struct smoke_store {
    bool received; /* false until the first Store sub */
    uint16_t zedcred;
    uint8_t wave;
    uint8_t phase; /* horde::Phase: 0 prep, 1 wave, 2 intermission, 3 victory, 4 defeat */
    uint16_t core_hp, core_max_hp;
    uint8_t weapon, grenades, blocks;
    uint8_t owned_count;
    struct smoke_store_pair owned[SMOKE_STORE_ITEMS];
    uint8_t price_count;
    struct smoke_store_price priced[SMOKE_STORE_ITEMS];
    uint16_t core_x, core_y;
    uint8_t core_top_z, core_ground_z; /* a ground of 0: no core to guard */
};

/* The store, or NULL until the server's first Store sub. */
const struct smoke_store* smoke_ext_store(void);

/* Ages the turret heads, drains their shots and fires their show: a
   puff and a tracer per shot. Call once per physics step. */
void smoke_ext_turrets_update(float dt);

/* Draws the standing turrets: their kv6 models standing on the pillar
   blocks, which stay visible. Call in the world render pass, after
   render_objective_models. */
void smoke_ext_turrets_render(void);

#endif
