/* Smoke extension rendering: the parsed smokes and paths become
 * particles. Wire positions use the wire's own axes; the client's are
 * x, 64 - z, y (the wire's z-down frame maps to client y = 64 - z,
 * the top face of wire cell z). How often a smoke puffs, and how a
 * puff moves, grows and fades, is as XRSpades has it.
 */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "particle.h"
#include "smoke_ext.h"
#include "smoke_puff.h"

/* The hiss lasts about 9.8 s: started again a little early, the two overlap
   rather than cut. */
#define HISS_PERIOD 8.5F
/* A long smoke keeps a steady number of puffs: old ones go as new ones come. */
#define PUFF_LIFE_MAX 8.0F
#define PUFFS_A_STEP 64 /* after a long step, catch up only so far */

/* What keeps a smoke coming, by its slot. Another serial is another smoke. */
struct emitter {
    unsigned serial;
    float until_puff, until_hiss;
};
static struct emitter emitters[SMOKE_SLOTS];
static unsigned seen_generation, seen_map_generation;

/* The paths stand as marks, not a particle rain: each line is redrawn
   the moment any of the wire's state changes, and the knots slide
   along it besides, so the ways read as the wave, coming in. */
#define TRAIL_FLOW 1.0f /* lengths a second: a knot reaches its neighbour's place once a period */
#define TRAIL_CRUMB_MAX 1280 /* every way in holds at most this many knots: each is a particle */
static float trail_clock; /* this side's own clock: no packet and no server keeps the walk */
struct path_marks {
    bool live;
    int count;
    unsigned color;
    int x0, y0, z0, x1, y1, z1, xN, yN, zN;
    long sum;
};

static struct path_marks path_seen[SMOKE_MAX];

static void path_marks_read(const struct smoke_path* p, struct path_marks* s) {
    memset(s, 0, sizeof *s);
    if(!p || p->point_count <= 0)
        return;
    s->live = true;
    s->count = p->point_count;
    s->color = rgb(p->red, p->green, p->blue);
    const int last = p->point_count - 1;
    s->x0 = p->x[0]; s->y0 = p->y[0]; s->z0 = p->z[0];
    s->x1 = p->x[1 % p->point_count];
    s->y1 = p->y[1 % p->point_count];
    s->z1 = p->z[1 % p->point_count];
    s->xN = p->x[last]; s->yN = p->y[last]; s->zN = p->z[last];
    for(int j = 0; j < p->point_count; ++j)
        s->sum += (long)p->x[j] + p->y[j] + p->z[j];
}

static bool path_marks_differ(const struct path_marks* a, const struct path_marks* b) {
    return a->live != b->live || a->count != b->count || a->color != b->color ||
           a->x0 != b->x0 || a->y0 != b->y0 || a->z0 != b->z0 ||
           a->x1 != b->x1 || a->y1 != b->y1 || a->z1 != b->z1 ||
           a->xN != b->xN || a->yN != b->yN || a->zN != b->zN || a->sum != b->sum;
}

/* The knot stands on its face, not sunk in it: the cube's bottom
   rides the ground's top. */
static void path_knot(unsigned color, float x, float y, float z, float size) {
    particle_create_crumb(color, x, y + size * 0.5f, z, size);
}

/* One line of knots: the wire sends only the waypoints, so the way is
   walked at a 2-block spacing and a knot dropped along it, both ends
   anchored. The knots slide along the line by the clock's phase: each
   slides over exactly the gap it keeps, so when a period turns every
   knot steps to its neighbour's old place, the same line by another
   knot, a wrap the eye cannot catch. Each way's own breadth keeps
   crossing ways off each other's planes, XRSpades' own girth trick,
   and its own drum keeps two ways on one ground walking out of step. */
