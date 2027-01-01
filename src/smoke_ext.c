/* Smoke protocol extension for KyroSpades. Wire layout from the XRSpades
 * spec (docs/extensions/smoke.md, version 3):
 *
 *   packet 0x7F, then sub, then the sub's body
 *   sub 0  Smoke   id style x f32 y f32 z f32 radius r g b opacity
 *                 duration u16le (tenths) fade (tenths) flags
 *   sub 1  Clear   id ; 255 clears every smoke
 *   sub 2  Path    id r g b count ; first point x s16 y s16 z u8, each
 *                 later point dx dy dz as one byte each
 *   sub 3  Turrets count ; ten bytes per gun: id level x s16 y s16 z
 *                 locked yaw_pack pitch_pack. The list replaces
 *                 everything; id 0 and levels outside 1..3 name
 *                 nothing, like XRSpades' ApplyServerTurrets.
 *   sub 4  TurretShot id ; the gun that fired, queued for the show
 *   sub 5  Core    x s16 y s16 z u8 ; the cell the core stands on
 *   sub 6  Store   zedcred u16 wave phase core_hp u16 core_max_hp u16
 *                 weapon grenades blocks owned_count ; (index level)* ;
 *                 price_count ; (index price u16)* ; core_x u16
 *                 core_y u16 core_top_z u8 core_ground_z u8
 *   sub 7  BossFull count ; per ball: id x s16 y s16 z u8 yaw_pack
 *                 roll_pack flags hp u16 hp_max u16 piece_count, then
 *                 each piece as four bytes (spec theta phi orient).
 *                 The set replaces the list; a count of 0 wipes it.
 *   sub 8  BossMove count ; ten bytes per ball: id x s16 y s16 z u8
 *                 yaw_pack roll_pack flags hp u16
 *   sub 9  BossDamage id damage u16 x s16 y s16 z u8 ; the shooter's
 *                 own number, handed to the damage numbers
 *
 * The claim and the dispatch live in network.c. The turret models, the
 * boss balls' flesh and the core's seat in the gamemode live in
 * smoke_ext_turrets.c, smoke_ext_boss.c and main.c.
 */

#include <math.h>
#include <string.h>
#include "player.h"
#include "smoke_ext.h"
#include "damagenumbers.h"

static struct smoke smokes[SMOKE_SLOTS];
static unsigned smoke_serial;
static struct smoke_path paths[SMOKE_MAX];
static struct smoke_turret turrets[SMOKE_MAX];
static struct smoke_boss bosses[SMOKE_BOSS_MAX];
static bool boss_live[SMOKE_BOSS_MAX];
static bool negotiated;

/* The shots the wire sent since the renderer last looked: a short
   burst buffer, drained every physics step. */
#define SHOT_QUEUE_MAX 16
static uint8_t shot_queue[SHOT_QUEUE_MAX];
static int shot_head = 0;
static int shot_count = 0;

/* The core's cell, wire units. */
static bool core_valid = false;
static int16_t core_x, core_y;
static uint8_t core_z;

/* The store's own word: one purse, the wave's state and the core's
   cell, replaced whole by every Store sub. */
static struct smoke_store store;

/* Counts the connections: the renderer keys its per-connection state
   on this, so a renegotiation without a frame in between still starts
   its accumulators from zero. */
static unsigned connection_generation = 0;
static unsigned map_generation_count = 0;

unsigned smoke_ext_generation(void) {
    return connection_generation;
}

unsigned smoke_ext_map_generation(void) {
    return map_generation_count;
}

void smoke_ext_reset_map(void) {
    map_generation_count++;
    memset(smokes, 0, sizeof smokes);
    memset(paths, 0, sizeof paths);
}

