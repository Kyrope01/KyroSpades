/* The smoke extension's boss balls made flesh: sub 7's list drawn as
   tumbling masses of pieces cut from the TowerDefense player zombies.
   The bearings and the spin come from the wire; the centre eases onto
   the wire's word between the moves, and the roll accumulates. The
   tentacles grow out of the same wire ids XRspades seeds its pulses
   by, the two seekers aim at the near local player, and the blood
   pours while it rolls and gushes when the wire's hp falls. The death
   burst waits on its own pass, the shooter's damage number rides the
   parser's sub 9, and the ball stands in its black xray silhouette
   wherever the world hides it. KyroSpades is
   GPL-3.0-or-later. See LICENSE. */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "config.h"
#include "map.h"
#include "matrix.h"
#include "model.h"
#include "particle.h"
#include "player.h"
#include "smoke_ext.h"

/* XRspades' own boss constants, kept at its defaults. */
static const float BOSS_TAU = 6.28318530718f;
static const float BOSS_RADIUS = 2.8f;   /* the ball's radius, in blocks */
static const float BOSS_FOLLOW = 12.0f; /* the centre's ease, per second */
static const float BOSS_SCALE = 0.1F;    /* the parts' kv6 scale */
static const float BOSS_SINK = 1.0f;    /* the ground's bite out of the ball */
static const float BOSS_RAD2DEG = 57.29578f;

/* XRspades' own tentacle numbers: the seeded pulses' growth window,
   the segment chain's spacing and overlap, the taper to the tip, the
   colours the Boomer's tentacles wear (its red and its dim red), and
   the seekers' trigger range, pace and pulse. */
static const float BOSS_TENT_SHOW = 0.22f;
static const float BOSS_TENT_SPACING = 0.25f;
static const float BOSS_TENT_OVERLAP = 1.8f;
static const float BOSS_TENT_TAPER = 0.45f;
static const unsigned int BOSS_TENT_RED = 0xFF2020U;
static const unsigned int BOSS_TENT_DARK = 0x8F1010U;
static const float BOSS_SEEK_RANGE = 15.0f;
static const float BOSS_SEEK_RATE = 1.7f;
static const float BOSS_SEEK_PULSE = 1.2f;

/* XRspades' own blood numbers: the pour while it rolls, the gush a
   fall of the wire's hp draws, its per-point share and its bounds. */
static const float BOSS_BLOOD_RATE = 80.0f;
static const float BOSS_HURT_PER_HP = 0.25f;
static const int BOSS_HURT_MIN = 3;
static const int BOSS_HURT_MAX = 48;

/* The zombie outfits in the wire's own order, and the parts every ball
   is cut into. The loads are guarded: a part the folder does not ship
   stays an empty model and is simply skipped. */
static const char* const boss_outfits[9] = {
    "ZombieGrunt1", "ZombieGrunt2", "ZombieGrunt3", "ZombieBoomer",
    "ZombieLeaper", "ZombiePurple", "ZombieSpitter", "ZombieTank",
    "ZombieYellow"
};
static const char* const boss_parts[6] = {
    "Torso.kv6", "Head.kv6", "Arm.kv6",
    "ArmRight.kv6", "Leg.kv6", "LegRight.kv6"
};

static struct kv6_t boss_models[9][6];
static bool boss_models_tried = false;

static void boss_models_load(void) {
    if(boss_models_tried) return;
    boss_models_tried = true;
    for(int v = 0; v < 9; ++v)
        for(int p = 0; p < 6; ++p) {
            char path[96];
            snprintf(path, sizeof(path), "TowerDefense/kv6/Player/%s/%s",
                     boss_outfits[v], boss_parts[p]);
            kv6_reload(&boss_models[v][p], path, BOSS_SCALE);
        }
}

/* The tentacle kv6 ships neutral greys, the XRspades convention for a
   model the boss tints with its own reds: one copy wears the bright
   red the tentacles rest in, the other the dim red the fury blinks
   them to. The tint keeps each voxel's alpha byte, the compressed
   normal the shading reads, and lands before the first draw, so the
   lazily built display lists wear it; a settings rebuild reads the
   voxels back and keeps it. */