static void path_marks_draw(void) {
    particle_clear_crumbs();
    memset(path_seen, 0, sizeof path_seen);
    const float spacing = 2.0f;
    int budget = TRAIL_CRUMB_MAX;
    for(int i = 0; i < smoke_ext_path_count() && budget > 0; ++i) {
        const struct smoke_path* p = smoke_ext_path_get(i);
        if(!p || p->point_count <= 0)
            continue;
        path_marks_read(p, &path_seen[p->id]);
        const float girth = 1.0f + (((p->id * 7) % 13) - 6) * (1.0f / 60.0f);
        const float size = 0.4f * girth;
        const unsigned color = path_seen[p->id].color;
        if(p->point_count == 1) { /* a door with no road: its knot stands */
            path_knot(color, (float)p->x[0], 64.0f - (float)p->z[0],
                      (float)p->y[0], size);
            --budget;
            continue;
        }
        const float drum = 1.0f + 0.13f * sinf(2.399f * (float)p->id);
        const float slide = fmodf(trail_clock * TRAIL_FLOW * drum, 1.0f) * spacing;
        float cx = (float)p->x[0];
        float cy = 64.0f - (float)p->z[0];
        float cz = (float)p->y[0];
        const float x0 = cx, y0 = cy, z0 = cz;
        float fx = cx, fy = cy, fz = cz; /* the first knot drawn */
        float lx = cx, ly = cy, lz = cz; /* the last knot drawn */
        bool drew_any = false;
        float next_s = slide;
        if(slide <= 0.0f) { /* the period starts on the doorstep */
            path_knot(color, cx, cy, cz, size);
            drew_any = true;
            next_s = spacing;
            --budget;
        }
        float walked = 0.0f;
        for(int j = 1; j < p->point_count && budget > 0; ++j) {
            const float nx = (float)p->x[j];
            const float ny = 64.0f - (float)p->z[j];
            const float nz = (float)p->y[j];
            const float dx = nx - cx, dy = ny - cy, dz = nz - cz;
            const float len = sqrtf(dx * dx + dy * dy + dz * dz);
            while(next_s <= walked + len && len > 1.0e-6f && budget > 0) {
                const float t = (next_s - walked) / len;
                const float kx = cx + dx * t, ky = cy + dy * t, kz = cz + dz * t;
                path_knot(color, kx, ky, kz, size);
                if(!drew_any) {
                    fx = kx; fy = ky; fz = kz;
                }
                lx = kx; ly = ky; lz = kz;
                drew_any = true;
                next_s += spacing;
                --budget;
            }
            cx = nx; cy = ny; cz = nz;
            walked += len;
        }
        /* the door the way came in by: anchored once the first walking
           knot has left it, so the start does not wander with the walk */
        if(drew_any && budget > 0) {
            const float ex = x0 - fx, ey = y0 - fy, ez = z0 - fz;
            if(ex * ex + ey * ey + ez * ez > 0.25f) {
                path_knot(color, x0, y0, z0, size);
                --budget;
            }
        }
        /* the wave's own head: the far end stands marked however the
           stride fell, unless a knot already sits on it */
        if(drew_any && budget > 0) {
            const float ex = cx - lx, ey = cy - ly, ez = cz - lz;
            if(ex * ex + ey * ey + ez * ez > 0.25f) {
                path_knot(color, cx, cy, cz, size);
                --budget;
            }
        }
    }
}

static float random01(void) {
    return (float)rand() / (float)RAND_MAX;
}

static float clampf(float v, float low, float high) {
    return v < low ? low : v > high ? high : v;
}

static void random_direction(float d[3]) {
    const float turn = random01() * 6.2831853F, up = random01() * 2.0F - 1.0F;
    const float flat = sqrtf(1.0F - up * up);
    d[0] = cosf(turn) * flat;
    d[1] = up;
    d[2] = sinf(turn) * flat;
}

/* How much of a grenade's cloud (radius 5) a smoke is. */
static float smoke_scale(const struct smoke* s) {
    return clampf((float)(s->radius ? s->radius : 1) / 5.0F, 0.2F, 4.0F);
}

/* Seconds between one puff and the next. */
static float puff_interval(const struct smoke* s) {
    const float k = smoke_scale(s);
    switch(s->style) {
        case SMOKE_STYLE_COLUMN: return 0.07F / fmaxf(1.0F, k);
        case SMOKE_STYLE_GROUND: return 0.05F;
        case SMOKE_STYLE_SPRAY: return 0.03F;
        default: return fmaxf(0.01F, 0.025F / (k * k));
    }
}

