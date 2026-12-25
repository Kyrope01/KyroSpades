/* The smoke extension's turrets made visible (version 3, subs 3-5).
   The server owns the gun - its blocks, its aim, its damage - and this
   file only draws what the wire says, the way SentryEntity.cpp does in
   XRSpades. The two pillar blocks stay solid in the map: the terrain
   mesh hides them and the model stands in their place, its feet on the
   ground face under the pillar. The wire's own list sets those cells
   solid here too, and clears them when a gun leaves the list: the
   server says the same cells with its block actions, but the wire is
   the one road that always lands, and the pillar must collide and
   stop bullets whatever becomes of the packets. The models load from TowerDefense/kv6/Turrets/ the
   first time a gun stands; a missing file leaves the gun that much
   less visible, never the game down. KyroSpades is GPL-3.0-or-later.
   See LICENSE.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "chunk.h"
#include "common.h"
#include "map.h"
#include "matrix.h"
#include "model.h"
#include "particle.h"
#include "smoke_ext.h"
#include "sound.h"
#include "tracer.h"

static const float TURRET_TAU = 6.28318530718f;

/* Aim decode, kept in sync with the server's turret_yaw_pack and
   turret_pitch_pack: 128 steps around the circle (0 = wire +Y,
   positive toward +X) and 127 steps over the -80 climb..+80 descent
   (wire z is down, so a positive pitch looks below the horizon). */
static float turret_yaw(uint8_t pack) {
    return (float)pack * (TURRET_TAU / 128.0f) - TURRET_TAU * 0.5f;
}

static float turret_pitch(uint8_t pack) {
    return ((float)pack * (160.0f / 127.0f) - 80.0f) * (TURRET_TAU / 360.0f);
}

/* The aim as a client-space unit vector: client x = wire x, client
   y = 63 - wire z (up), client z = wire y. */
static void turret_aim_rad(float yaw, float pitch, float* x, float* y, float* z) {
    const float cp = cosf(pitch);
    *x = sinf(yaw) * cp;
    *y = -sinf(pitch);
    *z = cosf(yaw) * cp;
}

static void turret_aim(uint8_t yaw_pack, uint8_t pitch_pack, float* x, float* y, float* z) {
    turret_aim_rad(turret_yaw(yaw_pack), turret_pitch(pitch_pack), x, y, z);
}

/* The gun's feet: the ground face under the pillar. The wire names the
   pillar's LOWER block (cells z and z-1 stand under the model, wire
   cell L spanning client y 63-L..64-L), so the ground face under the
   pillar sits at client 63 - z; the model replaces the pillar that
   the hidden-cell pass keeps out of the terrain mesh. */
static void turret_pos(const struct smoke_turret* t, float* x, float* y, float* z) {
    *x = (float)t->x + 0.5f;
    *y = 63.0f - (float)t->z;
    *z = (float)t->y + 0.5f;
}

/* The muzzle's reach past the head pivot, per tier, then the seat
   every shot's show anchors to: the reach stretch and the world raise,
   both XRSpades' frozen values. */
static float turret_muzzle_distance(uint8_t level) {
    switch(level) {
        case 1: return 0.78f;
        case 2: return 2.0f;
        default: return 3.0f;
    }
}

static void turret_muzzle_seat(uint8_t level, float* reach, float* up) {
    switch(level) {
        case 1: *reach = 0.3f; *up = 0.0f; break;
        case 2: *reach = 0.1f; *up = 0.0f; break;
        default: *reach = -1.1f; *up = 0.38f; break;
    }
}

/* The models: the shared tripod, the tier's own head, the level-3
   minigun's barrels and the flying shells' own casing. Loaded once
   per run; a missing file keeps its model empty and the render skips
   it. The level-3 body and barrels ride XRSpades' own scale
   multipliers. */
static struct kv6_t turret_base;
static struct kv6_t turret_head1;
static struct kv6_t turret_head2;
static struct kv6_t turret_head3;
static struct kv6_t turret_barrels;
static struct kv6_t turret_casing;
static bool turret_models_tried = false;