static struct kv6_t boss_tent[2];
static bool boss_tents_tried = false;
static bool boss_tents_ok = false;
static float boss_tent_len = 1.0f; /* the long axis, in voxels */

static void boss_tentacles_load(void) {
    if(boss_tents_tried) return;
    boss_tents_tried = true;
    if(kv6_reload(&boss_tent[0], "TowerDefense/kv6/Boss/Tentacle.kv6", 1.0F) != 0)
        return;
    if(kv6_reload(&boss_tent[1], "TowerDefense/kv6/Boss/Tentacle.kv6", 1.0F) != 0)
        return;
    for(int i = 0; i < 2; ++i)
        for(int k = 0; k < boss_tent[i].voxel_count; ++k)
            boss_tent[i].voxels[k].color =
                (boss_tent[i].voxels[k].color & 0xFF000000U)
                | (i == 0 ? BOSS_TENT_RED : BOSS_TENT_DARK);
    /* XRspades centres each segment on its bounding box; Kyro anchors
       the kv6's own pivot. Measure the box once, in the model's own
       axes (the file's z is the model's y, the file's y the model's
       z), and stand the pivots on its centre: the renderer's own
       pivot shift then lands the centre on the segment's place. */
    float lo[3] = {1.0e9f, 1.0e9f, 1.0e9f}, hi[3] = {-1.0e9f, -1.0e9f, -1.0e9f};
    for(int k = 0; k < boss_tent[0].voxel_count; ++k) {
        const struct kv6_voxel* v = &boss_tent[0].voxels[k];
        const float p[3] = {(float)v->x, (float)v->z, (float)v->y};
        for(int ax = 0; ax < 3; ++ax) {
            if(p[ax] < lo[ax]) lo[ax] = p[ax];
            if(p[ax] > hi[ax]) hi[ax] = p[ax];
        }
    }
    boss_tent[0].xpiv = boss_tent[1].xpiv = (lo[0] + hi[0]) * 0.5f;
    boss_tent[0].zpiv = boss_tent[1].zpiv = (lo[1] + hi[1]) * 0.5f;
    boss_tent[0].ypiv = boss_tent[1].ypiv = (lo[2] + hi[2]) * 0.5f;
    boss_tent_len = hi[1] - lo[1] + 1.0f;
    if(boss_tent_len < 1.0f) boss_tent_len = 1.0f;
    boss_tents_ok = true;
}

/* The roll's own arithmetic: row-major 3x3 matrices, an axis rotation
   in Rodrigues' shape, and the two products the frame needs. */
static void boss_mat_identity(float* m) {
    memset(m, 0, 9 * sizeof(float));
    m[0] = m[4] = m[8] = 1.0f;
}

static void boss_mat_axis(float* m, float ux, float uy, float uz, float angle) {
    const float c = cosf(angle), s = sinf(angle), t = 1.0f - c;
    m[0] = t * ux * ux + c;       m[1] = t * ux * uy - s * uz; m[2] = t * ux * uz + s * uy;
    m[3] = t * ux * uy + s * uz;  m[4] = t * uy * uy + c;      m[5] = t * uy * uz - s * ux;
    m[6] = t * ux * uz - s * uy;  m[7] = t * uy * uz + s * ux;  m[8] = t * uz * uz + c;
}

static void boss_mat_mul(float* out, const float* a, const float* b) {
    float t[9];
    for(int r = 0; r < 3; ++r)
        for(int c = 0; c < 3; ++c)
            t[3 * r + c] = a[3 * r] * b[c] + a[3 * r + 1] * b[3 + c]
                         + a[3 * r + 2] * b[6 + c];
    memcpy(out, t, sizeof t);
}

static void boss_mat_vec(const float* m, float x, float y, float z,
                         float* ox, float* oy, float* oz) {
    *ox = m[0] * x + m[1] * y + m[2] * z;
    *oy = m[3] * x + m[4] * y + m[5] * z;
    *oz = m[6] * x + m[7] * y + m[8] * z;
}

