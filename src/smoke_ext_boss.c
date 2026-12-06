/* The smoke extension's boss balls made flesh: sub 7's list drawn as
   tumbling masses of pieces cut from the TowerDefense player zombies.
   The bearings and the spin come from the wire; the centre eases onto
   the wire's word between the moves, and the roll accumulates. The
   tentacles, the blood and the death burst wait on their assets for a
   later pass, and the damage numbers ride one too. KyroSpades is
   GPL-3.0-or-later. See LICENSE. */

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "common.h"
#include "map.h"
#include "matrix.h"
#include "model.h"
#include "smoke_ext.h"

/* XRspades' own boss constants, kept at its defaults. */
static const float BOSS_TAU = 6.28318530718f;
static const float BOSS_RADIUS = 2.8f;   /* the ball's radius, in blocks */
static const float BOSS_FOLLOW = 12.0f; /* the centre's ease, per second */
static const float BOSS_SCALE = 0.1F;    /* the parts' kv6 scale */
static const float BOSS_SINK = 1.0f;    /* the ground's bite out of the ball */
static const float BOSS_RAD2DEG = 57.29578f;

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
    m[6] = t * ux * uz - s * uy;  m[7] = t * uy * uz + s * ux; m[8] = t * uz * uz + c;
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
   the wire's own id like the turret anims. */
struct boss_anim {
    bool live;
    uint8_t id;
    float x, y, z;   /* client blocks, the eased centre */
    float orient[9]; /* the roll, row-major */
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

void smoke_ext_boss_update(float dt) {
    if(dt <= 0.0f) return;
    bool seen[SMOKE_BOSS_MAX];
    memset(seen, 0, sizeof seen);
    const int count = smoke_ext_boss_count();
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
    }
    /* What the wire stopped naming is gone. */
    for(int s = 0; s < SMOKE_BOSS_MAX; ++s)
        if(!seen[s] && anims[s].live) memset(&anims[s], 0, sizeof anims[s]);
}

void smoke_ext_boss_render(void) {
    const int count = smoke_ext_boss_count();
    if(count < 1) return;
    boss_models_load();
    for(int k = 0; k < count; ++k) {
        const struct smoke_boss* ball = smoke_ext_boss_get(k);
        struct boss_anim* a = NULL;
        for(int s = 0; s < SMOKE_BOSS_MAX; ++s)
            if(anims[s].live && anims[s].id == ball->id) { a = &anims[s]; break; }
        if(!a) continue; /* update has not run since the wire spoke */
        if(!map_object_visible(a->x, a->y, a->z)) continue;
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
    }
}