static void turret_models_load(void) {
    if(turret_models_tried) return;
    turret_models_tried = true;
    kv6_reload(&turret_base, "TowerDefense/kv6/Turrets/TurretBaseMG.kv6", 0.1F);
    kv6_reload(&turret_head1, "TowerDefense/kv6/Turrets/TurretHeadMG1.kv6", 0.1F);
    kv6_reload(&turret_head2, "TowerDefense/kv6/Turrets/TurretHeadMG2.kv6", 0.1F);
    kv6_reload(&turret_head3, "TowerDefense/kv6/Turrets/TurretHeadMG3.kv6", 0.075F);
    kv6_reload(&turret_barrels, "TowerDefense/kv6/Turrets/TurretMG3Barrels.kv6", 0.065F);
    kv6_reload(&turret_casing, "TowerDefense/kv6/Turrets/Casing.kv6", 0.0125F);
}

/* Where the head pivots: on top of the base, the manual seat of
   XRSpades' HeadOrigin below it (world blocks). */
static float turret_head_height(void) {
    if(turret_base.voxel_count > 0 && turret_base.zsiz > 0)
        return (float)turret_base.zsiz * turret_base.scale - 0.1F;
    return 0.5F; /* no base model: keep the head near the ground */
}

/* The flying shells: XRSpades' SentryCasing kept simple - a seat,
   a throw, gravity, a bounce off the map, one shell drop, five
   seconds of flight. The short guns flip their shell left and
   behind; the minigun spits it right and forward from half a unit
   back. */
struct turret_casing {
    bool live;
    float x, y, z;    /* seat, client blocks */
    float vx, vy, vz; /* flight, blocks per second */
    float ax, ay, az; /* the aim frozen at the ejection */
    float age;        /* seconds in the air */
    uint8_t level;    /* the throw's own tier */
    uint8_t rot;      /* the tumble's random signs */
    bool bounced;     /* the shell drop has played */
};

#define TURRET_CASINGS_MAX 64
static struct turret_casing casings[TURRET_CASINGS_MAX];
static int casings_next;

static const float TURRET_CASING_LIFE = 5.0f;   /* XRSpades' five seconds */
static const float TURRET_CASING_BACK = -0.5f;  /* XRSpades' kSentryCasingFwd */
static const float TURRET_CASING_UP = 0.2f;
static const float TURRET_CASING_SPEED = 10.0f; /* XRSpades' flyDir * 10 */
static const float TURRET_CASING_GRAVITY = 32.0f;

/* The render scale per tier, XRSpades' own frozen sizes. */
static float turret_casing_scale(uint8_t level) {
    switch(level) {
        case 2: return 1.5f;
        case 3: return 2.0f;
        default: return 1.0f;
    }
}

/* The head's live pose, lerped toward the wire's aim while it keeps
   coming, the way XRSpades turns its sentries. */
struct turret_anim {
    bool live;
    float yaw, pitch; /* radians, the wire's convention */
    float flash;     /* seconds of muzzle flash left */
    float spin;      /* the level-3 barrels' roll speed, rad/s */
    float roll;      /* the level-3 barrels' roll angle, rad */
    float tick;      /* the spin tick's countdown, seconds */
};

static struct turret_anim anims[SMOKE_MAX];

static const float TURRET_TURN_SPEED = 4.0f; /* radians per second */
static const float TURRET_FLASH_TIME = 0.08f;
static const float TURRET_SPIN_KICK = 6.0f;   /* rad/s per shot, XRSpades' BarrelSpinAccel */
static const float TURRET_SPIN_MAX = 25.0f;   /* XRSpades' BarrelSpinMax */
static const float TURRET_SPIN_DOWN = 8.0f;   /* rad/s^2 of wind-down */
static const float TURRET_ROLL_WRAP = 100.0f; /* turns before the roll wraps */
static const float TURRET_RAD2DEG = 57.29578f;
static const float TURRET_TICK_MIN = 1.0f;        /* XRSpades' SpinTickMinSpeed, rad/s */
static const float TURRET_TICKS_PER_TURN = 2.0f;  /* XRSpades' SpinTicksPerRevolution */
static const float TURRET_TICK_VOLUME = 0.08f;    /* XRSpades' SpinTickVolume */

