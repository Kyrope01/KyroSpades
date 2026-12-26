#ifndef MUZZLEFLASH_H
#define MUZZLEFLASH_H

#include "player.h"

struct kv6_t;

/* Draw the short-lived first-person/third-person muzzle flash for a player's
   currently held gun. `model` must be the exact gun model just rendered for
   that player (stock or store/skin variant) so the flash sits on its muzzle.
   Call while matrix_model still holds that model's transform. */
void muzzleflash_render(const struct Player* p, int id, const struct kv6_t* model);
/* Spawn a muzzle-flash-style explosion burst (fire, core, halo and smoke) at
   a world position. Rendered separately in the world pass. */
void muzzleflash_explosion(float x, float y, float z);
void muzzleflash_explosion_render(void);
void muzzleflash_deinit(void);

#endif