/* The eased centre and the accumulated roll, one per ball, keyed on
   the wire's own id like the turret anims. The age drives the
   tentacles' seeded pulses, the seek swells the two aimers in as the
   local player stands near, and the blood's carry and last wire hp
   keep the pour and the gush on their own paces. */
struct boss_anim {
    bool live;
    uint8_t id;
    float x, y, z;   /* client blocks, the eased centre */
    float orient[9]; /* the roll, row-major */
    float age;        /* seconds since the ball took its seat */
    float seek;        /* the seekers' growth, 0..1 */
    float blood_carry; /* the trail pour's fraction accumulator */
    int hp_last;       /* the last wire hp: a fall is the hurt gush */
    bool hp_known;     /* false until a move has named the hp */
};

static struct boss_anim anims[SMOKE_BOSS_MAX];

/* The wire's z points down and its y rides north: the client's place
   of the same word, in blocks. */
static void boss_client(float wx, float wy, float wz,
                        float* x, float* y, float* z) {
    *x = wx;
    *y = 63.0f - wz;
    *z = wy;
}

/* The blood's own drops: the trail's pour and the gush a hit draws,
   the game's particle cubes in the wound's dark red, jittered the way
   the map jitters its own colours. */
static void boss_blood_drop(float x, float y, float z, float speed,
                            float min_size, float max_size) {
    const unsigned char r = (unsigned char)(112 + (rand() & 31));
    particle_create(rgba(r, 0, 0, 255), x, y, z, speed, 0.5f, 1, min_size, max_size);
}

static void boss_blood_gush(const struct boss_anim* a, int count) {
    for(int i = 0; i < count; ++i)
        boss_blood_drop(a->x, a->y, a->z, 9.0f, 0.35f, 0.5f);
}

/* The seeded pulses' own dice: the xorshift XRspades seeds off the
   wire id and the pulse's own place, so every client grows the same
   tentacle at the same beat. */
static unsigned int boss_seed_next(unsigned int* seed) {
    *seed ^= *seed << 13;
    *seed ^= *seed >> 17;
    *seed ^= *seed << 5;
    return *seed;
}

/* The straight tentacles' growth: the pulse's first share swells the
   tentacle out of the centre and the rest of it retracts it back in. */
static float boss_tent_growth(float u) {
    if(u >= BOSS_TENT_SHOW) return 0.0f;
    return sinf(0.5f * BOSS_TAU * (u / BOSS_TENT_SHOW));
}

/* The colour a tentacle wears this frame: the Boomer's red at rest,
   and in the fury the shade flips between that red and its dim red
   four times a second, offset by the tentacle's own place in the
   beat. */
static struct kv6_t* boss_tent_color(bool fury, float age, float offset) {
    if(!fury) return &boss_tent[0];
    float phase = fmodf(age * 4.0f + offset, 1.0f);
    if(phase < 0.0f) phase += 1.0f;
    return phase < 0.5f ? &boss_tent[0] : &boss_tent[1];
}

/* One segment of a tentacle's chain: drawn well over its step along
   the curve so the joints overlap on a bend, standing at its place
   with the kv6's long axis - the capped end - along the tangent. The
   scale keeps the chain on its spacing and wears the taper. */
static void boss_draw_segment(struct kv6_t* model, float atx, float aty, float atz,
                              float tx, float ty, float tz, float size) {
    const float tl = sqrtf(tx * tx + ty * ty + tz * tz);
    if(tl < 0.001f) return;
    const float kv = BOSS_TENT_SPACING * BOSS_TENT_OVERLAP * size / boss_tent_len;
    matrix_push(matrix_model);
    matrix_translate(matrix_model, atx, aty, atz);
    matrix_pointAt(matrix_model, tx / tl, ty / tl, tz / tl);
    /* the long axis is the file's z, the model's y: stand it on the
       pointAt frame's x before the frame carries it onto the tangent */
    matrix_rotate(matrix_model, -90.0F, 0.0F, 0.0F, 1.0F);
    matrix_scale3(matrix_model, kv);
    kv6_calclight((int)atx, (int)aty, (int)atz);
    matrix_upload();
    kv6_render(model, 0);
    matrix_pop(matrix_model);
}

