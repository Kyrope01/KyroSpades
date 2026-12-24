/* Flashlight V1 lamp glare (aosprotocol extensions/flashlight.md). */
#ifndef FLASHLIGHT_GLARE_H
#define FLASHLIGHT_GLARE_H
#include <stdbool.h>

/* Capture the real scene matrices for projection before viewmodel/HUD work. */
void flashlight_glare_capture(void);
/* Draw the additive glare over the finished world frame. Call once per frame
   while the scene matrices still belong to the main camera. */
void flashlight_glare_render(float dt);
/* Clear fade state on connection/map changes. */
void flashlight_glare_reset(void);
#endif
