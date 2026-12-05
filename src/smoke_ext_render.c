/* Smoke extension rendering: the parsed smokes and paths become
 * particles. Wire positions use the wire's own axes; the client's are
 * x, 64 - z, y (the wire's z-down frame maps to client y = 64 - z,
 * the top face of wire cell z). The particle
 * tesselator carries no alpha, so a smoke's opacity is paid in
 * emission rate: a faint smoke emits fewer puffs.
 */

#include <string.h>

#include "common.h"
#include "particle.h"
#include "smoke_ext.h"

/* Whole puffs only: the accumulators keep the fraction between steps.
   A renegotiated connection starts them from zero, so no half puff
   walks in from the server before. */
static float smoke_accum[SMOKE_MAX];
static float path_accum[SMOKE_MAX];
static int path_cursor[SMOKE_MAX];
static unsigned seen_generation;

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
        memset(path_accum, 0, sizeof path_accum);
        memset(path_cursor, 0, sizeof path_cursor);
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

    for(int i = 0; i < smoke_ext_path_count(); ++i) {
        const struct smoke_path* p = smoke_ext_path_get(i);
        if(!p || p->point_count <= 0) continue;

        float rate = 4.0f + (float)p->point_count * 0.75f;
        if(rate > 48.0f) rate = 48.0f;
        path_accum[p->id] += rate * dt;
        int crumbs = (int)path_accum[p->id];
        if(crumbs <= 0) continue;
        if(crumbs > 48) crumbs = 48;
        path_accum[p->id] -= (float)crumbs;

        /* One crumb per point per visit, walking the line: the dots
           cover the whole way whatever its length. A crumb sits still
           on its point, 0.2 above the floor's surface, big enough to
           read as a knot from a stand. */
        for(int k = 0; k < crumbs; ++k) {
            int j = path_cursor[p->id] % p->point_count;
            path_cursor[p->id] = j + 1 == p->point_count ? 0 : j + 1;
            particle_create_crumb(rgb(p->red, p->green, p->blue),
                                  (float)p->x[j],
                                  64.0f - (float)p->z[j] + 0.2f,
                                  (float)p->y[j], 0.35f);
        }
    }
}
