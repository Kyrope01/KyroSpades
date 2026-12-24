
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

#include <stdlib.h>
#include <math.h>
#include <string.h>
#include <stdint.h>
#include <float.h>

#include "window.h"
#include "hashtable.h"
#include "sound.h"
#include "matrix.h"
#include "glx.h"
#include "chunk.h"
#include "common.h"
#include "map.h"
#include "camera.h"
#include "log.h"
#include "particle.h"
#include "minheap.h"
#include "tesselator.h"
#include "utils.h"
#include "config.h"
#include "daytime_weather.h"
#include "lighting.h"
#include "file.h"
#include "water.h"
#include "glowing_blocks.h"
#include "channel.h"
#include "entitysystem.h"

int map_size_x = 512;
int map_size_y = 64;
int map_size_z = 512;

static struct libvxl_map map;
static pthread_rwlock_t map_lock;
static int total_blocks_cache = -1;
/* Bumped whenever the map itself is replaced, so client-painted cells of
   their own can tell whether the world they painted into is still up. */
static unsigned map_generation_counter = 0;

float fog_color[4] = {0.5F, 0.9098F, 1.0F, 1.0F};
float sun_dir[3] = {-0.5F, 0.8F, -0.3F};

void fog_color_render(float out[3]) {
        /* The server's fog color is the daylight sky. Scale only its render
           value, not fog_color itself (used by the color picker and packets). */
        /* Sky brightness already lives in the stored fog colour. Multiplying
           by its derived daylight level here would darken dusk twice. */
        float scale = settings.sunlight_intensity * 0.01F
                      * daytime_weather_sunlight();
        out[0] = fog_color[0] * scale;
        out[1] = fog_color[1] * scale;
        out[2] = fog_color[2] * scale;
        if(settings.dust_storm) {
                /* The storm loads the air with sunlit sand: blend a warm dust
                   colour into the fog, breathing a little with the wind. */
                float pulse = 0.30F + 0.06F * sinf((float)window_time() * 0.23F
                        + camera_x * 0.015F + camera_z * 0.011F);
                out[0] += (0.78F * scale - out[0]) * pulse;
                out[1] += (0.64F * scale - out[1]) * pulse;
                out[2] += (0.45F * scale - out[2]) * pulse;
        }
}

struct damaged_voxel {
        int damage;
        float timer;
        float action_timer;
};

HashTable map_damaged_voxels;
struct tesselator map_damaged_tesselator;
/* Guards map_damaged_voxels: written by network/player threads, read and
   removed from by the render thread. */
static pthread_mutex_t map_damaged_lock = PTHREAD_MUTEX_INITIALIZER;

/* The overlay's own work list. The damaged cells are copied out under the
   damage lock and drawn outside it: the overlay probes the map (which takes
   the map's own lock) and builds its geometry, and neither belongs inside
   the damage table's critical section. Holding the damage lock across both
   nests two locks in a fixed order and keeps every other thread that wants
   to record a hit waiting for a whole frame's worth of geometry. */
struct damaged_voxel_entry {
        uint32_t pos;
        int damage;
        float timer;
        bool expired;
};

static struct damaged_voxel_entry* damaged_voxel_snapshot = NULL;
static size_t damaged_voxel_snapshot_n = 0;
static size_t damaged_voxel_snapshot_cap = 0;
/* Keyed by the cell's packed position, valued by the index into the
   snapshot above. Lets the removal pass find a cell's snapshot again
   without a linear scan. */
static HashTable damaged_voxel_snapshot_map;
static int damaged_voxel_snapshot_ready = 0;

int map_object_visible(float x, float y, float z) {
        return !(x <= 0.0F && z <= 0.0F);
}

int map_damage(int x, int y, int z, int damage) {
        pthread_mutex_lock(&map_damaged_lock);
        uint32_t key = pos_key(x, y, z);
        struct damaged_voxel* voxel = ht_lookup(&map_damaged_voxels, &key);
        int result;

        if(voxel) {
                voxel->damage = min(damage + voxel->damage, 100);
                voxel->timer = window_time();
                result = voxel->damage;
} else {
                ht_insert(&map_damaged_voxels, &key,
                          &(struct damaged_voxel) {
                                  .damage = damage,
                                  .timer = window_time(),
                                  .action_timer = -FLT_MAX,
                          });
                result = damage;
        }
        pthread_mutex_unlock(&map_damaged_lock);
        return result;
}

bool map_damage_action(int x, int y, int z) {
        pthread_mutex_lock(&map_damaged_lock);
        uint32_t key = pos_key(x, y, z);
        struct damaged_voxel* voxel = ht_lookup(&map_damaged_voxels, &key);
        bool result = false;

        if(voxel) {
                if(voxel->damage >= 100 && window_time() - voxel->action_timer > 5.0F) {
                        voxel->action_timer = window_time();
                        result = true;
                }
        }
        pthread_mutex_unlock(&map_damaged_lock);
        return result;
}

int map_damage_get(int x, int y, int z) {
        pthread_mutex_lock(&map_damaged_lock);
        uint32_t key = pos_key(x, y, z);
        struct damaged_voxel* voxel = ht_lookup(&map_damaged_voxels, &key);
        int result = voxel ? voxel->damage : 0;
        pthread_mutex_unlock(&map_damaged_lock);
        return result;
}

static int map_nearest_wrapped_coordinate(int coordinate, float view, int size) {
        if(size <= 0)
                return coordinate;
        return coordinate + (int)roundf((view - coordinate) / size) * size;
}

static unsigned int damaged_voxel_tint(int damage) {
        /* Damage above 67 sets bit 31. Shift unsigned data so darker tint
           stages stay well-defined instead of invoking signed-shift UB. */
        unsigned int alpha = (unsigned int)fminf(fmaxf(damage * 1.9125F, 0.0F), 255.0F);
        return alpha << 24;
}

