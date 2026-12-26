#ifndef SNOWSTORM_H
#define SNOWSTORM_H

/* Client-side snow storm weather: fast, wind-driven billboard snowflakes
   with slanted/horizontal trajectories and random gusty direction changes. */
void snowstorm_update(float dt);
void snowstorm_render(void);
void snowstorm_reset(void);
void snowstorm_deinit(void);

#endif
