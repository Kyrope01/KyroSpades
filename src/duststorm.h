#ifndef DUSTSTORM_H
#define DUSTSTORM_H

/* Client-side dust storm weather: wind-blown dust motes plus dynamic swirling
   dust devils spawning on nearby surfaces. Controlled by Settings -> Weather ->
   Dust storm and off by default. */
void duststorm_update(float dt);
void duststorm_render(void);
void duststorm_reset(void);
void duststorm_deinit(void);

#endif