/* One damaged cell, copied out of the table. */
static bool damaged_voxel_collect(void* key, void* value, void* user) {
        uint32_t pos = *(uint32_t*)key;
        const struct damaged_voxel* voxel = (struct damaged_voxel*)value;
        (void)user;

        if(damaged_voxel_snapshot_n == damaged_voxel_snapshot_cap) {
                const size_t cap = damaged_voxel_snapshot_cap
                                   ? damaged_voxel_snapshot_cap * 2 : 64;
                struct damaged_voxel_entry* grown =
                        realloc(damaged_voxel_snapshot, cap * sizeof(*grown));
                if(!grown)
                        return true; /* the cell is simply not drawn this frame */
                damaged_voxel_snapshot = grown;
                damaged_voxel_snapshot_cap = cap;
        }

        const size_t index = damaged_voxel_snapshot_n;
        damaged_voxel_snapshot[index].pos = pos;
        damaged_voxel_snapshot[index].damage = voxel->damage;
        damaged_voxel_snapshot[index].timer = voxel->timer;
        damaged_voxel_snapshot[index].expired = false;
        damaged_voxel_snapshot_n++;

        {
                uint32_t stored = (uint32_t)index;
                if(ht_insert(&damaged_voxel_snapshot_map, &pos, &stored)
                   != HT_INSERTED) {
                        /* the cell cannot be found again later, so it is
                           never removed by the pass below */
                        damaged_voxel_snapshot[index].expired = false;
                }
        }
        return true;
}

/* A cell leaves the table when its tint has faded or the block it marked
   is gone. The check that made that decision was made outside the lock,
   so the cell's own clock is read again here: a cell hit again since the
   snapshot keeps its fresh damage. */
static bool damaged_voxel_should_remove(void* key, void* value, void* user) {
        uint32_t pos = *(uint32_t*)key;
        const struct damaged_voxel* voxel = (struct damaged_voxel*)value;
        const HashTable* snapshot = (const HashTable*)user;
        uint32_t* index_ptr = (uint32_t*)ht_const_lookup(snapshot, &pos);
        if(!index_ptr)
                return false; /* a cell added since the snapshot: leave it be */
        const struct damaged_voxel_entry* entry = &damaged_voxel_snapshot[*index_ptr];
        if(!entry->expired)
                return false;
        if(voxel->timer != entry->timer)
                return false; /* hit again since the snapshot: the damage is fresh */
        return true;
}

void map_damaged_voxels_render() {
        matrix_identity(matrix_model);
        matrix_upload();
        /* The terrain and overlay can use different vertex shaders. Exact
           GL_EQUAL depth matching is therefore not invariant across drivers
           and made the dark damage tint flicker. Pull the coplanar overlay a
           tiny, deterministic amount toward the camera instead. */
        glEnable(GL_POLYGON_OFFSET_FILL);
        glPolygonOffset(-1.0F, -1.0F);
        glDepthFunc(GL_LEQUAL);
        glDepthMask(GL_FALSE);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

        tesselator_clear(&map_damaged_tesselator);

        /* the snapshot: taken under the damage lock, drawn outside it */
        pthread_mutex_lock(&map_damaged_lock);
        damaged_voxel_snapshot_n = 0;
        ht_clear(&damaged_voxel_snapshot_map);
        ht_iterate(&map_damaged_voxels, NULL, damaged_voxel_collect);
        pthread_mutex_unlock(&map_damaged_lock);

        const float now = window_time();
        for(size_t k = 0; k < damaged_voxel_snapshot_n; k++) {
                struct damaged_voxel_entry* entry = &damaged_voxel_snapshot[k];
                const int x = pos_keyx(entry->pos);
                const int y = pos_keyy(entry->pos);
                const int z = pos_keyz(entry->pos);

                /* Match chunk meshing: submerged blocks have no static terrain to tint,
                   but damage on a floor below a solid, dry water-level block remains. */
                if(now - entry->timer > 10.0F || map_isair(x, y, z)
                   || (water_surface_enabled() && (float)y < WATER_LEVEL
                       && map_isair(x, (int)WATER_LEVEL, z))) {
                        entry->expired = true;
                        continue;
                }

                /* Terrain chunks wrap around the map near its X/Z seams. Draw the
                   damage overlay on the same nearest copy, otherwise the tint vanishes
                   while the wrapped terrain remains visible. */
                const int draw_x = map_nearest_wrapped_coordinate(x, camera_x, map_size_x);
                const int draw_z = map_nearest_wrapped_coordinate(z, camera_z, map_size_z);

                tesselator_set_color(&map_damaged_tesselator,
                                     damaged_voxel_tint(entry->damage));

                tesselator_addi_cube_face(&map_damaged_tesselator, CUBE_FACE_Z_N, draw_x, y, draw_z);
                tesselator_addi_cube_face(&map_damaged_tesselator, CUBE_FACE_Z_P, draw_x, y, draw_z);
                tesselator_addi_cube_face(&map_damaged_tesselator, CUBE_FACE_X_N, draw_x, y, draw_z);
                tesselator_addi_cube_face(&map_damaged_tesselator, CUBE_FACE_X_P, draw_x, y, draw_z);
                tesselator_addi_cube_face(&map_damaged_tesselator, CUBE_FACE_Y_P, draw_x, y, draw_z);
                tesselator_addi_cube_face(&map_damaged_tesselator, CUBE_FACE_Y_N, draw_x, y, draw_z);
        }

        /* the cells that faded leave the table, under the lock again */
        pthread_mutex_lock(&map_damaged_lock);
        ht_iterate_remove(&map_damaged_voxels, &damaged_voxel_snapshot_map,
                          damaged_voxel_should_remove);
        pthread_mutex_unlock(&map_damaged_lock);

        tesselator_draw(&map_damaged_tesselator, 1);

        glDisable(GL_BLEND);
        glDepthMask(GL_TRUE);
        glPolygonOffset(0.0F, 0.0F);
        glDisable(GL_POLYGON_OFFSET_FILL);
}

struct map_work_packet {
        int x, y, z;
};

