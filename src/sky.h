#ifndef SKY_H
#define SKY_H

#include <stdbool.h>

/* Draw with the current scene projection/view; false leaves the old sky intact. */
bool sky_render(void);
void sky_deinit(void);

/* Weather lightning: updates strikes, provides the light boost and draws a
   voxel-style 3D bolt from the cloud layer toward the terrain. */
void lightning_update(float dt);
float lightning_flash_intensity(void);
void lightning_render_3d(void);

#endif
