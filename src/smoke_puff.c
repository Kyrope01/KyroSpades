/* The puffs of a server's smoke: where they are and how they move.
 * KyroSpades is GPL-3.0-or-later. See LICENSE.
 */
#include <math.h>

#include "map.h"
#include "smoke_puff.h"

#define WORLD_GRAVITY 32.0F
#define BOUNCE_KEEPS 0.46F

static struct smoke_puff puffs[SMOKE_PUFF_MAX];
static int puff_count;

void smoke_puff_add(const struct smoke_puff* p) {
    if(!p || !(p->life > 0.0F)) return;
    if(puff_count < SMOKE_PUFF_MAX) {
        puffs[puff_count++] = *p;
        return;
    }
    /* Full: the one nearest its end makes room. */
    int oldest = 0;
    for(int i = 1; i < puff_count; ++i)
        if(puffs[i].life - puffs[i].age < puffs[oldest].life - puffs[oldest].age)
            oldest = i;
    puffs[oldest] = *p;
}

static bool solid(float x, float y, float z) {
    return !map_isair((int)floorf(x), (int)floorf(y), (int)floorf(z));
}

static void drop_bounce(struct smoke_puff* p, float from_x, float from_y, float from_z) {
    if(!solid(p->x, p->y, p->z)) return;
    if(!solid(p->x, from_y, p->z)) p->vy = -p->vy;
    else if(!solid(from_x, p->y, p->z)) p->vx = -p->vx;
    else p->vz = -p->vz;
    p->x = from_x; p->y = from_y; p->z = from_z;
    p->vx *= BOUNCE_KEEPS; p->vy *= BOUNCE_KEEPS; p->vz *= BOUNCE_KEEPS;
    p->radius *= 0.75F;
}

void smoke_puff_update(float dt) {
    if(!(dt > 0.0F)) return;
    int kept = 0;
    for(int i = 0; i < puff_count; ++i) {
        struct smoke_puff p = puffs[i];
        p.age += dt;
        if(p.age > p.life) continue;
        const float from_x = p.x, from_y = p.y, from_z = p.z;
        p.x += p.vx * dt; p.y += p.vy * dt; p.z += p.vz * dt;
        p.vy -= WORLD_GRAVITY * p.gravity * dt;
        if(p.look == SMOKE_PUFF_DROP) drop_bounce(&p, from_x, from_y, from_z);
        p.radius += p.growth * dt;
        if(p.damp != 1.0F) {
            const float left = powf(p.damp, dt);
            p.vx *= left; p.vy *= left; p.vz *= left;
        }
        if(p.growth_damp != 1.0F) p.growth *= powf(p.growth_damp, dt);
        puffs[kept++] = p;
    }
    puff_count = kept;
}

void smoke_puff_clear(void) { puff_count = 0; }
int smoke_puff_count(void) { return puff_count; }

const struct smoke_puff* smoke_puff_get(int index) {
    return index >= 0 && index < puff_count ? &puffs[index] : 0;
}

float smoke_puff_alpha(const struct smoke_puff* p) {
    float fade = 1.0F;
    if(p->age < p->fade_in) fade *= p->age / p->fade_in;
    if(p->age > p->life - p->fade_out) {
        const float out = (p->life - p->age) / p->fade_out;
        fade *= p->look == SMOKE_PUFF_BURST ? out * out : out;
    }
    if(!(fade > 0.0F)) return 0.0F;
    return p->alpha * (fade < 1.0F ? fade : 1.0F);
}
