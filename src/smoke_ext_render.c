/* Smoke extension rendering: the parsed smokes and paths become
 * particles. Wire positions use the wire's own axes; the client's are
 * x, 64 - z, y (the wire's z-down frame maps to client y = 64 - z,
 * the top face of wire cell z). The particle
 * tesselator carries no alpha, so a smoke's opacity is paid in
 * emission rate: a faint smoke emits fewer puffs.
 */

#include <math.h>
#include <string.h>

#include "common.h"
#include "particle.h"
#include "smoke_ext.h"

/* Whole puffs only: the accumulators keep the fraction between steps.
   A renegotiated connection starts them from zero, so no half puff
   walks in from the server before. */
static float smoke_accum[SMOKE_MAX];
static unsigned seen_generation;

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

/* A smoke's fade tail: full rate until the fade starts, then linearly
   down to nothing. */
static float fade_weight(const struct smoke* s) {
    if(s->fade_seconds <= 0.0f || s->seconds_left >= s->fade_seconds)
        return 1.0f;
    if(s->seconds_left <= 0.0f)
        return 0.0f;
    return s->seconds_left / s->fade_seconds;
}

void smoke_ext_render(float dt) {
    smoke_ext_update(dt);

    if(seen_generation != smoke_ext_generation()) {
        seen_generation = smoke_ext_generation();
        memset(smoke_accum, 0, sizeof smoke_accum);
        memset(path_seen, 0, sizeof path_seen);
        trail_clock = 0.0f;
    }
    if(!smoke_ext_negotiated())
        return;

    for(int i = 0; i < smoke_ext_count(); ++i) {
        const struct smoke* s = smoke_ext_get(i);
        if(!s) break;

        float radius = (float)s->radius;
        if(radius < 0.5f) radius = 0.5f;
        if(s->style == SMOKE_STYLE_COLUMN) radius *= 0.6f;

        float rate = 4.0f + radius * 0.25f;
        if(rate > 16.0f) rate = 16.0f;
        rate *= fade_weight(s) * ((float)s->opacity / 255.0f);

        smoke_accum[s->id] += rate * dt;
        int puffs = (int)smoke_accum[s->id];
        if(puffs <= 0) continue;
        smoke_accum[s->id] -= (float)puffs;

        float cy = 64.0f - s->z; /* the wire's continuous z, client y = 64 - z */
        if(s->style == SMOKE_STYLE_GROUND)
            cy -= radius * 0.4f; /* hug the ground */
        particle_create_smoke(rgb(s->red, s->green, s->blue),
                              s->x, cy, s->y, radius, puffs);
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