/* The collapse requests the world hands the worker are bounded. A wide
   demolition would otherwise hand the worker the same handful of cells
   over and over - every block that falls asks for all six of its
   neighbours - and each of those asks is a fresh flood fill of the whole
   structure. The pending set remembers which cells are already waiting,
   so the same flood fill is never asked for twice, and its size caps how
   much work a single demolition may pile up. */
#define MAP_COLLAPSE_PENDING_MAX 512

static pthread_mutex_t map_work_pending_lock = PTHREAD_MUTEX_INITIALIZER;
static HashTable map_work_pending;
static int map_work_pending_ready = 0;

struct channel map_work_queue;
struct channel map_result_queue;
static pthread_t map_worker;
static int map_worker_started = 0;

struct map_collapsing {
        HashTable voxels;
        struct Velocity v;
        struct Position p;
        struct Position p2;
        struct Orientation o;
        int voxel_count;
        int rotation, has_displaylist;
        struct glx_displaylist displaylist;
        struct tesselator mesh_geometry;
};

struct entity_system map_collapsing_structures;

static bool falling_blocks_meshing(void* key, void* value, void* user) {
        uint32_t pos = *(uint32_t*)key;
        uint32_t color = *(uint32_t*)value;
        struct map_collapsing* collapsing = ((struct map_collapsing**)user)[0];
        struct tesselator* tess = ((struct tesselator**)user)[1];

        int x2 = pos_keyx(pos);
        int y2 = pos_keyy(pos);
        int z2 = pos_keyz(pos);

        float x = x2 - collapsing->p2.x;
        float y = y2 - collapsing->p2.y;
        float z = z2 - collapsing->p2.z;

        if(!ht_contains(&collapsing->voxels, (uint32_t[]) {pos_key(x2, y2 - 1, z2)})) {
                tesselator_set_color(tess, rgba(red(color) * 0.5F, green(color) * 0.5F, blue(color) * 0.5F, 0xCC));
                tesselator_addf_cube_face(tess, CUBE_FACE_Y_N, x, y, z, 1.0F);
        }

        if(!ht_contains(&collapsing->voxels, (uint32_t[]) {pos_key(x2, y2 + 1, z2)})) {
                tesselator_set_color(tess, rgba(red(color), green(color), blue(color), 0xCC));
                tesselator_addf_cube_face(tess, CUBE_FACE_Y_P, x, y, z, 1.0F);
        }

        if(!ht_contains(&collapsing->voxels, (uint32_t[]) {pos_key(x2, y2, z2 - 1)})) {
                tesselator_set_color(tess, rgba(red(color) * 0.7F, green(color) * 0.7F, blue(color) * 0.7F, 0xCC));
                tesselator_addf_cube_face(tess, CUBE_FACE_Z_N, x, y, z, 1.0F);
        }

        if(!ht_contains(&collapsing->voxels, (uint32_t[]) {pos_key(x2, y2, z2 + 1)})) {
                tesselator_set_color(tess, rgba(red(color) * 0.6F, green(color) * 0.6F, blue(color) * 0.6F, 0xCC));
                tesselator_addf_cube_face(tess, CUBE_FACE_Z_P, x, y, z, 1.0F);
        }

        if(!ht_contains(&collapsing->voxels, (uint32_t[]) {pos_key(x2 - 1, y2, z2)})) {
                tesselator_set_color(tess, rgba(red(color) * 0.9F, green(color) * 0.9F, blue(color) * 0.9F, 0xCC));
                tesselator_addf_cube_face(tess, CUBE_FACE_X_N, x, y, z, 1.0F);
        }

        if(!ht_contains(&collapsing->voxels, (uint32_t[]) {pos_key(x2 + 1, y2, z2)})) {
                tesselator_set_color(tess, rgba(red(color) * 0.8F, green(color) * 0.8F, blue(color) * 0.8F, 0xCC));
                tesselator_addf_cube_face(tess, CUBE_FACE_X_P, x, y, z, 1.0F);
        }

        return true;
}

static bool falling_blocks_pivot(void* key, void* value, void* user) {
        float* pivot = (float*)user;
        uint32_t pos = *(uint32_t*)key;

        map_set(pos_keyx(pos), pos_keyy(pos), pos_keyz(pos), 0xFFFFFFFF);
        pivot[0] += pos_keyx(pos);
        pivot[1] += pos_keyy(pos);
        pivot[2] += pos_keyz(pos);

        return true;
}

static const int DIRECTION_MASK[][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};

/* Locked probes for the falling-blocks worker thread: its collapse flood
   fill runs concurrently with the main thread's map_set, so it must still
   serialize against writers (the main thread's own probes deliberately
   don't — see map_isair below). */
static bool map_isair_locked(int x, int y, int z) {
        pthread_rwlock_rdlock(&map_lock);
        bool result = map_isair_nolock(x, y, z);
        pthread_rwlock_unlock(&map_lock);
        return result;
}

static unsigned int map_get_locked(int x, int y, int z) {
        pthread_rwlock_rdlock(&map_lock);
        unsigned int result = map_get_nolock(x, y, z);
        pthread_rwlock_unlock(&map_lock);
        return result;
}