/* One puff. The numbers are XRSpades' (Smoke.cpp), its z down turned to y up:
   one packet has to come out alike on both clients. */
static void puff(const struct smoke* s) {
    const float r = (float)(s->radius ? s->radius : 1), k = smoke_scale(s);
    struct smoke_puff p = {
        .x = s->x, .y = 64.0F - s->z, .z = s->y,
        .damp = 1.0F, .growth_damp = 1.0F,
        .red = (float)s->red / 255.0F, .green = (float)s->green / 255.0F,
        .blue = (float)s->blue / 255.0F, .alpha = (float)s->opacity / 255.0F,
        .look = SMOKE_PUFF_SOFT,
    };
    float off[3];
    random_direction(off);
    float spare = 0.5F;
    if(s->style == SMOKE_STYLE_SPRAY) {
        p.x += off[0] * 0.3F; p.y += off[1] * 0.3F; p.z += off[2] * 0.3F;
        p.vx = (random01() - 0.5F) * 3.0F;
        p.vz = (random01() - 0.5F) * 3.0F;
        p.vy = 2.5F + random01() * 3.5F;
        p.gravity = 1.0F;
        p.radius = 0.32F + random01() * 0.20F;
        p.life = 0.55F + random01() * 0.30F;
        p.fade_in = 0.02F;
        p.fade_out = p.life * 0.5F;
        p.look = SMOKE_PUFF_DROP;
        smoke_puff_add(&p);
        return;
    }
    off[1] = -fabsf(off[1]) * 0.4F;
    if(s->style == SMOKE_STYLE_COLUMN) {
        off[0] *= r * 0.15F;
        off[2] *= r * 0.15F;
        p.vx = (random01() - 0.5F) * 0.6F;
        p.vz = (random01() - 0.5F) * 0.6F;
        p.vy = 7.0F + random01() * 5.0F;
        p.radius = (0.9F + random01() * 0.5F) * fmaxf(0.6F, k);
        p.growth = 0.22F;
        p.damp = 0.9F;
    } else if(s->style == SMOKE_STYLE_GROUND) {
        off[0] *= r * 0.6F;
        off[2] *= r * 0.6F;
        off[1] = -0.36F - sqrtf(off[0] * off[0] + off[2] * off[2]) * 0.72F;
        p.vx = (random01() - 0.5F) * 0.15F;
        p.vz = (random01() - 0.5F) * 0.15F;
        p.vy = (random01() - 0.5F) * 0.06F + 0.035F;
        p.radius = (1.0F + random01() * 0.5F) * clampf(k, 0.6F, 1.5F);
        p.growth = 0.035F;
        p.damp = 0.992F;
        spare = 0.15F;
    } else {
        off[0] *= r;
        off[2] *= r;
        p.vx = (random01() - 0.5F) * 8.0F * k;
        p.vz = (random01() - 0.5F) * 8.0F * k;
        p.vy = 4.35F + random01() * 4.3F;
        p.radius = (3.2F + random01() * 1.5F) * clampf(k, 0.5F, 1.5F);
        p.growth = 0.8F;
        p.damp = 0.94F;
    }
    p.x += off[0]; p.y += off[1]; p.z += off[2];
    p.growth_damp = 0.3F;
    p.angle = random01() * 6.2831853F;
    p.life = clampf(s->seconds_left + s->fade_seconds, 0.5F, PUFF_LIFE_MAX) + random01() * spare;
    p.fade_in = 0.25F;
    p.fade_out = fminf(s->fade_seconds, p.life * 0.5F) + 0.01F;
    smoke_puff_add(&p);
}

/* A blast goes off at a stroke: its clouds, its light and its boom, and the
   dark smoke that climbs out of it. */