/* The tentacles: one per fourth live limb piece, growing out of the
   ball along the limb's own bearing, curled at its free end, plus the
   two seekers aimed at the local player while they stand within the
   trigger range. Every number is seeded off the wire id the way
   XRspades seeds it, so the tentacles grow the same on every client. */
static void boss_tentacles_render(const struct smoke_boss* ball,
                                  const struct boss_anim* a) {
    if(!boss_tents_ok) return;
    /* The limb the pulses are sized against: the first live limb the
       wire sent, its length in blocks; a boss with no limb to measure
       falls back to a share of the radius. */
    float limb_len = 0.0f;
    for(int p = 0; p < ball->piece_count; ++p) {
        const struct smoke_boss_piece* piece = &ball->pieces[p];
        if(!piece->alive || piece->part < 2 || piece->part > 5 || piece->variant > 8)
            continue;
        const struct kv6_t* m = &boss_models[piece->variant][piece->part];
        if(m->voxel_count == 0) continue;
        limb_len = m->zsiz * BOSS_SCALE;
        break;
    }
    if(limb_len < 0.05f) limb_len = BOSS_RADIUS * 0.35f;

    const float basex = a->x, basey = a->y - BOSS_SINK, basez = a->z;

    /* The straight tentacles, along their limbs' own bearings. */
    int limb_count = 0;
    for(int pi = 0; pi < ball->piece_count; ++pi) {
        const struct smoke_boss_piece* piece = &ball->pieces[pi];
        if(!piece->alive || piece->part < 2 || piece->part > 5 || piece->variant > 8)
            continue;
        if((limb_count++ & 3) != 0) continue; /* one per fourth limb */
        unsigned int seed = 0x9E3779B9u * ball->id + 0x85EBCA6Bu
                          + 0x1B873593u * (unsigned int)pi;
        const float period = 8.0f
            + (float)(boss_seed_next(&seed) >> 8) * (7.0f / 16777216.0f);
        const float phase = (float)(boss_seed_next(&seed) >> 8) * (1.0f / 16777216.0f);
        const float pulse = ball->fury ? period * (1.0f / 3.0f) : period;
        float u = fmodf(a->age / pulse + phase, 1.0f);
        if(u < 0.0f) u += 1.0f;
        const float g = boss_tent_growth(u);
        if(g < 0.02f) continue;
        struct kv6_t* tint = boss_tent_color(ball->fury, a->age, phase);
        const float st = sinf(piece->theta), ct = cosf(piece->theta);
        const float cp = cosf(piece->phi), sp = sinf(piece->phi);
        const float dx = st * cp, dy = sp, dz = ct * cp;
        const float strand = BOSS_RADIUS + limb_len;
        /* the tip's curl: a lateral bow, seeded per tentacle, that
           grows with the square of the length - the tentacle leaves
           the centre straight and bends toward its free end */
        float b1x = dz, b1y = 0.0f, b1z = -dx; /* cross(up, dir) */
        float b1l2 = b1x * b1x + b1y * b1y + b1z * b1z;
        if(b1l2 < 0.001f) { b1x = 1.0f; b1l2 = 1.0f; }
        const float b1l = sqrtf(b1l2);
        b1x /= b1l; b1z /= b1l;
        const float b2x = dy * b1z - dz * b1y, b2y = dz * b1x - dx * b1z,
                    b2z = dx * b1y - dy * b1x;
        const float b2l = sqrtf(b2x * b2x + b2y * b2y + b2z * b2z);
        const float bow_a = (float)(boss_seed_next(&seed) >> 8) * (BOSS_TAU / 16777216.0f);
        const float bc = cosf(bow_a) * 0.35f / (b2l > 0.0001f ? b2l : 1.0f);
        const float bs = sinf(bow_a) * 0.35f / (b2l > 0.0001f ? b2l : 1.0f);
        const float bwx = b1x * bc + b2x * bs, bwy = b1y * bc + b2y * bs,
                    bwz = b1z * bc + b2z * bs;
        const int n = max(6, min(16, (int)(strand / BOSS_TENT_SPACING + 0.5f)));
        for(int i = 0; i < n; ++i) {
            const float s0 = (float)i / n, s1 = (float)(i + 1) / n;
            if((s0 + s1) * 0.5f > g) break; /* past the grown share */
            const float p0x = dx * (strand * s0) + bwx * (strand * s0 * s0);
            const float p0y = dy * (strand * s0) + bwy * (strand * s0 * s0);
            const float p0z = dz * (strand * s0) + bwz * (strand * s0 * s0);
            const float p1x = dx * (strand * s1) + bwx * (strand * s1 * s1);
            const float p1y = dy * (strand * s1) + bwy * (strand * s1 * s1);
            const float p1z = dz * (strand * s1) + bwz * (strand * s1 * s1);
            float w0x, w0y, w0z, w1x, w1y, w1z;
            boss_mat_vec(a->orient, p0x, p0y, p0z, &w0x, &w0y, &w0z);
            boss_mat_vec(a->orient, p1x, p1y, p1z, &w1x, &w1y, &w1z);
            boss_draw_segment(tint,
                basex + (w0x + w1x) * 0.5f, basey + (w0y + w1y) * 0.5f,
                basez + (w0z + w1z) * 0.5f,
                w1x - w0x, w1y - w0y, w1z - w0z,
                1.0f - BOSS_TENT_TAPER * (s0 + s1) * 0.5f);
        }
    }

    /* The two seeker tentacles, aimed at the local player while they
       stand within the trigger range: pulsing at their own quicker
       pace, one each side of the aim, curling at the free end, the
       curl redrawn every pulse. */
    if(a->seek < 0.02f) return;
    const struct Player* me = &players[local_player_id];
    if(!me->connected || !me->alive) return;
    float aimx = me->physics.eye.x - basex;
    float aimy = me->physics.eye.y - basey;
    float aimz = me->physics.eye.z - basez;
    const float aiml2 = aimx * aimx + aimy * aimy + aimz * aimz;
    if(aiml2 < 0.001f) return;
    const float aiml = sqrtf(aiml2);
    aimx /= aiml; aimy /= aiml; aimz /= aiml;
    float u = fmodf(a->age / BOSS_SEEK_PULSE, 1.0f);
    if(u < 0.0f) u += 1.0f;
    const float g = sinf(BOSS_TAU * 0.5f * u) * a->seek;
    if(g < 0.02f) return;
    const float seek_len = (BOSS_RADIUS + limb_len) * 0.625f;
    const int seek_n = max(6, min(16, (int)(seek_len / BOSS_TENT_SPACING + 0.5f)));
    for(int k = 0; k < 2; ++k) {
        const float side = k == 0 ? 1.0f : -1.0f;
        /* one each side of the aim: a yaw offset and a small pitch
           offset of opposite signs, so the two never cover each other */
        const float ca = cosf(0.12f * side), sa = sinf(0.12f * side);
        float dirx = aimx * ca + aimz * sa;
        float diry = aimy + 0.06f * side;
        float dirz = aimz * ca - aimx * sa;
        const float dirl = sqrtf(dirx * dirx + diry * diry + dirz * dirz);
        if(dirl < 0.001f) continue;
        dirx /= dirl; diry /= dirl; dirz /= dirl;
        /* the tip's curl, redrawn every pulse: a lateral bow seeded
           off the pulse's own number, so no two cycles curl the same */
        unsigned int seed = 0x9E3779B9u * ball->id + 0x85EBCA6Bu
            + 0x1B873593u * ((unsigned int)(a->age / BOSS_SEEK_PULSE) * 2u
                             + (unsigned int)k);
        float b1x = dirz, b1y = 0.0f, b1z = -dirx;
        float b1l2 = b1x * b1x + b1y * b1y + b1z * b1z;
        if(b1l2 < 0.001f) { b1x = 1.0f; b1l2 = 1.0f; }
        const float b1l = sqrtf(b1l2);
        b1x /= b1l; b1z /= b1l;
        const float b2x = diry * b1z - dirz * b1y, b2y = dirz * b1x - dirx * b1z,
                    b2z = dirx * b1y - diry * b1x;
        const float b2l = sqrtf(b2x * b2x + b2y * b2y + b2z * b2z);
        const float bow_a = (float)(boss_seed_next(&seed) >> 8) * (BOSS_TAU / 16777216.0f);
        const float bc = cosf(bow_a) * 0.30f / (b2l > 0.0001f ? b2l : 1.0f);
        const float bs = sinf(bow_a) * 0.30f / (b2l > 0.0001f ? b2l : 1.0f);
        const float bwx = b1x * bc + b2x * bs, bwy = b1y * bc + b2y * bs,
                    bwz = b1z * bc + b2z * bs;
        struct kv6_t* tint = boss_tent_color(ball->fury, a->age, k == 0 ? 0.25f : 0.75f);
        for(int j = 0; j < seek_n; ++j) {
            const float s0 = (float)j / seek_n, s1 = (float)(j + 1) / seek_n;
            if((s0 + s1) * 0.5f > g) break;
            const float p0x = basex + dirx * (seek_len * s0) + bwx * (seek_len * s0 * s0);
            const float p0y = basey + diry * (seek_len * s0) + bwy * (seek_len * s0 * s0);
            const float p0z = basez + dirz * (seek_len * s0) + bwz * (seek_len * s0 * s0);
            const float p1x = basex + dirx * (seek_len * s1) + bwx * (seek_len * s1 * s1);
            const float p1y = basey + diry * (seek_len * s1) + bwy * (seek_len * s1 * s1);
            const float p1z = basez + dirz * (seek_len * s1) + bwz * (seek_len * s1 * s1);
            boss_draw_segment(tint, (p0x + p1x) * 0.5f, (p0y + p1y) * 0.5f,
                (p0z + p1z) * 0.5f, p1x - p0x, p1y - p0y, p1z - p0z,
                1.0f - BOSS_TENT_TAPER * (s0 + s1) * 0.5f);
        }
    }
}