static bool map_update_physics_sub(struct map_collapsing* collapsing, int x, int y, int z) {
        if(y <= 1)
                return false;

        /* Hold a single read lock for the entire flood fill instead of
           acquiring/releasing per-neighbor (6N lock ops for N blocks). */
        map_read_lock();

        if(map_isair_nolock(x, y, z)) {
                map_read_unlock();
                return false;
        }

        struct minheap openlist;
        minheap_create(&openlist);

        HashTable closedlist;
        ht_setup(&closedlist, sizeof(uint32_t), sizeof(uint32_t), 256);
        closedlist.compare = int_cmp;
        closedlist.hash = int_hash;

        struct minheap_block start = (struct minheap_block) {
                .pos = pos_key(x, y, z),
        };

        uint32_t start_color = map_get_nolock(x, y, z);

        minheap_put(&openlist, &start);
        ht_insert(&closedlist, &start.pos, &start_color);

        bool result = false;
        while(!minheap_isempty(&openlist)) { // find all connected blocks
                struct minheap_block current = minheap_extract(&openlist);

                if(pos_keyy(current.pos) <= 1) { // stop at indestructible ground layer
                        minheap_destroy(&openlist);
                        ht_destroy(&closedlist);
                        map_read_unlock();
                        return false;
                }

                for(size_t k = 0; k < sizeof(DIRECTION_MASK) / sizeof(*DIRECTION_MASK); k++) {
                        int dir_block[3] = {
                                pos_keyx(current.pos) + DIRECTION_MASK[k][0],
                                pos_keyy(current.pos) + DIRECTION_MASK[k][1],
                                pos_keyz(current.pos) + DIRECTION_MASK[k][2],
                        };

                        struct minheap_block block = (struct minheap_block) {
                                .pos = pos_key(dir_block[0], dir_block[1], dir_block[2]),
                        };

                        if(dir_block[0] >= 0 && dir_block[1] >= 0 && dir_block[2] >= 0 && dir_block[0] < map_size_x
                           && dir_block[1] < map_size_y && dir_block[2] < map_size_z && !ht_contains(&closedlist, &block.pos)
                           && !map_isair_nolock(dir_block[0], dir_block[1], dir_block[2])) {
                                minheap_put(&openlist, &block);
                                uint32_t color = map_get_nolock(dir_block[0], dir_block[1], dir_block[2]);
                                ht_insert(&closedlist, &block.pos, &color);
                        }
                }
        }
        result = true;

        minheap_destroy(&openlist);

        /* The flood fill is done. Release the read lock BEFORE the pivot pass:
           falling_blocks_pivot() calls map_set(), which needs the write lock.
           A thread cannot upgrade its own read lock to a write lock, so doing
           this while still holding it deadlocks the collapse worker; the main
           thread then blocks forever on its next map_set() and the game
           freezes. Mesh generation only reads the local closedlist, so it is
           outside the lock too. */
        map_read_unlock();

        float pivot[3] = {0, 0, 0};
        ht_iterate(&closedlist, pivot, falling_blocks_pivot);

        for(size_t k = 0; k < 3; k++)
                pivot[k] = (pivot[k] / (float)closedlist.size) + 0.5F;

        collapsing->voxels = closedlist;
        collapsing->v = (struct Velocity) {0, 0, 0};
        collapsing->o = (struct Orientation) {0, 0, 0};
        collapsing->p = (struct Position) {pivot[0], pivot[1], pivot[2]};
        collapsing->p2 = collapsing->p;
        collapsing->rotation = rand() & 3;
        collapsing->voxel_count = closedlist.size;
        collapsing->has_displaylist = 0;

        tesselator_create(&collapsing->mesh_geometry, VERTEX_FLOAT, 0, 0);
        ht_iterate(&collapsing->voxels, (void*[]) {collapsing, &collapsing->mesh_geometry}, falling_blocks_meshing);

        return result;
}

/*int map_collapsing_cmp(const void* a, const void* b) {
        struct map_collapsing* A = (struct map_collapsing*)a;
        struct map_collapsing* B = (struct map_collapsing*)b;
        if(A->used && !B->used)
                return -1;
        if(!A->used && B->used)
                return 1;
        return distance3D(B->p.x, B->p.y, B->p.z, camera_x, camera_y, camera_z)
                - distance3D(A->p.x, A->p.y, A->p.z, camera_x, camera_y, camera_z);
}*/

static bool falling_blocks_render(void* obj, void* user) {
        struct map_collapsing* collapsing = (struct map_collapsing*)obj;

        matrix_identity(matrix_model);
        matrix_translate(matrix_model, collapsing->p.x, collapsing->p.y, collapsing->p.z);
        matrix_rotate(matrix_model, collapsing->o.x, 1.0F, 0.0F, 0.0F);
        matrix_rotate(matrix_model, collapsing->o.y, 0.0F, 1.0F, 0.0F);
        matrix_upload();

        if(!collapsing->has_displaylist) {
                collapsing->has_displaylist = 1;
                glx_displaylist_create(&collapsing->displaylist, true, false);
                tesselator_glx(&collapsing->mesh_geometry, &collapsing->displaylist);
                tesselator_free(&collapsing->mesh_geometry);
        }

        glColorMask(0, 0, 0, 0);
        glx_displaylist_draw(&collapsing->displaylist, GLX_DISPLAYLIST_ENHANCED);
        glColorMask(1, 1, 1, 1);
        glx_displaylist_draw(&collapsing->displaylist, GLX_DISPLAYLIST_ENHANCED);

        return false;
}

void map_collapsing_render() {
        // qsort(map_collapsing_structures, 32, sizeof(struct map_collapsing), map_collapsing_cmp);

        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

        matrix_push(matrix_model);
        entitysys_iterate(&map_collapsing_structures, NULL, falling_blocks_render);
        matrix_pop(matrix_model);

        glDisable(GL_BLEND);
}

static bool falling_blocks_collision(void* key, void* value, void* user) {
        uint32_t pos = *(uint32_t*)key;
        struct map_collapsing* collapsing = ((struct map_collapsing**)user)[0];
        void** u = (void**)user;
        float dt = *(float*)u[1];

        vec4 v = {pos_keyx(pos) + collapsing->v.x * dt * 32.0F - collapsing->p2.x + 0.5F,
                          pos_keyy(pos) + collapsing->v.y * dt * 32.0F - collapsing->p2.y + 0.5F,
                          pos_keyz(pos) + collapsing->v.z * dt * 32.0F - collapsing->p2.z + 0.5F, 1.0F};

        matrix_vector(matrix_model, v);

        return map_isair(v[0], v[1], v[2]);
}