/* The guns' sounds: four samples a tier like XRSpades' fireChunks,
   played at the muzzle, plus the level-3 spin tick at the turret.
   sound_load warns and leaves the buffer empty when a file is
   missing, and sound_create no-ops on an empty buffer: a missing
   sample stays silent, never a crash. */
static struct Sound_wav fire_sounds[3][4];
static struct Sound_wav spin_tick;
static struct Sound_wav shell_drop1;
static struct Sound_wav shell_drop2;
static bool sounds_loaded = false;

static void turret_sounds_load(void) {
    if(sounds_loaded)
        return;
    sounds_loaded = true;
    for(int level = 1; level <= 3; ++level)
        for(int i = 0; i < 4; ++i) {
            char path[64];
            snprintf(path, sizeof(path), "TowerDefense/wav/FireTurretMG%d%d.wav", level, i + 1);
            sound_load(&fire_sounds[level - 1][i], path, 5.0f, 96.0f);
        }
    sound_load(&spin_tick, "TowerDefense/wav/SpinTick.wav", 1.0f, 32.0f);
    sound_load(&shell_drop1, "wav/misc/ShellDrop1.wav", 0.6f, 32.0f);
    sound_load(&shell_drop2, "wav/misc/ShellDrop2.wav", 0.6f, 32.0f);
}

static float wrap_angle(float a) {
    while(a > TURRET_TAU * 0.5f) a -= TURRET_TAU;
    while(a < -TURRET_TAU * 0.5f) a += TURRET_TAU;
    return a;
}

static float move_toward(float current, float target, float max_step) {
    if(target - current > max_step) return current + max_step;
    if(current - target > max_step) return current - max_step;
    return target;
}

static const struct smoke_turret* turret_by_id(uint8_t id) {
    for(int k = 0; k < smoke_ext_turret_count(); ++k) {
        const struct smoke_turret* t = smoke_ext_turret_get(k);
        if(t->id == id) return t;
    }
    return NULL;
}

/* The pillar cells each gun hides from the terrain mesh: wire cells z
   and z-1 are client cells 63-z and 64-z. Kept in step with the wire's
   list, so a gun the list stops naming gives its blocks back. */
static int hidden_cells[SMOKE_MAX][2][3];
static bool hidden_live[SMOKE_MAX][2];
/* The map the hidden cells belong to. A map that was replaced carries no
   pillar of ours, so the old cells must not be given back to it. */
static unsigned turret_map_generation = 0;
/* The connection the turrets belong to. A reconnect leaves the old world
   behind, so the turrets clean up after themselves when the generation
   moves on. */
static unsigned turret_connection_generation = 0;

/* Forgets the turret pillars and the shells in flight: a reconnect or a
   new map leaves the old world behind. The hidden cells are unhidden
   again, but the pillar's paint is only taken back when the map is still
   the one the paint went onto - on a new map those coordinates are real
   terrain, and carving air into them would be a corruption the server
   never asked for. */
void smoke_ext_turrets_reset(void) {
        bool same_map = turret_map_generation == map_generation();
        for(int id = 0; id < SMOKE_MAX; ++id)
                for(int j = 0; j < 2; ++j) {
                        if(!hidden_live[id][j]) continue;
                        chunk_set_cell_hidden(hidden_cells[id][j][0],
                                              hidden_cells[id][j][1],
                                              hidden_cells[id][j][2], false);
                        if(same_map)
                                map_set(hidden_cells[id][j][0], hidden_cells[id][j][1],
                                        hidden_cells[id][j][2], 0xFFFFFFFFu);
                        hidden_live[id][j] = false;
                }
        memset(hidden_cells, 0, sizeof hidden_cells);
        turret_map_generation = map_generation();
        /* the shells fly over the old world too */
        memset(casings, 0, sizeof casings);
        casings_next = 0;
        memset(anims, 0, sizeof anims);
}

/* The pillar's own colour by tier, the reference's own greens: the
   mesh hides the cells, but the map's word is what a dig's crumbs and
   a spade's burst show. */