void smoke_ext_boss_update(float dt) {
    if(dt <= 0.0f) return;
    bool seen[SMOKE_BOSS_MAX];
    memset(seen, 0, sizeof seen);
    const int count = smoke_ext_boss_count();
    if(count == 0) {
        memset(anims, 0, sizeof anims);
        return;
    }
    for(int k = 0; k < count; ++k) {
        const struct smoke_boss* ball = smoke_ext_boss_get(k);
        struct boss_anim* a = NULL;
        for(int s = 0; s < SMOKE_BOSS_MAX; ++s)
            if(anims[s].live && anims[s].id == ball->id) { a = &anims[s]; break; }
        if(!a) {
            for(int s = 0; s < SMOKE_BOSS_MAX; ++s)
                if(!anims[s].live) { a = &anims[s]; break; }
            if(!a) continue; /* more balls on the wire than shelf */
            memset(a, 0, sizeof *a);
            a->live = true;
            a->id = ball->id;
            boss_mat_identity(a->orient);
            /* The first word is the place: no easing into it. */
            boss_client(ball->x, ball->y, ball->z, &a->x, &a->y, &a->z);
        }
        seen[a - anims] = true;
        float tx, ty, tz;
        boss_client(ball->x, ball->y, ball->z, &tx, &ty, &tz);
        const float t = dt * BOSS_FOLLOW;
        const float ease = t < 1.0f ? t : 1.0f;
        a->x += (tx - a->x) * ease;
        a->y += (ty - a->y) * ease;
        a->z += (tz - a->z) * ease;
        a->age += dt;
        /* The spin turns the whole orientation about the heading's
           cross with up; on the client the up is y, so the axis is
           the heading's own (dz, 0, -dx). If the ball rolls the wrong
           way, this cross is the line to flip. */
        if(ball->omega > 0.001f) {
            const float dx = sinf(ball->yaw), dz = cosf(ball->yaw);
            float ax = dz, ay = 0.0f, az = -dx;
            const float alen = sqrtf(ax * ax + ay * ay + az * az);
            if(alen > 0.0001f) {
                ax /= alen;
                az /= alen;
                float spin[9];
                boss_mat_axis(spin, ax, ay, az, ball->omega * dt);
                boss_mat_mul(a->orient, spin, a->orient);
            }
        }
        /* The seekers swell in while the local player stands within
           the trigger range of the centre, and back out once they
           leave it, at the seekers' own pace. */
        {
            const struct Player* me = &players[local_player_id];
            const float ex = me->physics.eye.x - a->x;
            const float ey = me->physics.eye.y - a->y;
            const float ez = me->physics.eye.z - a->z;
            const bool near = me->connected && me->alive
                && ex * ex + ey * ey + ez * ez <= BOSS_SEEK_RANGE * BOSS_SEEK_RANGE;
            if(near)
                a->seek = fminf(a->seek + BOSS_SEEK_RATE * dt, 1.0f);
            else
                a->seek = fmaxf(a->seek - BOSS_SEEK_RATE * dt, 0.0f);
        }
        /* The hurt gush: the wire's hp fell between two moves, and
           the gush is sized by how much it fell. The first word a
           ball ever gets names the hp without a gush: no blood for
           merely arriving. */
        if(a->hp_known && ball->hp < a->hp_last) {
            int count2 = (int)((float)(a->hp_last - ball->hp) * BOSS_HURT_PER_HP);
            if(count2 < BOSS_HURT_MIN) count2 = BOSS_HURT_MIN;
            if(count2 > BOSS_HURT_MAX) count2 = BOSS_HURT_MAX;
            if(map_object_visible(a->x, a->y, a->z)) boss_blood_gush(a, count2);
        }
        a->hp_last = ball->hp;
        a->hp_known = true;
        /* The trail it leaves behind: while it rolls, blood pours out
           of the centre at the trail's own rate, carried so the pour
           never stutters; a ball at rest keeps no carry. */
        if(ball->omega > 0.05f && map_object_visible(a->x, a->y, a->z)) {
            a->blood_carry += BOSS_BLOOD_RATE * dt;
            while(a->blood_carry >= 1.0f) {
                a->blood_carry -= 1.0f;
                boss_blood_drop(a->x, a->y, a->z, 8.0f, 0.3f, 0.4f);
            }
        } else {
            a->blood_carry = 0.0f;
        }
    }
    /* What the wire stopped naming is gone. */
    for(int s = 0; s < SMOKE_BOSS_MAX; ++s)
        if(!seen[s] && anims[s].live) memset(&anims[s], 0, sizeof anims[s]);
}