void smoke_ext_reset_connection(void) {
    connection_generation++;
    smoke_ext_reset_map();
    memset(turrets, 0, sizeof turrets);
    memset(bosses, 0, sizeof bosses);
    memset(boss_live, 0, sizeof boss_live);
    /* The turret pillars and the shells in flight belong to the world
       that just ended: their hidden cells and their paint must not reach
       into the next one. The turret module watches the generation and
       cleans up after itself, so the parser does not have to know about
       the map and the chunk queue. */
    shot_head = 0;
    shot_count = 0;
    core_valid = false;
    memset(&store, 0, sizeof(store));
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

/* A free slot for a smoke nobody will name again. With none free, the one
   that would have ended first gives way. */
static int anonymous_slot(void) {
    int soonest = SMOKE_MAX;
    for(int i = SMOKE_MAX; i < SMOKE_SLOTS; ++i) {
        if(!smokes[i].active) return i;
        if(smokes[i].seconds_left < smokes[soonest].seconds_left) soonest = i;
    }
    return soonest;
}

/* Sub 0. A resent id replaces the old smoke in place; id 255 replaces
   nothing. A blast is over at a stroke, so its id is not kept either. */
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
    if(!isfinite(s.x) || !isfinite(s.y) || !isfinite(s.z)) return false;
    if(++smoke_serial == 0) smoke_serial = 1;
    s.serial = smoke_serial;
    s.slot = id == SMOKE_ID_NONE || s.style == SMOKE_STYLE_BLAST ? anonymous_slot() : id;
    smokes[s.slot] = s;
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

/* Sub 3. The whole set replaces everything sent before: count 0 is a
   whole truth too - none are standing. Ten bytes per gun; the whole
   packet is parsed into a fresh list before it replaces the old one. */
static bool parse_turrets(const uint8_t* body, size_t len) {
    if(len < 1) return false;
    const int count = body[0];
    if(len < 1 + (size_t)count * 10) return false;

    struct smoke_turret fresh[SMOKE_MAX];
    memset(fresh, 0, sizeof fresh);
    const uint8_t* q = body + 1;
    for(int k = 0; k < count; ++k) {
        const uint8_t id = q[0];
        const uint8_t level = q[1];
        if(id != 0 && level >= 1 && level <= 3) {
            struct smoke_turret t;
            memset(&t, 0, sizeof t);
            t.active = true;
            t.id = id;
            t.level = level;
            t.x = read_s16le(q + 2);
            t.y = read_s16le(q + 4);
            t.z = q[6];
            t.locked = (q[7] & 1) != 0;
            t.yaw_pack = q[8];
            t.pitch_pack = q[9];
            fresh[id] = t;
        }
        q += 10;
    }
    memcpy(turrets, fresh, sizeof turrets);
    return true;
}

/* Sub 4. One id: the gun that fired, at the tick the shot landed. The
   queue holds a burst; a full queue drops the newcomer, the renderer
   drains it every step. */
static bool parse_shot(const uint8_t* body, size_t len) {
    if(len != 1) return false;
    if(shot_count < SHOT_QUEUE_MAX) {
        int tail = shot_head + shot_count;
        if(tail >= SHOT_QUEUE_MAX) tail -= SHOT_QUEUE_MAX;
        shot_queue[tail] = body[0];
        shot_count++;
    }
    return true;
}

/* Sub 5. The cell the core stands on: the only packet that can say the
   base moved mid game. */
static bool parse_core(const uint8_t* body, size_t len) {
    if(len != 5) return false;
    core_x = read_s16le(body);
    core_y = read_s16le(body + 2);
    core_z = body[4];
    core_valid = true;
    return true;
}

/* Sub 6. One purse a player, the wave's own state and the core's cell.
   The body knows one shape, exactly as the XRSpades reader does: a
   byte short or a byte long is refused, and so is a count past the
   shelf. The whole packet is parsed into a fresh state before it
   replaces the old one. */
static bool parse_store(const uint8_t* body, size_t len) {
    if(len < 12) return false;
    const unsigned owned_count = body[11];
    if(owned_count > SMOKE_STORE_ITEMS) return false;
    if(len < 12 + 2 * owned_count + 1) return false;
    const unsigned price_count = body[12 + 2 * owned_count];
    if(price_count > SMOKE_STORE_ITEMS) return false;
    const size_t need = 12 + 2 * owned_count + 1 + 3 * price_count + 6;
    if(len != need) return false;

    struct smoke_store fresh;
    memset(&fresh, 0, sizeof(fresh));
    fresh.zedcred = read_u16le(body);
    fresh.wave = body[2];
    fresh.phase = body[3];
    fresh.core_hp = read_u16le(body + 4);
    fresh.core_max_hp = read_u16le(body + 6);
    fresh.weapon = body[8];
    fresh.grenades = body[9];
    fresh.blocks = body[10];
    fresh.owned_count = (uint8_t)owned_count;
    for(unsigned k = 0; k < owned_count; ++k) {
        fresh.owned[k].index = body[12 + 2 * k];
        fresh.owned[k].level = body[13 + 2 * k];
    }
    const uint8_t* q = body + 12 + 2 * owned_count;
    fresh.price_count = (uint8_t)price_count;
    for(unsigned k = 0; k < price_count; ++k) {
        fresh.priced[k].index = q[1 + 3 * k];
        fresh.priced[k].price = read_u16le(q + 2 + 3 * k);
    }
    q += 1 + 3 * price_count;
    fresh.core_x = read_u16le(q);
    fresh.core_y = read_u16le(q + 2);
    fresh.core_top_z = q[4];
    fresh.core_ground_z = q[5];
    fresh.received = true;
    /* The purse's word carries the hand's own grenade count too,
       and the hand's count only grows to it, never shrinks: a
       grenade the hand threw that the wire has not booked yet
       stays thrown. The server's own count is the truth of the
       pouch - the rocket's wider pouch among it - and the hand
       that never hears it would keep an empty pouch however full
       the server held. The blocks stand apart: the server never
       books a block spent, its word says fifty, and a hand that
       grew to it would build forever. */
    if(fresh.grenades > local_player_grenades)
        local_player_grenades = fresh.grenades;
    store = fresh;
    return true;
}

/* Sub 7, the boss module's whole truth: a count, then each ball whole
   - id, place, heading, spin, life and every piece as four bytes. The
   set replaces the list: what it does not name is not standing. */
static bool parse_boss_full(const uint8_t* body, size_t len) {
    if(len < 1) return false;
    const int count = body[0];
    if(count > SMOKE_BOSS_MAX) return false;
    struct smoke_boss fresh[SMOKE_BOSS_MAX];
    bool fresh_live[SMOKE_BOSS_MAX];
    memset(fresh, 0, sizeof fresh);
    memset(fresh_live, 0, sizeof fresh_live);
    size_t used = 1;
    for(int k = 0; k < count; ++k) {
        if(len < used + 14) return false;
        const uint8_t* q = body + used;
        struct smoke_boss ball;
        memset(&ball, 0, sizeof ball);
        ball.id = q[0];
        ball.x = (float)read_s16le(q + 1) / 8.0f;
        ball.y = (float)read_s16le(q + 3) / 8.0f;
        ball.z = (float)q[5] / 4.0f;
        ball.yaw = (float)q[6] * 6.283185307f / 128.0f - 3.14159265f;
        ball.omega = (float)q[7] / 32.0f;
        ball.chase = (q[8] & 0x01) != 0;
        ball.fury = (q[8] & 0x02) != 0;
        ball.hp = read_u16le(q + 9);
        ball.hp_max = read_u16le(q + 11);
        const int pcount = q[13];
        if(pcount > SMOKE_BOSS_PIECES_MAX) return false;
        if(len < used + 14 + 4 * (size_t)pcount) return false;
        ball.piece_count = (uint8_t)pcount;
        for(int p = 0; p < pcount; ++p) {
            const uint8_t* r = q + 14 + 4 * (size_t)p;
            ball.pieces[p].variant = r[0] >> 4;
            ball.pieces[p].part = (r[0] >> 1) & 0x07;
            ball.pieces[p].alive = (r[0] & 0x01) != 0;
            ball.pieces[p].theta = (float)r[1] * 6.283185307f / 256.0f;
            ball.pieces[p].phi =
                ((float)r[2] * 180.0f / 255.0f - 90.0f) * 3.14159265f / 180.0f;
            ball.pieces[p].orient = (float)r[3] * 6.283185307f / 256.0f;
        }
        used += 14 + 4 * (size_t)pcount;
        int slot = -1;
        for(int s = 0; s < SMOKE_BOSS_MAX; ++s)
            if(fresh_live[s] && fresh[s].id == ball.id) { slot = s; break; }
        if(slot < 0)
            for(int s = 0; s < SMOKE_BOSS_MAX; ++s)
                if(!fresh_live[s]) { slot = s; break; }
        if(slot < 0) return false; /* count guards it; unreachable */
        fresh[slot] = ball;
        fresh_live[slot] = true;
    }
    memcpy(bosses, fresh, sizeof bosses);
    memcpy(boss_live, fresh_live, sizeof boss_live);
    return true;
}

/* Sub 8, ten a second: the same balls moving. A move for a ball the
   last full sub did not name waits for the refresh that will. */
static bool parse_boss_move(const uint8_t* body, size_t len) {
    if(len < 1) return false;
    const int count = body[0];
    if(len < 1 + 11 * (size_t)count) return false;
    for(int k = 0; k < count; ++k) {
        const uint8_t* q = body + 1 + 11 * (size_t)k;
        const uint8_t id = q[0];
        for(int s = 0; s < SMOKE_BOSS_MAX; ++s) {
            if(!boss_live[s] || bosses[s].id != id) continue;
            bosses[s].x = (float)read_s16le(q + 1) / 8.0f;
            bosses[s].y = (float)read_s16le(q + 3) / 8.0f;
            bosses[s].z = (float)q[5] / 4.0f;
            bosses[s].yaw = (float)q[6] * 6.283185307f / 128.0f - 3.14159265f;
            bosses[s].omega = (float)q[7] / 32.0f;
            bosses[s].chase = (q[8] & 0x01) != 0;
            bosses[s].fury = (q[8] & 0x02) != 0;
            bosses[s].hp = read_u16le(q + 9);
            break;
        }
    }
    return true;
}

/* Sub 9, the shooter's own number: eight bytes naming the ball and
   the wound. The server's word outranks any estimate the client's
   own weapon table could make, so the amount goes straight to the
   damage numbers under the ball's own key - 0x100 above any player
   slot, as the source's own indicator keys its balls - at the wire's
   packed seat, read with the moves' own arithmetic. */
static bool parse_boss_damage(const uint8_t* body, size_t len) {
    if(len != 8)
        return false;
    const uint8_t id = body[0];
    const int damage = (int)read_u16le(body + 1);
    const float x = (float)read_s16le(body + 3) / 8.0f;
    const float y = (float)read_s16le(body + 5) / 8.0f;
    const float z = (float)body[7] / 4.0f;
    damagenumbers_add(0x100 + (int)id, damage, x, y, z);
    return true;
}

bool smoke_ext_receive(const uint8_t* data, size_t len) {
    if(!negotiated || !data || len < 1) return false;
    switch(data[0]) {
        case SMOKE_SUB_SMOKE: return parse_smoke(data + 1, len - 1);
        case SMOKE_SUB_CLEAR: return parse_clear(data + 1, len - 1);
        case SMOKE_SUB_PATH: return parse_path(data + 1, len - 1);
        case SMOKE_SUB_TURRETS: return parse_turrets(data + 1, len - 1);
        case SMOKE_SUB_TURRET_SHOT: return parse_shot(data + 1, len - 1);
        case SMOKE_SUB_CORE: return parse_core(data + 1, len - 1);
        case SMOKE_SUB_STORE: return parse_store(data + 1, len - 1);
        case SMOKE_SUB_BOSS_FULL: return parse_boss_full(data + 1, len - 1);
        case SMOKE_SUB_BOSS_MOVE: return parse_boss_move(data + 1, len - 1);
        case SMOKE_SUB_BOSS_DAMAGE: return parse_boss_damage(data + 1, len - 1);
        /* An unknown sub is dropped, as the spec asks. */
        default: return false;
    }
}

void smoke_ext_update(float dt) {
    if(dt <= 0.0f) return;
    for(int i = 0; i < SMOKE_SLOTS; ++i) {
        if(!smokes[i].active) continue;
        smokes[i].seconds_left -= dt;
        if(smokes[i].seconds_left <= 0.0f)
            memset(&smokes[i], 0, sizeof(struct smoke));
    }
}

int smoke_ext_count(void) {
    int count = 0;
    for(int i = 0; i < SMOKE_SLOTS; ++i)
        if(smokes[i].active) count++;
    return count;
}

const struct smoke* smoke_ext_get(int index) {
    int seen = 0;
    for(int i = 0; i < SMOKE_SLOTS; ++i) {
        if(!smokes[i].active) continue;
        if(seen++ == index) return &smokes[i];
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

int smoke_ext_turret_count(void) {
    int count = 0;
    for(int id = 0; id < SMOKE_MAX; ++id)
        if(turrets[id].active) count++;
    return count;
}

const struct smoke_turret* smoke_ext_turret_get(int index) {
    int seen = 0;
    for(int id = 0; id < SMOKE_MAX; ++id) {
        if(!turrets[id].active) continue;
        if(seen++ == index) return &turrets[id];
    }
    return NULL;
}

int smoke_ext_boss_count(void) {
    int count = 0;
    for(int s = 0; s < SMOKE_BOSS_MAX; ++s)
        if(boss_live[s]) count++;
    return count;
}

const struct smoke_boss* smoke_ext_boss_get(int index) {
    int seen = 0;
    for(int s = 0; s < SMOKE_BOSS_MAX; ++s) {
        if(!boss_live[s]) continue;
        if(seen++ == index) return &bosses[s];
    }
    return NULL;
}

bool smoke_ext_shot_pop(uint8_t* id) {
    if(shot_count == 0) return false;
    if(id) *id = shot_queue[shot_head];
    shot_head++;
    if(shot_head >= SHOT_QUEUE_MAX) shot_head = 0;
    shot_count--;
    return true;
}

bool smoke_ext_core(int16_t* x, int16_t* y, int16_t* z) {
    if(!core_valid) return false;
    if(x) *x = core_x;
    if(y) *y = core_y;
    if(z) *z = (int16_t)core_z;
    return true;
}

const struct smoke_store* smoke_ext_store(void) {
    return store.received ? &store : NULL;
}