static unsigned int turret_pillar_color(uint8_t level) {
    switch(level) {
        case 1: return rgb(0x00, 0xBE, 0x00);
        case 2: return rgb(0x00, 0x8C, 0x00);
        default: return rgb(0x00, 0x50, 0x00);
    }
}

static void turret_hidden_sync(void) {
    bool named[SMOKE_MAX] = {false};
    for(int k = 0; k < smoke_ext_turret_count(); ++k)
        named[smoke_ext_turret_get(k)->id] = true;
    /* A gun the list stopped naming gives its blocks back first: a
       replaced list releases before it claims. */
    for(int id = 0; id < SMOKE_MAX; ++id) {
        if(named[id]) continue;
        for(int j = 0; j < 2; ++j) {
            if(!hidden_live[id][j]) continue;
            chunk_set_cell_hidden(hidden_cells[id][j][0],
                                  hidden_cells[id][j][1],
                                  hidden_cells[id][j][2], false);
            map_set(hidden_cells[id][j][0], hidden_cells[id][j][1],
                    hidden_cells[id][j][2], 0xFFFFFFFFu);
            hidden_live[id][j] = false;
        }
    }
    for(int k = 0; k < smoke_ext_turret_count(); ++k) {
        const struct smoke_turret* t = smoke_ext_turret_get(k);
        const int cell[2][3] = {
            { t->x, 63 - (int)t->z, t->y },
            { t->x, 64 - (int)t->z, t->y },
        };
        for(int j = 0; j < 2; ++j) {
            if(hidden_live[t->id][j] && hidden_cells[t->id][j][0] == cell[j][0] &&
               hidden_cells[t->id][j][1] == cell[j][1] &&
               hidden_cells[t->id][j][2] == cell[j][2])
                continue;
            if(hidden_live[t->id][j]) {
                chunk_set_cell_hidden(hidden_cells[t->id][j][0],
                                      hidden_cells[t->id][j][1],
                                      hidden_cells[t->id][j][2], false);
                map_set(hidden_cells[t->id][j][0], hidden_cells[t->id][j][1],
                        hidden_cells[t->id][j][2], 0xFFFFFFFFu);
            }
            chunk_set_cell_hidden(cell[j][0], cell[j][1], cell[j][2], true);
            map_set(cell[j][0], cell[j][1], cell[j][2], turret_pillar_color(t->level));
            for(int c = 0; c < 3; ++c)
                hidden_cells[t->id][j][c] = cell[j][c];
            hidden_live[t->id][j] = true;
        }
    }
}

