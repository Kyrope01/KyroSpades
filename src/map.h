
/*
        Copyright (c) 2017-2020 ByteBit

        This file is part of KyroSpades.

        KyroSpades is free software: you can redistribute it and/or modify
        it under the terms of the GNU General Public License as published by
        the Free Software Foundation, either version 3 of the License, or
        (at your option) any later version.

        KyroSpades is distributed in the hope that it will be useful,
        but WITHOUT ANY WARRANTY; without even the implied warranty of
        MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
        GNU General Public License for more details.

        You should have received a copy of the GNU General Public License
        along with KyroSpades.  If not, see <http://www.gnu.org/licenses/>.
*/

#ifndef MAP_H
#define MAP_H

#include <stdint.h>

#include <libvxl.h>
#undef pos_key

extern int map_size_x;
extern int map_size_y;
extern int map_size_z;

extern float fog_color[4];
extern float sun_dir[3];

/* fog_color_render: effective render-time sky/fog color (local sunlight
   setting applied). Night sky level is already in
   fog_color itself, so it must not be multiplied in again. */
void fog_color_render(float out[3]);

struct Point {
        int x, y, z;
};

void map_init();
void map_stop_worker(void);
void map_deinit(void);
int map_object_visible(float x, float y, float z);
int map_damage(int x, int y, int z, int damage);
int map_damage_get(int x, int y, int z);
bool map_damage_action(int x, int y, int z);
void map_damaged_voxels_render();
void map_update_physics(int x, int y, int z);
float map_sunblock(int x, int y, int z);
/* Public probes synchronize with the falling-block worker. Bulk readers can
   hold one read lock and use the _nolock variants to avoid per-probe locking. */
bool map_isair(int x, int y, int z);
unsigned int map_get(int x, int y, int z);
void map_read_lock(void);
void map_read_unlock(void);
bool map_isair_nolock(int x, int y, int z);
unsigned int map_get_nolock(int x, int y, int z);
void map_set(int x, int y, int z, unsigned int color);
int map_cube_line(int x1, int y1, int z1, int x2, int y2, int z2, struct Point* cube_array);
int map_cube_line_full(int x1, int y1, int z1, int x2, int y2, int z2, struct Point* cube_array);
void map_vxl_setgeom(int x, int y, int z, unsigned int t, unsigned int* map);
void map_vxl_setcolor(int x, int y, int z, unsigned int t, unsigned int* map);
int map_dirt_color(int x, int y, int z);
int map_placedblock_color(int color);
bool map_vxl_load(void* v, size_t size);
bool map_load_aimtrainer(void);
/* Bumped every time the map itself is replaced. Code that keeps
   client-painted cells of its own can tell whether the world it painted
   them into is still the one on screen. */
unsigned map_generation(void);
void map_collapsing_render(void);
void map_collapsing_update(float dt);
int map_height_at(int x, int z);
bool map_save_file(const char* filename);
void map_copy_blocks(struct libvxl_chunk_copy* copy, size_t x, size_t y);
int map_total_blocks(void);
float map_sun_shadow(int x, int y, int z, int steps);

#endif