static bool falling_blocks_particles(void* key, void* value, void* user) {
        uint32_t pos = *(uint32_t*)key;
        uint32_t color = *(uint32_t*)value;
        struct map_collapsing* collapsing = (struct map_collapsing*)user;

        vec4 v = {pos_keyx(pos) - collapsing->p2.x + 0.5F, pos_keyy(pos) - collapsing->p2.y + 0.5F,
                          pos_keyz(pos) - collapsing->p2.z + 0.5F, 1.0F};
        matrix_vector(matrix_model, v);
        particle_create_block(color, v[0], v[1], v[2], 2.5F, 1.0F, 2, 0.25F, 0.4F);

        return true;
}

static bool falling_blocks_update(void* obj, void* user) {
        struct map_collapsing* collapsing = (struct map_collapsing*)obj;
        float dt = *(float*)user;

        collapsing->v.y -= dt;

        matrix_push(matrix_model);
        matrix_identity(matrix_model);
        matrix_translate(matrix_model, collapsing->p.x, collapsing->p.y, collapsing->p.z);
        matrix_rotate(matrix_model, collapsing->o.x, 1.0F, 0.0F, 0.0F);
        matrix_rotate(matrix_model, collapsing->o.y, 0.0F, 1.0F, 0.0F);

        bool collision = ht_iterate(&collapsing->voxels, (void*[]) {collapsing, &dt}, falling_blocks_collision);

        if(!collision) {
                collapsing->p.x += collapsing->v.x * dt * 32.0F;
                collapsing->p.y += collapsing->v.y * dt * 32.0F;
                collapsing->p.z += collapsing->v.z * dt * 32.0F;
        } else {
                collapsing->v.x *= 0.85F;
                collapsing->v.y *= -0.85F;
                collapsing->v.z *= 0.85F;
                collapsing->rotation++;
                collapsing->rotation &= 3;
                sound_create(SOUND_WORLD, &sound_bounce, collapsing->p.x, collapsing->p.y, collapsing->p.z);

                if(absf(collapsing->v.y) < 0.1F) {
                        ht_iterate(&collapsing->voxels, collapsing, falling_blocks_particles);
                        ht_destroy(&collapsing->voxels);

                        if(collapsing->has_displaylist) {
                                glx_displaylist_destroy(&collapsing->displaylist);
                        } else {
                                tesselator_free(&collapsing->mesh_geometry);
                        }

                        matrix_pop(matrix_model);
                        return true;
                }
        }

        matrix_pop(matrix_model);

        collapsing->o.x += ((collapsing->rotation & 1) ? 1.0F : -1.0F) * dt * 75.0F;
        collapsing->o.y += ((collapsing->rotation & 2) ? 1.0F : -1.0F) * dt * 75.0F;

        return false;
}

void map_collapsing_update(float dt) {
        size_t drain = channel_size(&map_result_queue);

        for(size_t k = 0; k < drain; k++) {
                struct map_collapsing res;
                channel_await(&map_result_queue, &res);

                sound_create(SOUND_WORLD, &sound_debris, res.p.x, res.p.y, res.p.z);

                entitysys_add(&map_collapsing_structures, &res);
        }

        entitysys_iterate(&map_collapsing_structures, &dt, falling_blocks_update);
}

/* Ask the worker to look at a cell. The cell is remembered until the
   worker has finished with it, so the same flood fill is never asked for
   twice, and the pile of waiting cells is capped: a demolition may not
   hand the worker an unbounded amount of work. */
static void map_collapse_request(int x, int y, int z) {
        uint32_t key = pos_key(x, y, z);
        bool accepted = false;

        pthread_mutex_lock(&map_work_pending_lock);
        if(map_work_pending_ready && map_work_pending.size < MAP_COLLAPSE_PENDING_MAX
           && !ht_contains(&map_work_pending, &key)) {
                uint32_t stored = key;
                if(ht_insert(&map_work_pending, &key, &stored) == HT_INSERTED)
                        accepted = true;
        }
        pthread_mutex_unlock(&map_work_pending_lock);

        if(!accepted)
                return;
        channel_put(&map_work_queue, &(struct map_work_packet) {.x = x, .y = y, .z = z});
}

/* The worker is done with a cell: it may be asked about again. */
static void map_collapse_done(int x, int y, int z) {
        uint32_t key = pos_key(x, y, z);
        pthread_mutex_lock(&map_work_pending_lock);
        if(map_work_pending_ready)
                ht_erase(&map_work_pending, &key);
        pthread_mutex_unlock(&map_work_pending_lock);
}

void map_update_physics(int x, int y, int z) {
        if(!map_worker_started) return;
        if(x + 1 < map_size_x && !map_isair(x + 1, y, z))
                map_collapse_request(x + 1, y, z);
        if(x >= 1 && !map_isair(x - 1, y, z))
                map_collapse_request(x - 1, y, z);
        if(z + 1 < map_size_z && !map_isair(x, y, z + 1))
                map_collapse_request(x, y, z + 1);
        if(z >= 1 && !map_isair(x, y, z - 1))
                map_collapse_request(x, y, z - 1);
        if(y >= 3 && !map_isair(x, y - 1, z)) // don't check ground layers
                map_collapse_request(x, y - 1, z);
        if(y + 1 < map_size_y && !map_isair(x, y + 1, z))
                map_collapse_request(x, y + 1, z);
}

// see this for details: https://github.com/infogulch/pyspades/blob/protocol075/pyspades/vxl_c.cpp#L380
float map_sunblock(int x, int y, int z) {
        int dec = 18;
        int i = 127;

        while(dec && y + 1 < map_size_y) {
                if(!map_isair(x, ++y, --z))
                        i -= dec;
                dec -= 2;
        }
        return (float)i / 127.0F;
}

void* falling_blocks_worker(void* user) {
        while(1) {
                struct map_work_packet work;
                channel_await(&map_work_queue, &work);
                if(work.x < 0) break; /* Shutdown sentinel, after any in-flight work. */

                struct map_collapsing collapsing;
                if(map_update_physics_sub(&collapsing, work.x, work.y, work.z))
                        channel_put(&map_result_queue, &collapsing);
                map_collapse_done(work.x, work.y, work.z);
        }

        return NULL;
}