void smoke_ext_turrets_update(float dt) {
    /* A new connection or a new map leaves the old world behind: the
       hidden cells and the paint have to go with it. The cleanup waits
       for the next tick, so the parser stays independent of the map and
       the chunk queue. */
    if(turret_connection_generation != smoke_ext_generation() ||
       turret_map_generation != map_generation()) {
        turret_connection_generation = smoke_ext_generation();
        smoke_ext_turrets_reset();
    }

    if(dt <= 0.0f) return;

    turret_sounds_load();
    turret_hidden_sync();

    /* The join can eat a rebuild: the map loads and remeshes while the
       turret list lands, and a chunk whose rebuild was lost keeps the
       mesh it had before its cells were hidden. Ask again on a slow
       beat: a live gun's chunks refile every two seconds, so a lost
       rebuild heals within the beat. */
    static float refile_beat;
    refile_beat += dt;
    if(refile_beat >= 2.0f) {
        refile_beat = 0.0f;
        for(int id = 0; id < SMOKE_MAX; ++id)
            for(int j = 0; j < 2; ++j)
                if(hidden_live[id][j])
                    chunk_refile_cell(hidden_cells[id][j][0], hidden_cells[id][j][1],
                                      hidden_cells[id][j][2]);
    }

    /* The anim table follows the wire's list: a gun the list stopped
       naming is gone, its entry resets so the id can be reused. */
    bool seen[SMOKE_MAX] = {false};
    for(int k = 0; k < smoke_ext_turret_count(); ++k) {
        const struct smoke_turret* t = smoke_ext_turret_get(k);
        struct turret_anim* a = &anims[t->id];
        seen[t->id] = true;
        if(!a->live) {
            a->live = true;
            a->yaw = turret_yaw(t->yaw_pack);
            a->pitch = turret_pitch(t->pitch_pack);
            a->flash = 0.0f;
            a->spin = 0.0f;
            a->roll = 0.0f;
            a->tick = 0.0f;
        } else {
            /* The turn lands on the wire's own angle, never a rounded
               neighbour of it: the last step inside reach snaps exact. */
            const float target_yaw = turret_yaw(t->yaw_pack);
            const float delta = wrap_angle(target_yaw - a->yaw);
            const float step = TURRET_TURN_SPEED * dt;
            if(delta > step)
                a->yaw += step;
            else if(delta < -step)
                a->yaw -= step;
            else
                a->yaw = target_yaw;
            a->pitch = move_toward(a->pitch, turret_pitch(t->pitch_pack),
                                   TURRET_TURN_SPEED * dt);
        }
        if(a->flash > 0.0f) {
            a->flash -= dt;
            if(a->flash < 0.0f) a->flash = 0.0f;
        }
        /* The level-3 barrels wind down between shots: XRSpades'
           own numbers, decay first so a dead spin never rolls. */
        if(t->level == 3) {
            a->spin -= TURRET_SPIN_DOWN * dt;
            if(a->spin < 0.0f) a->spin = 0.0f;
            a->roll += a->spin * dt;
            if(a->roll > TURRET_TAU * TURRET_ROLL_WRAP)
                a->roll -= TURRET_TAU * TURRET_ROLL_WRAP;
            /* The spin's tick: two clicks a revolution while the
               barrels actually turn, re-armed to zero when they stop
               so a fresh burst's first click is instant. A quiet
               close click at the turret, XRSpades' own recipe. */
            if(a->spin > TURRET_TICK_MIN) {
                a->tick -= dt;
                if(a->tick <= 0.0f) {
                    float tx, ty, tz;
                    turret_pos(t, &tx, &ty, &tz);
                    sound_create_volume(SOUND_WORLD, &spin_tick, tx, ty, tz,
                                        TURRET_TICK_VOLUME);
                    a->tick += TURRET_TAU / (a->spin * TURRET_TICKS_PER_TURN);
                }
            } else {
                a->tick = 0.0f;
            }
        }
    }
    for(int id = 0; id < SMOKE_MAX; ++id)
        if(!seen[id] && anims[id].live)
            memset(&anims[id], 0, sizeof(struct turret_anim));

    /* One show per shot: a warm puff and a tracer along the wire's own
       aim - not the lerped head, which may still be catching up - so
       the show goes where the damage went. A shot for a gun the state
       never named waits for the five-second refresh. */
    /* The shells fly on their own, gun or no gun: gravity, a bounce
       off the map, one shell drop, then gone at XRSpades' own five
       seconds. The loop runs before the shots, so a fresh shell
       waits for the next step to fly, like the skin. */
    for(int k = 0; k < TURRET_CASINGS_MAX; ++k) {
        struct turret_casing* c = &casings[k];
        if(!c->live)
            continue;
        c->age += dt;
        if(c->age >= TURRET_CASING_LIFE) {
            c->live = false;
            continue;
        }
        c->vy -= TURRET_CASING_GRAVITY * dt;
        float mvx = c->vx * dt;
        float mvy = c->vy * dt;
        float mvz = c->vz * dt;
        bool hit = false;
        if(mvx != 0.0f && !map_isair(c->x + mvx, c->y, c->z)) {
            mvx = 0.0f;
            c->vx = -c->vx * 0.6f;
            hit = true;
        }
        if(mvy != 0.0f && !map_isair(c->x, c->y + mvy, c->z)) {
            mvy = 0.0f;
            c->vy = -c->vy * 0.6f;
            hit = true;
        }
        if(mvz != 0.0f && !map_isair(c->x, c->y, c->z + mvz)) {
            mvz = 0.0f;
            c->vz = -c->vz * 0.6f;
            hit = true;
        }
        if(hit && !c->bounced) {
            c->bounced = true;
            sound_create(SOUND_WORLD,
                         rand() % 2 ? &shell_drop1 : &shell_drop2,
                         c->x, c->y, c->z);
        }
        c->x += mvx;
        c->y += mvy;
        c->z += mvz;
    }

    uint8_t id = 0;
    while(smoke_ext_shot_pop(&id)) {
        const struct smoke_turret* t = turret_by_id(id);
        if(!t) continue;
        anims[id].flash = TURRET_FLASH_TIME;
        if(t->level == 3) {
            /* each shot kicks the spin up, capped at XRSpades' own max */
            anims[id].spin += TURRET_SPIN_KICK;
            if(anims[id].spin > TURRET_SPIN_MAX)
                anims[id].spin = TURRET_SPIN_MAX;
        }

        float fx, fy, fz;
        turret_aim(t->yaw_pack, t->pitch_pack, &fx, &fy, &fz);
        float px, py, pz;
        turret_pos(t, &px, &py, &pz);
        const float hy = py + turret_head_height();
        float seat_reach, seat_up;
        turret_muzzle_seat(t->level, &seat_reach, &seat_up);
        const float reach = turret_muzzle_distance(t->level) + seat_reach;
        const float mx = px + fx * reach;
        const float my = hy + fy * reach + seat_up;
        const float mz = pz + fz * reach;
        /* The flash: one fast wink for the short guns, the minigun's
           four winks at the muzzle, each a breath ahead of the last. */
        if(t->level == 3) {
            for(int k = 0; k < 4; ++k)
                particle_create_flash(rgb(255, 200, 130),
                                      mx + fx * 0.1F * (float)k,
                                      my + fy * 0.1F * (float)k,
                                      mz + fz * 0.1F * (float)k, 0.2F, 1);
        } else {
            particle_create_flash(rgb(255, 200, 130), mx, my, mz, 0.5F, 1);
        }
        tracer_add(1, mx, my, mz, fx * 48.0F, fy * 48.0F, fz * 48.0F);
        /* The shot's own sound at the muzzle: a random pick of the
           tier's four samples, XRSpades' own reach and volume. */
        sound_create(SOUND_WORLD, &fire_sounds[t->level - 1][rand() % 4], mx, my, mz);
        /* The ejected casing: the short guns flip their shell left and
           behind off the head pivot, the minigun spits it right and
           forward from half a unit back. XRSpades' own throws. */
        struct turret_casing* c = &casings[casings_next];
        casings_next = (casings_next + 1) % TURRET_CASINGS_MAX;
        c->live = true;
        c->level = t->level;
        c->age = 0.0f;
        c->bounced = false;
        c->rot = (uint8_t)(rand() & 3);
        c->ax = fx;
        c->ay = fy;
        c->az = fz;
        c->x = px;
        c->y = hy;
        c->z = pz;
        if(t->level == 3) {
            c->x -= fx * 0.5f;
            c->y -= fy * 0.5f;
            c->z -= fz * 0.5f;
            c->vx = (fx * 0.5f - fz) * TURRET_CASING_SPEED;
            c->vy = (fy * 0.5f + TURRET_CASING_UP) * TURRET_CASING_SPEED;
            c->vz = (fz * 0.5f + fx) * TURRET_CASING_SPEED;
        } else {
            c->vx = (fx * TURRET_CASING_BACK + fz) * TURRET_CASING_SPEED;
            c->vy = (fy * TURRET_CASING_BACK + TURRET_CASING_UP) * TURRET_CASING_SPEED;
            c->vz = (fz * TURRET_CASING_BACK - fx) * TURRET_CASING_SPEED;
        }
    }
}

