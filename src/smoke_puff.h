/* The puffs a server's smoke is made of: soft, see-through sprites with a
 * motion of their own. They follow XRSpades' SmokeSpriteEntity number for
 * number, so one Smoke packet looks the same on both clients.
 * smoke_puff.c holds and moves them, smoke_puff_render.c draws them.
 * KyroSpades is GPL-3.0-or-later. See LICENSE.
 */
#ifndef SMOKE_PUFF_H
#define SMOKE_PUFF_H

#include <stdbool.h>

#define SMOKE_PUFF_MAX 4096

enum smoke_puff_look {
    SMOKE_PUFF_SOFT,  /* a dense, lumpy ball of smoke */
    SMOKE_PUFF_BURST, /* an explosion's cloud: thins quickly from the start */
    SMOKE_PUFF_DROP,  /* a hard little square that falls and bounces */
};

/* Client axes: y is up. Times in seconds, sizes in blocks. */
struct smoke_puff {
    float x, y, z;
    float vx, vy, vz;
    float damp;    /* what is left of the speed after one second */
    float gravity; /* share of the world's own */
    float radius, growth, growth_damp;
    float angle;
    float age, life, fade_in, fade_out;
    float red, green, blue, alpha; /* 0 to 1 */
    enum smoke_puff_look look;
};

void smoke_puff_add(const struct smoke_puff* p);
void smoke_puff_update(float dt);
void smoke_puff_clear(void);
int smoke_puff_count(void);
const struct smoke_puff* smoke_puff_get(int index);
/* How opaque it is at this age, its fades counted in. */
float smoke_puff_alpha(const struct smoke_puff* p);

/* Draws every puff, far ones first. After the opaque world, before the HUD. */
void smoke_puff_render(void);
/* The sound a smoke with the hiss flag makes, once. */
void smoke_puff_hiss(float x, float y, float z);
/* A blast's light and boom. */
void smoke_puff_blast_effects(float x, float y, float z);

#endif