void map_init() {
        glowing_blocks_clear();
        if(!libvxl_create(&map, 512, 512, 64, NULL, 0)) {
                log_fatal("Could not allocate initial map");
                exit(1);
        }
        tesselator_create(&map_damaged_tesselator, VERTEX_INT, 0, 0);
        pthread_rwlock_init(&map_lock, NULL);

        ht_setup(&map_damaged_voxels, sizeof(uint32_t), sizeof(struct damaged_voxel), 16);
        map_damaged_voxels.compare = int_cmp;
        map_damaged_voxels.hash = int_hash;

        if(ht_setup(&damaged_voxel_snapshot_map, sizeof(uint32_t), sizeof(uint32_t), 16)
           == HT_SUCCESS) {
                damaged_voxel_snapshot_map.compare = int_cmp;
                damaged_voxel_snapshot_map.hash = int_hash;
                damaged_voxel_snapshot_ready = 1;
        }

        if(ht_setup(&map_work_pending, sizeof(uint32_t), sizeof(uint32_t), 64)
           == HT_SUCCESS) {
                map_work_pending.compare = int_cmp;
                map_work_pending.hash = int_hash;
                map_work_pending_ready = 1;
        }

        entitysys_create(&map_collapsing_structures, sizeof(struct map_collapsing), 32);

        if(!channel_create(&map_work_queue, sizeof(struct map_work_packet), 16)
           || !channel_create(&map_result_queue, sizeof(struct map_collapsing), 16)) {
                log_fatal("Could not allocate map-collapse queues");
                exit(1);
        }

        map_worker_started = pthread_create(&map_worker, NULL, falling_blocks_worker, NULL) == 0;
        if(!map_worker_started) log_warn("Could not start map-collapse worker");
}

static void map_collapsing_release(struct map_collapsing* c) {
        ht_destroy(&c->voxels);
        if(c->has_displaylist)
                glx_displaylist_destroy(&c->displaylist);
        else
                tesselator_free(&c->mesh_geometry);
}

void map_stop_worker(void) {
        if(map_worker_started) {
                channel_clear(&map_work_queue);
                struct map_work_packet stop = {.x = -1};
                channel_put(&map_work_queue, &stop);
                pthread_join(map_worker, NULL);
                map_worker_started = 0;
        }
        /* the cells that were waiting leave with the worker */
        pthread_mutex_lock(&map_work_pending_lock);
        if(map_work_pending_ready) {
                ht_clear(&map_work_pending);
        }
        pthread_mutex_unlock(&map_work_pending_lock);
}

void map_deinit(void) {
        map_stop_worker();
        while(channel_size(&map_result_queue)) {
                struct map_collapsing result;
                channel_await(&map_result_queue, &result);
                map_collapsing_release(&result);
        }
        for(size_t k = 0; k < map_collapsing_structures.count; k++)
                map_collapsing_release((struct map_collapsing*)map_collapsing_structures.buffer + k);
        entitysys_destroy(&map_collapsing_structures);
        channel_destroy(&map_work_queue);
        channel_destroy(&map_result_queue);
        tesselator_free(&map_damaged_tesselator);
        ht_destroy(&map_damaged_voxels);
        if(damaged_voxel_snapshot_ready) {
                ht_destroy(&damaged_voxel_snapshot_map);
                damaged_voxel_snapshot_ready = 0;
        }
        free(damaged_voxel_snapshot);
        damaged_voxel_snapshot = NULL;
        damaged_voxel_snapshot_n = 0;
        damaged_voxel_snapshot_cap = 0;
        if(map_work_pending_ready) {
                ht_destroy(&map_work_pending);
                map_work_pending_ready = 0;
        }
        pthread_rwlock_wrlock(&map_lock);
        libvxl_free(&map);
        pthread_rwlock_unlock(&map_lock);
        pthread_rwlock_destroy(&map_lock);
}

int map_height_at(int x, int z) {
        uint32_t result[2];
        pthread_rwlock_rdlock(&map_lock);
        bool found = libvxl_map_gettop(&map, x, z, result);
        pthread_rwlock_unlock(&map_lock);
        if(!found)
                return map_size_y - 1; /* Empty column: ground-height fallback. */
        return map_size_y - 1 - (int)result[1];
}

/* The collapse worker can mutate/reallocate libvxl's chunk arrays while the
   main thread reads. A stale-read argument is insufficient for these data
   structures; synchronize readers with that writer. Bulk readers use the
   _nolock variants while already holding one read lock. */
bool map_isair(int x, int y, int z) {
        return map_isair_locked(x, y, z);
}

unsigned int map_get(int x, int y, int z) {
        return map_get_locked(x, y, z);
}

void map_read_lock(void) {
        pthread_rwlock_rdlock(&map_lock);
}

void map_read_unlock(void) {
        pthread_rwlock_unlock(&map_lock);
}

bool map_isair_nolock(int x, int y, int z) {
        return !libvxl_map_issolid(&map, x, z, map_size_y - 1 - y);
}

unsigned int map_get_nolock(int x, int y, int z) {
        return rgb2bgr(libvxl_map_get(&map, x, z, map_size_y - 1 - y));
}