/* The shells draw before the guns: their own seats, the frozen aim
   for the frame, the tumble XRSpades spins them with, and the
   tier's own size. */
static void turret_casings_render(void) {
    if(turret_casing.voxel_count == 0) return;
    for(int k = 0; k < TURRET_CASINGS_MAX; ++k) {
        struct turret_casing* c = &casings[k];
        if(!c->live) continue;
        const float s = turret_casing_scale(c->level);
        const float tumble = c->age * 5.0f * TURRET_RAD2DEG;
        matrix_push(matrix_model);
        matrix_translate(matrix_model, c->x, c->y, c->z);
        matrix_pointAt(matrix_model, c->ax, c->ay, c->az);
        matrix_rotate(matrix_model, 90.0F, 0.0F, 1.0F, 0.0F);
        matrix_rotate(matrix_model, (c->rot & 1) ? tumble : -tumble, 1.0F, 0.0F, 0.0F);
        matrix_rotate(matrix_model, (c->rot & 2) ? tumble : -tumble, 0.0F, 1.0F, 0.0F);
        matrix_scale3(matrix_model, s);
        kv6_calclight((int)c->x, (int)c->y, (int)c->z);
        matrix_upload();
        kv6_render(&turret_casing, 0);
        matrix_pop(matrix_model);
    }
}