static void blast(const struct smoke* s) {
    const float x = s->x, y = 64.0F - s->z, z = s->y;
    for(int i = 0; i < 8; ++i) {
        float d[3];
        random_direction(d);
        smoke_puff_add(&(struct smoke_puff) {
            .x = x, .y = y, .z = z,
            .vx = d[0] * 1.5F, .vy = d[1] * 1.5F, .vz = d[2] * 1.5F, .damp = 1.0F,
            .radius = 1.8F + random01() * random01() * 0.9F, .growth = 4.5F, .growth_damp = 0.2F,
            .angle = random01() * 6.2831853F,
            .life = 0.78F, .fade_in = 0.10F, .fade_out = 0.66F,
            .red = 0.75F, .green = 0.75F, .blue = 0.75F, .alpha = 0.85F,
            .look = SMOKE_PUFF_BURST,
        });
    }
    for(int i = 0; i < 6; ++i) {
        float d[3];
        random_direction(d);
        smoke_puff_add(&(struct smoke_puff) {
            .x = x + d[0] * 0.4F, .y = y, .z = z + d[2] * 0.4F,
            .vy = 2.7F, .damp = 1.0F,
            .radius = 2.2F + random01() * 0.5F, .growth = 0.12F, .growth_damp = 1.0F,
            .angle = random01() * 6.2831853F,
            .life = 2.5F + random01() * 0.5F, .fade_in = 0.3F, .fade_out = 0.8F,
            .red = 0.18F, .green = 0.18F, .blue = 0.18F, .alpha = 0.95F,
            .look = SMOKE_PUFF_SOFT,
        });
    }
    smoke_puff_blast_effects(x, y, z);
}

static void smoke_emit(const struct smoke* s, float dt) {
    struct emitter* e = &emitters[s->slot];
    if(e->serial != s->serial) *e = (struct emitter) {.serial = s->serial}; /* its first puff is now */
    if(s->hiss) {
        e->until_hiss -= dt;
        if(e->until_hiss <= 0.0F) {
            e->until_hiss += HISS_PERIOD;
            smoke_puff_hiss(s->x, 64.0F - s->z, s->y);
        }
    }
    e->until_puff -= dt;
    for(int budget = PUFFS_A_STEP; e->until_puff <= 0.0F && budget > 0; --budget) {
        e->until_puff += puff_interval(s);
        puff(s);
    }
    if(e->until_puff < 0.0F) e->until_puff = 0.0F;
}

void smoke_ext_render(float dt) {
    if(seen_generation != smoke_ext_generation()) {
        seen_generation = smoke_ext_generation();
        memset(path_seen, 0, sizeof path_seen);
        trail_clock = 0.0f;
    }
    if(seen_map_generation != smoke_ext_map_generation()) {
        seen_map_generation = smoke_ext_map_generation();
        smoke_puff_clear();
    }
    smoke_puff_update(dt);

    /* Blasts first: one may last no longer than the step that ages it. */
    const int received = smoke_ext_count();
    for(int i = 0; i < received; ++i) {
        const struct smoke* s = smoke_ext_get(i);
        if(s && s->style == SMOKE_STYLE_BLAST && emitters[s->slot].serial != s->serial) {
            emitters[s->slot].serial = s->serial;
            blast(s);
        }
    }
    smoke_ext_update(dt);
    if(!smoke_ext_negotiated())
        return;

    const int active = smoke_ext_count();
    for(int i = 0; i < active; ++i) {
        const struct smoke* s = smoke_ext_get(i);
        if(s && s->style != SMOKE_STYLE_BLAST)
            smoke_emit(s, dt);
    }

    /* The paths: redrawn whole the moment the wire's state changes,
       and walked every step besides. The knots are cubes standing on
       their ground face, so a way reads the same from every side and
       stands as long as it stands. */
    struct path_marks now[SMOKE_MAX];
    memset(now, 0, sizeof now);
    for(int i = 0; i < smoke_ext_path_count(); ++i) {
        const struct smoke_path* p = smoke_ext_path_get(i);
        if(p && p->point_count > 0)
            path_marks_read(p, &now[p->id]);
    }
    bool changed = false, any_live = false;
    for(int id = 0; id < SMOKE_MAX; ++id) {
        if(path_marks_differ(&now[id], &path_seen[id]))
            changed = true;
        if(now[id].live)
            any_live = true;
    }
    if(any_live) {
        if(changed || TRAIL_FLOW > 0.0f)
            path_marks_draw();
        trail_clock += dt;
    } else if(changed) {
        path_marks_draw();
    }
}