static void map_queue_block_updates(int x, int y, int z) {
        int update_x[2] = {x, x};
        int update_z[2] = {z, z};
        int update_x_count = 1;
        int update_z_count = 1;
        int x_off = x % CHUNK_SIZE;
        int z_off = z % CHUNK_SIZE;

        /* A block on a chunk edge contributes faces to the neighboring chunk.
           Wrap these coordinates at the map seam as terrain rendering does. */
        if(x_off == 0)
                update_x[update_x_count++] = x > 0 ? x - 1 : map_size_x - 1;
        else if(x_off == CHUNK_SIZE - 1)
                update_x[update_x_count++] = x + 1 < map_size_x ? x + 1 : 0;
        if(z_off == 0)
                update_z[update_z_count++] = z > 0 ? z - 1 : map_size_z - 1;
        else if(z_off == CHUNK_SIZE - 1)
                update_z[update_z_count++] = z + 1 < map_size_z ? z + 1 : 0;

        for(int xi = 0; xi < update_x_count; xi++) {
                for(int zi = 0; zi < update_z_count; zi++) {
                        /* Cardinal neighbors always need their shared face
                           rebuilt. AO also samples the diagonal chunk at a
                           corner, including corners that wrap across the map. */
                        if(xi == 0 || zi == 0 || settings.ambient_occlusion)
                                chunk_block_update(update_x[xi], y, update_z[zi]);
                }
        }
}

void map_set(int x, int y, int z, unsigned int color) {
        if(x < 0 || y < 0 || z < 0 || x >= map_size_x || y >= map_size_y || z >= map_size_z)
                return;

        pthread_rwlock_wrlock(&map_lock);
        total_blocks_cache = -1;

        if(color == 0xFFFFFFFF) {
                libvxl_map_setair(&map, x, z, map_size_y - 1 - y);
        } else {
                libvxl_map_set(&map, x, z, map_size_y - 1 - y, rgb2bgr(color));
        }

        pthread_rwlock_unlock(&map_lock);

        map_queue_block_updates(x, y, z);
        water_map_changed();
        glowing_blocks_map_changed(x, y, z, color);
}

// Copyright (c) Mathias Kaerlev 2011-2012 (but might be original code by Ben himself)
static int map_cube_line_capped(int x1, int y1, int z1, int x2, int y2, int z2,
                                struct Point* cube_array, int capacity) {
        struct Point c, d;
        long ixi, iyi, izi, dx, dy, dz, dxi, dyi, dzi;
        int count = 0;

        // Note: positions MUST be rounded towards -inf
        c.x = x1;
        c.y = y1;
        c.z = z1;

        d.x = x2 - x1;
        d.y = y2 - y1;
        d.z = z2 - z1;

        if(d.x < 0)
                ixi = -1;
        else
                ixi = 1;
        if(d.y < 0)
                iyi = -1;
        else
                iyi = 1;
        if(d.z < 0)
                izi = -1;
        else
                izi = 1;

        if((abs(d.x) >= abs(d.y)) && (abs(d.x) >= abs(d.z))) {
                dxi = 1024;
                dx = 512;
                dyi = (long)(!d.y ? 0x3fffffff / 512 : abs(d.x * 1024 / d.y));
                dy = dyi / 2;
                dzi = (long)(!d.z ? 0x3fffffff / 512 : abs(d.x * 1024 / d.z));
                dz = dzi / 2;
        } else if(abs(d.y) >= abs(d.z)) {
                dyi = 1024;
                dy = 512;
                dxi = (long)(!d.x ? 0x3fffffff / 512 : abs(d.y * 1024 / d.x));
                dx = dxi / 2;
                dzi = (long)(!d.z ? 0x3fffffff / 512 : abs(d.y * 1024 / d.z));
                dz = dzi / 2;
        } else {
                dzi = 1024;
                dz = 512;
                dxi = (long)(!d.x ? 0x3fffffff / 512 : abs(d.z * 1024 / d.x));
                dx = dxi / 2;
                dyi = (long)(!d.y ? 0x3fffffff / 512 : abs(d.z * 1024 / d.y));
                dy = dyi / 2;
        }
        if(ixi >= 0)
                dx = dxi - dx;
        if(iyi >= 0)
                dy = dyi - dy;
        if(izi >= 0)
                dz = dzi - dz;

        if(capacity < 1) capacity = 1;
        while(1) {
                if(cube_array != NULL && count < capacity)
                        cube_array[count] = c;
                count++;
                if(count >= capacity)
                        return count;

                if(c.x == x2 && c.y == y2 && c.z == z2)
                        return count;

                if(dz <= dx && dz <= dy) {
                        c.z += izi;
                        /* Callers pass protocol coordinates: the second axis is
                           the horizontal y (0..map_size_z) and the third is the
                           height (0..map_size_y). Checking them the other way
                           round truncated every north/south or diagonal line
                           after its first block. */
                        if(c.z < 0 || c.z >= map_size_y)
                                return count;
                        dz += dzi;
                } else {
                        if(dx < dy) {
                                c.x += ixi;
                                if((unsigned long)c.x >= (unsigned long)map_size_x)
                                        return count;
                                dx += dxi;
                        } else {
                                c.y += iyi;
                                if((unsigned long)c.y >= (unsigned long)map_size_z)
                                        return count;
                                dy += dyi;
                        }
                }
        }
}

int map_cube_line(int x1, int y1, int z1, int x2, int y2, int z2, struct Point* cube_array) {
        return map_cube_line_capped(x1, y1, z1, x2, y2, z2, cube_array, 64);
}

/* Edit Mode Block Lines are not capped at the base protocol's 64 points.
   A line across the 512x512x64 world has at most 1088 steps. */
int map_cube_line_full(int x1, int y1, int z1, int x2, int y2, int z2, struct Point* cube_array) {
        return map_cube_line_capped(x1, y1, z1, x2, y2, z2, cube_array, 1200);
}

static int lerp(int a, int b, int amt) { // amt from 0 to 8
        return a + (b - a) * amt / 8;
}

static int dirt_color_table[]
        = {0x506050, 0x605848, 0x705040, 0x804838, 0x704030, 0x603828, 0x503020, 0x402818, 0x302010};