void smoke_ext_turrets_render(void) {
    if(smoke_ext_turret_count() == 0) return;
    turret_models_load();
    turret_casings_render();

    for(int k = 0; k < smoke_ext_turret_count(); ++k) {
        const struct smoke_turret* t = smoke_ext_turret_get(k);
        float px, py, pz;
        turret_pos(t, &px, &py, &pz);
        if(!map_object_visible(px, py, pz)) continue;

        /* The base: the tripod's canvas bottom on the ground face, its
           canvas centred on the cell - kv6_render seats a model by its
           pivot, so the seat pays the pivot its due. */
        if(turret_base.voxel_count > 0) {
            const float s = turret_base.scale;
            matrix_push(matrix_model);
            matrix_translate(matrix_model,
                             px + ((float)turret_base.xsiz * 0.5F - turret_base.xpiv) * s,
                             py + turret_base.zpiv * s,
                             pz + ((float)turret_base.ysiz * 0.5F - turret_base.ypiv) * s);
            kv6_calclight((int)px, (int)py, (int)pz);
            matrix_upload();
            kv6_render(&turret_base, 0);
            matrix_pop(matrix_model);
        }

        /* The head: aimed along the live pose, the player head's own
           recipe (pointAt, then the 90-degree model fix). The level-3
           body and barrels ride XRSpades' own seats in the aim's own
           frame (model Z points down): the body a quarter block
           forward and three quarters up; the barrels at the body's
           seat less their own - a touch forward of the head pivot,
           at its own height. */
        struct kv6_t* head = t->level == 1 ? &turret_head1
                          : t->level == 2 ? &turret_head2
                          : &turret_head3;
        const struct turret_anim* a = &anims[t->id];
        if(head->voxel_count > 0 && a->live) {
            float fx, fy, fz;
            turret_aim_rad(a->yaw, a->pitch, &fx, &fy, &fz);
            const float hy = py + turret_head_height();
            const bool l3 = t->level == 3;
            const float sy = sinf(a->yaw), cy = cosf(a->yaw);
            matrix_push(matrix_model);
            if(l3)
                matrix_translate(matrix_model, px + sy * 0.25F, hy + 0.75F, pz + cy * 0.25F);
            else
                matrix_translate(matrix_model, px, hy, pz);
            matrix_pointAt(matrix_model, fx, fy, fz);
            matrix_rotate(matrix_model, 90.0F, 0.0F, 1.0F, 0.0F);
            kv6_calclight((int)px, (int)hy, (int)pz);
            matrix_upload();
            kv6_render(head, 0);
            matrix_pop(matrix_model);

            /* The level-3 minigun's barrels ride the head's own frame.
               The barrel ring is concentric with the kv6 pivot, so
               the roll is a plain spin about the model's long axis:
               Z, the axis the head's 90 degree turn maps onto the
               aim. */
            if(l3 && turret_barrels.voxel_count > 0) {
                matrix_push(matrix_model);
                matrix_translate(matrix_model, px + sy * 0.18F, hy + 0.05F, pz + cy * 0.18F);
                matrix_pointAt(matrix_model, fx, fy, fz);
                matrix_rotate(matrix_model, 90.0F, 0.0F, 1.0F, 0.0F);
                matrix_rotate(matrix_model, a->roll * TURRET_RAD2DEG, 0.0F, 0.0F, 1.0F);
                kv6_calclight((int)px, (int)hy, (int)pz);
                matrix_upload();
                kv6_render(&turret_barrels, 0);
                matrix_pop(matrix_model);
            }
        }
    }
}