/* The ball's own xray, the source's black silhouette: the pieces draw
   once more wherever the world stands between them and the eye. The
   depth's Greater test keeps only the fragments the terrain hides -
   the pass the source's renderer runs behind its boss - and the
   blend's zero pair paints each of them black whatever the piece's
   own colours are, the engine's own immediate words for the source's
   xrayColor (0, 0, 0). The state the pass borrows is saved and put
   back, the camera's own idiom. */
static int boss_xray_blend_was_on;
static int boss_xray_depth_func;
static unsigned char boss_xray_depth_write_was_on;
static int boss_xray_blend_src;
static int boss_xray_blend_dst;

static void boss_xray_begin(void) {
    boss_xray_blend_was_on = glIsEnabled(GL_BLEND);
    glGetIntegerv(GL_DEPTH_FUNC, &boss_xray_depth_func);
    glGetBooleanv(GL_DEPTH_WRITEMASK, &boss_xray_depth_write_was_on);
    glGetIntegerv(GL_BLEND_SRC, &boss_xray_blend_src);
    glGetIntegerv(GL_BLEND_DST, &boss_xray_blend_dst);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ZERO, GL_ZERO);
    glDepthFunc(GL_GREATER);
    glDepthMask(GL_FALSE);
}

static void boss_xray_end(void) {
    glDepthFunc((GLenum)boss_xray_depth_func);
    glDepthMask((GLboolean)boss_xray_depth_write_was_on);
    glBlendFunc((GLenum)boss_xray_blend_src, (GLenum)boss_xray_blend_dst);
    if(!boss_xray_blend_was_on)
        glDisable(GL_BLEND);
}