// thanks to BR_ for deobfuscating this method
int map_dirt_color(int x, int y, int z) {
        if(y < 0 || y >= map_size_y) return 0;
        int vertical_slice = (map_size_y - 1 - y) / 8;
        int lerp_amt = (map_size_y - 1 - y) % 8;
        int dirt_base_color = dirt_color_table[vertical_slice];
        int dirt_next_color = dirt_color_table[vertical_slice + 1];

        int red = lerp(dirt_base_color & 0xFF0000, dirt_next_color & 0xFF0000, lerp_amt) >> 16;
        int green = lerp(dirt_base_color & 0x00FF00, dirt_next_color & 0x00FF00, lerp_amt) >> 8;
        int blue = lerp(dirt_base_color & 0x0000FF, dirt_next_color & 0x0000FF, lerp_amt);

        int rng = ms_rand() % 8;
        red += 4 * abs((x % 8) - 4) + rng;
        green += 4 * abs((z % 8) - 4) + rng;
        blue += 4 * abs(((map_size_y - 1 - y) % 8) - 4) + rng;

        return rgb(red, green, blue);
}

static unsigned int gkrand = 0;
int map_placedblock_color(int color) {
        color = color | 0x7F000000;
        gkrand = 0x1A4E86D * gkrand + 1;
        return color ^ (gkrand & 0x70707);
}

static bool map_replace_vxl(const void* v, size_t size) {
        struct libvxl_map next = {0};
        if(!libvxl_create(&next, 512, 512, 64, v, size)) {
                log_warn("Rejected malformed or unallocatable VXL map (%zu bytes)", size);
                return false; /* Keep the old, valid map. */
        }
        pthread_rwlock_wrlock(&map_lock);
        total_blocks_cache = -1;
        libvxl_free(&map);
        map = next;
        map_generation_counter++;
        pthread_rwlock_unlock(&map_lock);
        glowing_blocks_clear();
        water_invalidate();
        return true;
}

unsigned map_generation(void) {
        return map_generation_counter;
}

bool map_vxl_load(void* v, size_t size) {
        return map_replace_vxl(v, size);
}

bool map_load_aimtrainer(void) {
        size_t size;
        unsigned char* data = file_load_sized("maps/shot0560.vxl", &size);
        if(!data)
                return false;
        bool loaded = size > 0 && map_replace_vxl(data, size);
        free(data);
        return loaded;
}

bool map_save_file(const char* filename) {
        if(!filename)
                return false;
        pthread_rwlock_rdlock(&map_lock);
        size_t written = libvxl_writefile(&map, filename);
        pthread_rwlock_unlock(&map_lock);
        return written > 0;
}

void map_copy_blocks(struct libvxl_chunk_copy* copy, size_t x, size_t y) {
        pthread_rwlock_rdlock(&map_lock);
        libvxl_copy_chunk(&map, copy, x, y);
        pthread_rwlock_unlock(&map_lock);
}

int map_total_blocks(void) {
        /* The cache is published under the map lock so a concurrent
           map_set() (which invalidates it under the write lock) cannot
           be overwritten by a total computed from a pre-edit snapshot. */
        pthread_rwlock_wrlock(&map_lock);
        if(total_blocks_cache >= 0) {
                int cached = total_blocks_cache;
                pthread_rwlock_unlock(&map_lock);
                return cached;
        }

        size_t bits = (size_t)map.width * map.height * map.depth;
        size_t words = (bits + sizeof(size_t) * 8 - 1) / (sizeof(size_t) * 8);
        int total = 0;
        for(size_t i = 0; i < words; i++) {
                /* size_t is 64 bits wide on Windows too, so the low and
                   high halves are counted separately instead of letting
                   __builtin_popcountl() truncate the word. */
                uint64_t word = (uint64_t)map.geometry[i];
                total += __builtin_popcountll(word & 0xFFFFFFFFULL);
                total += __builtin_popcountll(word >> 32);
        }
        total_blocks_cache = total;
        pthread_rwlock_unlock(&map_lock);
        return total;
}

float map_sun_shadow(int x, int y, int z, int steps) {
        float ox = x + 0.5F + sun_dir[0] * 0.1F;
        float oy = y + 0.5F + sun_dir[1] * 0.1F;
        float oz = z + 0.5F + sun_dir[2] * 0.1F;

        int gx = (int)floorf(ox);
        int gy = (int)floorf(oy);
        int gz = (int)floorf(oz);

        int step_x = sun_dir[0] > 0.0F ? 1 : -1;
        int step_y = sun_dir[1] > 0.0F ? 1 : -1;
        int step_z = sun_dir[2] > 0.0F ? 1 : -1;

        float tdelta_x = sun_dir[0] != 0.0F ? fabsf(1.0F / sun_dir[0]) : 1e30F;
        float tdelta_y = sun_dir[1] != 0.0F ? fabsf(1.0F / sun_dir[1]) : 1e30F;
        float tdelta_z = sun_dir[2] != 0.0F ? fabsf(1.0F / sun_dir[2]) : 1e30F;

        float tmax_x = sun_dir[0] > 0.0F ? ((gx + 1) - ox) * tdelta_x : (ox - gx) * tdelta_x;
        float tmax_y = sun_dir[1] > 0.0F ? ((gy + 1) - oy) * tdelta_y : (oy - gy) * tdelta_y;
        float tmax_z = sun_dir[2] > 0.0F ? ((gz + 1) - oz) * tdelta_z : (oz - gz) * tdelta_z;

        map_read_lock();
        for(int i = 0; i < steps; i++) {
                if(tmax_x < tmax_y && tmax_x < tmax_z) {
                        gx += step_x;
                        tmax_x += tdelta_x;
                } else if(tmax_y < tmax_z) {
                        gy += step_y;
                        tmax_y += tdelta_y;
                } else {
                        gz += step_z;
                        tmax_z += tdelta_z;
                }

                if(gy >= map_size_y)
                        { map_read_unlock(); return 1.0F; }
                if(gy < 0)
                        { map_read_unlock(); return 1.0F; }
                if(gx < 0 || gx >= map_size_x || gz < 0 || gz >= map_size_z)
                        { map_read_unlock(); return 1.0F; }

                if(!map_isair_nolock(gx, gy, gz))
                        { map_read_unlock(); return 0.0F; }
        }
        map_read_unlock();

        return 1.0F;
}
