/* Smoke protocol extension for KyroSpades. Wire layout from the XRSpades
 * spec (docs/extensions/smoke.md, version 3):
 *
 *   packet 0x7F, then sub, then the sub's body
 *   sub 0  Smoke   id style x f32 y f32 z f32 radius r g b opacity
 *                 duration u16le (tenths) fade (tenths) flags
 *   sub 1  Clear   id ; 255 clears every smoke
 *   sub 2  Path    id r g b count ; first point x s16 y s16 z u8, each
 *                 later point dx dy dz as one byte each
 *
 * The claim and the dispatch live in network.c. Rendering is not wired
 * yet: the parsed state waits for its phase.
 */

#include <string.h>

#include "smoke_ext.h"

static struct smoke smokes[SMOKE_MAX];
static struct smoke_path paths[SMOKE_MAX];
static bool negotiated;

void smoke_ext_reset_connection(void) {
    memset(smokes, 0, sizeof smokes);
    memset(paths, 0, sizeof paths);
    negotiated = false;
}

void smoke_ext_set_negotiated(bool enabled) {
    /* A re-handshake must not keep state from an older server. */
    smoke_ext_reset_connection();
    negotiated = enabled;
}

bool smoke_ext_negotiated(void) {
    return negotiated;
}

static uint16_t read_u16le(const uint8_t* p) {
    return (uint16_t)(p[0] | (p[1] << 8));
}

static int16_t read_s16le(const uint8_t* p) {
    return (int16_t)read_u16le(p);
}

static float read_f32le(const uint8_t* p) {
    union {
        uint8_t bytes[4];
        float value;
    } out;
    out.bytes[0] = p[0];
    out.bytes[1] = p[1];
    out.bytes[2] = p[2];
    out.bytes[3] = p[3];
    return out.value;
}

/* Sub 0. A resent id replaces the old smoke in place. */
static bool parse_smoke(const uint8_t* body, size_t len) {
    if(len != 23) return false;
    const uint8_t id = body[0];
    struct smoke s;
    memset(&s, 0, sizeof s);
    s.active = true;
    s.id = id;
    s.style = body[1];
    s.x = read_f32le(body + 2);
    s.y = read_f32le(body + 6);
    s.z = read_f32le(body + 10);
    s.radius = body[14];
    s.red = body[15];
    s.green = body[16];
    s.blue = body[17];
    s.opacity = body[18];
    s.seconds_left = (float)read_u16le(body + 19) * 0.1f;
    s.fade_seconds = (float)body[21] * 0.1f;
    s.hiss = (body[22] & 1) != 0;
    smokes[id] = s;
    return true;
}

/* Sub 1. 255 clears every smoke at once. */
static bool parse_clear(const uint8_t* body, size_t len) {
    if(len != 1) return false;
    if(body[0] == 255) {
        memset(smokes, 0, sizeof smokes);
        return true;
    }
    memset(&smokes[body[0]], 0, sizeof(struct smoke));
    return true;
}

/* Sub 2. The whole path replaces the id's old one; an empty point list
   takes the path away. Wire layout confirmed against the server's
   write_path (Protocol.cpp): id r g b count, first point x s16 y s16
   z u8, later points one signed byte each, clamped not wrapped. */
static bool parse_path(const uint8_t* body, size_t len) {
    if(len < 5) return false;
    const uint8_t id = body[0];
    const int count = body[4];
    if(count > SMOKE_PATH_MAX) return false;
    /* 5 header bytes (id r g b count) + 5 for the first point + 3 for
       each later one. Trailing bytes are tolerated. */
    const size_t need = (count > 0) ? 5 + (size_t)(count - 1) * 3 : 0;
    if(len < 5 + need) return false;

    struct smoke_path p;
    memset(&p, 0, sizeof p);
    p.active = count > 0;
    p.id = id;
    p.red = body[1];
    p.green = body[2];
    p.blue = body[3];
    p.point_count = count;
    const uint8_t* q = body + 5;
    if(count > 0) {
        p.x[0] = read_s16le(q);
        p.y[0] = read_s16le(q + 2);
        p.z[0] = (int16_t)q[4];
        q += 5;
        for(int k = 1; k < count; ++k) {
            p.x[k] = p.x[k - 1] + (int8_t)q[0];
            p.y[k] = p.y[k - 1] + (int8_t)q[1];
            p.z[k] = p.z[k - 1] + (int8_t)q[2];
            q += 3;
        }
    }
    paths[id] = p;
    return true;
}

bool smoke_ext_receive(const uint8_t* data, size_t len) {
    if(!negotiated || !data || len < 1) return false;
    switch(data[0]) {
        case SMOKE_SUB_SMOKE: return parse_smoke(data + 1, len - 1);
        case SMOKE_SUB_CLEAR: return parse_clear(data + 1, len - 1);
        case SMOKE_SUB_PATH: return parse_path(data + 1, len - 1);
        /* Turrets, core, store and boss subs land in later phases. An
           unknown sub is dropped, as the spec asks. */
        default: return false;
    }
}

void smoke_ext_update(float dt) {
    if(dt <= 0.0f) return;
    for(int id = 0; id < SMOKE_MAX; ++id) {
        if(!smokes[id].active) continue;
        smokes[id].seconds_left -= dt;
        if(smokes[id].seconds_left <= 0.0f)
            memset(&smokes[id], 0, sizeof(struct smoke));
    }
}

int smoke_ext_count(void) {
    int count = 0;
    for(int id = 0; id < SMOKE_MAX; ++id)
        if(smokes[id].active) count++;
    return count;
}

const struct smoke* smoke_ext_get(int index) {
    int seen = 0;
    for(int id = 0; id < SMOKE_MAX; ++id) {
        if(!smokes[id].active) continue;
        if(seen++ == index) return &smokes[id];
    }
    return NULL;
}

int smoke_ext_path_count(void) {
    int count = 0;
    for(int id = 0; id < SMOKE_MAX; ++id)
        if(paths[id].active) count++;
    return count;
}

const struct smoke_path* smoke_ext_path_get(int index) {
    int seen = 0;
    for(int id = 0; id < SMOKE_MAX; ++id) {
        if(!paths[id].active) continue;
        if(seen++ == index) return &paths[id];
    }
    return NULL;
}