void smoke_ext_boss_render(void) {
    const int count = smoke_ext_boss_count();
    if(count < 1) return;
    boss_models_load();
    boss_tentacles_load();
    for(int k = 0; k < count; ++k) {
        const struct smoke_boss* ball = smoke_ext_boss_get(k);
        struct boss_anim* a = NULL;
        for(int s = 0; s < SMOKE_BOSS_MAX; ++s)
            if(anims[s].live && anims[s].id == ball->id) { a = &anims[s]; break; }
        if(!a) continue; /* update has not run since the wire spoke */
        if(!map_object_visible(a->x, a->y, a->z)) continue;
        /* The plain pass first, then the silhouette: the same seats
           and the same frames drawn again behind the world's own
           depth, the tentacles left to their own colours. */
        for(int pass = 0; pass < (settings.boss_xray ? 2 : 1); ++pass) {
            if(pass == 1)
                boss_xray_begin();
            for(int p = 0; p < ball->piece_count; ++p) {
                const struct smoke_boss_piece* piece = &ball->pieces[p];
                if(!piece->alive || piece->variant > 8 || piece->part > 5) continue;
                struct kv6_t* model = &boss_models[piece->variant][piece->part];
                if(model->voxel_count == 0) continue; /* the folder skips the part */
                /* The piece's bearing. The wire's frame is the client's
                   (x, -z, y), so the latitude's up is the client's y. */
                const float st = sinf(piece->theta), ct = cosf(piece->theta);
                const float cp = cosf(piece->phi), sp = sinf(piece->phi);
                const float bx = st * cp, by = sp, bz = ct * cp;
                float ox, oy, oz;
                boss_mat_vec(a->orient, bx, by, bz, &ox, &oy, &oz);
                const float olen = sqrtf(ox * ox + oy * oy + oz * oz);
                if(olen < 0.001f) continue; /* the roll stood it on a pole */
                ox /= olen;
                oy /= olen;
                oz /= olen;
                /* XRspades' embed: the torso rides shallow, the head mid,
                   the rest by the piece's own tilt around the ball. */
                const float depth = piece->orient * (1.0f / BOSS_TAU);
                const float embed = piece->part == 0 ? 0.05f + 0.30f * depth
                                 : piece->part == 1 ? 0.30f + 0.25f * depth
                                                    : 0.30f + 0.30f * depth;
                float sx, sy, sz;
                boss_mat_vec(a->orient, bx * BOSS_RADIUS * embed,
                             by * BOSS_RADIUS * embed, bz * BOSS_RADIUS * embed,
                             &sx, &sy, &sz);
                const float atx = a->x + sx;
                const float aty = a->y + sy - BOSS_SINK;
                const float atz = a->z + sz;
                /* The part stands out along its bearing and tilts by its
                   own angle about it; the recipe is the barrels' own. A
                   bearing the roll stood straight up asks pointAt for
                   trouble, which XRspades answers by turning the head
                   aside; that polish rides a later pass. */
                matrix_push(matrix_model);
                matrix_translate(matrix_model, atx, aty, atz);
                matrix_pointAt(matrix_model, ox, oy, oz);
                matrix_rotate(matrix_model, 90.0F, 0.0F, 1.0F, 0.0F);
                matrix_rotate(matrix_model, piece->orient * BOSS_RAD2DEG, 0.0F, 0.0F, 1.0F);
                kv6_calclight((int)atx, (int)aty, (int)atz);
                matrix_upload();
                kv6_render(model, 0);
                matrix_pop(matrix_model);
            }
            if(pass == 1)
                boss_xray_end();
        }
        boss_tentacles_render(ball, a);
    }
}
