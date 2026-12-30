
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

#include <pthread.h>
#include <signal.h>
#include <math.h>
#include <stdlib.h>
#include <float.h>
#include <string.h>

#include "common.h"
#include "window.h"
#include "config.h"
#include "texture.h"
#include "log.h"
#include "matrix.h"
#include "map.h"
#include "camera.h"
#include "tesselator.h"
#include "chunk.h"
#include "channel.h"
#include "utils.h"
#include "water.h"
#include "lighting.h"
#include "shadow.h"
#include "glowing_blocks.h"
/* pthread_spinlock_t is Linux-only. macOS and Android's Bionic lack it.
   Use a mutex on those platforms; the spinlock is a micro-optimisation
   that is only relevant on multi-core Linux anyway. */
#if defined(__linux__) && !defined(__ANDROID__)
#  define CHUNK_LOCK_T          pthread_spinlock_t
#  define chunk_lock_init(l)    pthread_spin_init(l, PTHREAD_PROCESS_PRIVATE)
#  define chunk_lock_lock(l)    pthread_spin_lock(l)
#  define chunk_lock_unlock(l)  pthread_spin_unlock(l)
#  define chunk_lock_destroy(l) pthread_spin_destroy(l)
#else
#  define CHUNK_LOCK_T          pthread_mutex_t
#  define chunk_lock_init(l)    pthread_mutex_init(l, NULL)
#  define chunk_lock_lock(l)    pthread_mutex_lock(l)
#  define chunk_lock_unlock(l)  pthread_mutex_unlock(l)
#  define chunk_lock_destroy(l) pthread_mutex_destroy(l)
#endif


struct chunk chunks[CHUNKS_PER_DIM * CHUNKS_PER_DIM];

HashTable chunk_block_queue;
struct channel chunk_work_queue;
struct channel chunk_result_queue;
CHUNK_LOCK_T chunk_block_queue_lock;

static uint64_t chunk_gen = 0;
static int chunk_bulk_pending = 0;
static struct chunk_result_packet chunk_result_stash;
static bool chunk_result_deferred = false;
static pthread_t chunk_threads[CHUNK_WORKERS_MAX];
static int chunk_thread_count = 0;

/* The mesher's world, snapshotted on the main thread when the packet is
   enqueued. Every input a worker reads is copied here, so a settings
   commit midway through a mesh cannot tear the world the mesh was made
   in. `struct RENDER_OPTIONS` is replaced wholesale by one memcpy in
   hud.c when a setting is committed, so reading it from a worker is a
   data race: a mesher could observe a torn `textured_blocks` between
   tesselator_create() and the dispatch, which either uploads
   uninitialised texcoords or writes through a NULL t->texcoords. The
   same tearing applies to the lighting, shadow and water state the
   meshers bake into their vertices. */
struct chunk_render_snapshot {
        bool textured_blocks;
        bool greedy_meshing;
        bool ambient_occlusion;
        bool world_lighting;   /* lighting_world_supported() */
        bool separate_water;   /* water_surface_enabled() */
        bool baked_shadows;    /* shadow_baked_enabled() */
        float ao_multiplier;
        float sun_scale;       /* lighting_sunlight_scale() */
        float shadow_intensity;
};

struct chunk_work_packet {
        size_t chunk_x;
        size_t chunk_y;
        struct chunk* chunk;
        uint64_t gen;
        bool bulk;
        struct chunk_render_snapshot snapshot;
};

/* Take the snapshot of the world as it stands now. Called on the main
   thread, where the settings are committed. */
static void chunk_render_snapshot_take(struct chunk_render_snapshot* out) {
        out->textured_blocks = settings.textured_blocks != 0;
        out->greedy_meshing = settings.greedy_meshing != 0;
        out->ambient_occlusion = settings.ambient_occlusion != 0;
        out->world_lighting = lighting_world_supported();
        out->separate_water = water_surface_enabled();
        out->baked_shadows = shadow_baked_enabled();
        out->ao_multiplier = settings.ao_multiplier;
        out->sun_scale = lighting_sunlight_scale();
        out->shadow_intensity = settings.shadow_intensity;
}

/* The meshers, each carrying the world it was given. */
static void chunk_generate_greedy_snap(struct libvxl_chunk_copy* blocks, size_t start_x, size_t start_z,
                                       struct tesselator* tess, int* max_height,
                                       const struct chunk_render_snapshot* snap);
static void chunk_generate_naive_snap(struct libvxl_chunk_copy* blocks, struct tesselator* tess,
                                      int* max_height, int ao,
                                      const struct chunk_render_snapshot* snap);
static void chunk_generate_textured_snap(struct libvxl_chunk_copy* blocks, struct tesselator* tess,
                                         int* max_height,
                                         const struct chunk_render_snapshot* snap);

struct chunk_result_packet {
        struct chunk* chunk;
        int max_height;
        struct tesselator tesselator;
        uint32_t* minimap_data;
        uint64_t gen;
        bool bulk;
};

struct chunk_render_call {
        struct chunk* chunk;
        int mirror_x;
        int mirror_y;
        float dist_sq; // cached camera distance², computed once, not per qsort compare
};

void chunk_init() {
        /* Reset the generation together with the per-chunk copies: chunk_gen is
           only incremented by chunk_rebuild_all(), so leaving it non-zero here
           would make every later block-edit result compare unequal to a freshly
           zeroed chunk->gen and be silently dropped. */
        chunk_gen = 0;
        chunk_bulk_pending = 0;
        chunk_result_deferred = false;
        memset(&chunk_result_stash, 0, sizeof(chunk_result_stash));

        for(size_t x = 0; x < CHUNKS_PER_DIM; x++) {
                for(size_t y = 0; y < CHUNKS_PER_DIM; y++) {
                        struct chunk* c = chunks + x + y * CHUNKS_PER_DIM;
                        c->created = false;
                        c->max_height = 1;
                        c->gen = 0;
                        c->x = x;
                        c->y = y;
                }
        }

        if(!channel_create(&chunk_work_queue, sizeof(struct chunk_work_packet), CHUNKS_PER_DIM * CHUNKS_PER_DIM) ||
           !channel_create(&chunk_result_queue, sizeof(struct chunk_result_packet), CHUNKS_PER_DIM * CHUNKS_PER_DIM)) {
                log_fatal("Could not allocate chunk queues");
                exit(1);
        }
        ht_setup(&chunk_block_queue, sizeof(struct chunk*), sizeof(struct chunk_work_packet), 64);

        chunk_lock_init(&chunk_block_queue_lock);

        int chunk_enabled_cores = min(max(window_cpucores() - 1, 1), CHUNK_WORKERS_MAX);
        log_info("%i cores enabled for chunk generation", chunk_enabled_cores);

        chunk_thread_count = 0;
        for(int k = 0; k < chunk_enabled_cores; k++) {
                int err = pthread_create(&chunk_threads[chunk_thread_count], NULL, chunk_generate, NULL);
                if(err) log_warn("Could not start chunk worker (%d)", err);
                else chunk_thread_count++;
        }
        if(!chunk_thread_count) {
                log_fatal("Could not start any chunk workers");
                exit(1);
        }
}

static int chunk_sort(const void* a, const void* b) {
        // near-to-far so opaque geometry benefits from early-z rejection.
        // old version recomputed both distances every comparison AND
        // truncated a float difference to int — cached key fixes both.
        float da = ((const struct chunk_render_call*)a)->dist_sq;
        float db = ((const struct chunk_render_call*)b)->dist_sq;
        return (da > db) - (da < db);
}

struct chunk_transform_state {
        bool active;
        int mirror_x;
        int mirror_y;
};

static void chunk_transform_apply(struct chunk_transform_state* state, const struct chunk_render_call* call) {
        if(!call->chunk->created
           || (state->active && call->mirror_x == state->mirror_x && call->mirror_y == state->mirror_y))
                return;

        if(state->active)
                matrix_pop(matrix_model);
        matrix_push(matrix_model);
        matrix_translate(matrix_model, call->mirror_x * map_size_x, 0.0F, call->mirror_y * map_size_z);
        matrix_upload();
#if !defined(OPENGL_ES) && !defined(OPENGL_CORE)
        /* Compatibility GLSL does not participate in matrix_upload(); keep
           wrapped chunk copies aligned with their point lights. */
        lighting_world_update_matrices();
#endif
        state->active = true;
        state->mirror_x = call->mirror_x;
        state->mirror_y = call->mirror_y;
}

static void chunk_transform_finish(struct chunk_transform_state* state) {
        if(state->active)
                matrix_pop(matrix_model);
}

static void chunk_render(const struct chunk_render_call* call) {
        if(call->chunk->created)
                glx_displaylist_draw(&call->chunk->display_list, GLX_DISPLAYLIST_NORMAL);
}

/* Persistent scratch buffer shared by the camera and sun-depth terrain passes.
   It only grows and both consumers run serially on the main thread. */
static struct chunk_render_call* chunk_draw_buf = NULL;
static int chunk_draw_buf_cap = 0;

void chunk_deinit(void) {
        channel_clear(&chunk_work_queue);
        for(int k = 0; k < chunk_thread_count; k++) {
                struct chunk_work_packet stop = {0};
                channel_put(&chunk_work_queue, &stop);
        }
        for(int k = 0; k < chunk_thread_count; k++)
                pthread_join(chunk_threads[k], NULL);
        chunk_thread_count = 0;
        struct chunk_result_packet result;
        while(channel_try_await(&chunk_result_queue, &result)) {
                tesselator_free(&result.tesselator);
                free(result.minimap_data);
        }
        for(int k = 0; k < CHUNKS_PER_DIM * CHUNKS_PER_DIM; k++) {
                if(chunks[k].created) {
                        glx_displaylist_destroy(&chunks[k].display_list);
                        chunks[k].created = false;
                }
        }
        free(chunk_draw_buf);
        chunk_draw_buf = NULL;
        chunk_draw_buf_cap = 0;
        ht_destroy(&chunk_block_queue);
        chunk_lock_destroy(&chunk_block_queue_lock);
        channel_destroy(&chunk_result_queue);
        channel_destroy(&chunk_work_queue);
        /* A result the frame budget never spent owns a whole tesselator; drop it
           here rather than handing a stale packet to the next init(). */
        if(chunk_result_deferred) {
                tesselator_free(&chunk_result_stash.tesselator);
                free(chunk_result_stash.minimap_data);
                chunk_result_deferred = false;
        }
        memset(&chunk_result_stash, 0, sizeof(chunk_result_stash));
        chunk_bulk_pending = 0;
}

/* Keep the camera's chunk and two neighboring columns in every direction.
   This covers ground underfoot and behind a sprinting/turning player,
   including diagonals, without disabling culling for the rest of the map. */
#define CHUNK_NEAR_DRAW_RADIUS 2

static int chunk_collect_draw_calls(float render_distance, bool use_camera_frustum) {
        int overshoot = ((int)render_distance + CHUNK_SIZE - 1) / CHUNK_SIZE + 1;
        /* Cover the whole safety area at wrapped map edges, even with a very
           short spectator distance (including a camera exactly on the seam). */
        if(use_camera_frustum)
                overshoot = max(overshoot, CHUNK_NEAR_DRAW_RADIUS + 1);

        int camera_chunk_x = (int)floorf(camera_x / CHUNK_SIZE);
        int camera_chunk_z = (int)floorf(camera_z / CHUNK_SIZE);

        /* The candidate count grows beyond the old fixed map-sized array at
           large spectator/shadow distances, so size it from the actual scan. */
        int iter = CHUNKS_PER_DIM + 2 * overshoot;
        if(iter > 2048) return -1;
        int cap = iter * iter;
        if(cap > chunk_draw_buf_cap) {
                struct chunk_render_call* grown = realloc(chunk_draw_buf,
                                                          sizeof(struct chunk_render_call) * (size_t)cap);
                if(!grown) {
                        log_error("chunk draw list: out of memory (%i chunk slots)", cap);
                        return -1;
                }
                chunk_draw_buf = grown;
                chunk_draw_buf_cap = cap;
        }

        int index = 0;
        float rd = render_distance + 1.414F * CHUNK_SIZE;
        float rd_sq = rd * rd;
        for(int y = -overshoot; y < CHUNKS_PER_DIM + overshoot; y++) {
                for(int x = -overshoot; x < CHUNKS_PER_DIM + overshoot; x++) {
                        float distance_sq = distance2D((x + 0.5F) * CHUNK_SIZE,
                                                       (y + 0.5F) * CHUNK_SIZE,
                                                       camera_x, camera_z);
                        /* Use unwrapped chunk coordinates here: each visible map
                           copy has its own position relative to the camera. */
                        bool near_camera = use_camera_frustum
                                && x >= camera_chunk_x - CHUNK_NEAR_DRAW_RADIUS
                                && x <= camera_chunk_x + CHUNK_NEAR_DRAW_RADIUS
                                && y >= camera_chunk_z - CHUNK_NEAR_DRAW_RADIUS
                                && y <= camera_chunk_z + CHUNK_NEAR_DRAW_RADIUS;
                        if(index >= cap || (!near_camera && distance_sq > rd_sq))
                                continue;

                        uint32_t tmp_x = ((uint32_t)x) % CHUNKS_PER_DIM;
                        uint32_t tmp_y = ((uint32_t)y) % CHUNKS_PER_DIM;
                        struct chunk* c = chunks + tmp_x + tmp_y * CHUNKS_PER_DIM;
                        if(use_camera_frustum && !near_camera
                           && !camera_CubeInFrustum((x + 0.5F) * CHUNK_SIZE, 0.0F,
                                                   (y + 0.5F) * CHUNK_SIZE,
                                                   CHUNK_SIZE / 2, c->max_height))
                                continue;

                        chunk_draw_buf[index++] = (struct chunk_render_call) {
                                .chunk = c,
                                .mirror_x = (x < 0) ? -1 : ((x >= CHUNKS_PER_DIM) ? 1 : 0),
                                .mirror_y = (y < 0) ? -1 : ((y >= CHUNKS_PER_DIM) ? 1 : 0),
                                .dist_sq = distance_sq,
                        };
                }
        }
        return index;
}

void chunk_draw_visible(void) {
        int count = chunk_collect_draw_calls(settings.render_distance, true);
        if(count < 0)
                return;

        /* Near-to-far lets opaque camera rendering benefit from early depth. */
        qsort(chunk_draw_buf, count, sizeof(struct chunk_render_call), chunk_sort);

        /* Texture coordinates are a chunk-mesh property and normally identical
           for the whole map. Bind the shared atlas once instead of once per
           visible chunk. The transition handling preserves correct legacy GL
           behavior while old/new meshes briefly coexist after a setting change. */
        bool atlas_bound = false;
        struct chunk_transform_state transform = {0};
#if !defined(OPENGL_ES) && !defined(OPENGL_CORE)
        bool legacy_texturing = false;
#endif
        /* Hold the client arrays enabled for the whole run: this loop used to
           enable and disable up to four of them around every single chunk. */
        glx_client_state_begin();
        for(int k = 0; k < count; k++) {
                struct chunk_render_call* call = chunk_draw_buf + k;
                struct chunk* c = call->chunk;
                bool textured = c->created && c->display_list.has_texcoord;
                if(textured && !atlas_bound) {
                        glActiveTexture(GL_TEXTURE0);
                        glBindTexture(GL_TEXTURE_2D, texture_blocks_atlas()->texture_id);
                        atlas_bound = true;
                }
#if !defined(OPENGL_ES) && !defined(OPENGL_CORE)
                if(textured != legacy_texturing) {
                        if(textured)
                                glEnable(GL_TEXTURE_2D);
                        else
                                glDisable(GL_TEXTURE_2D);
                        legacy_texturing = textured;
                }
#endif
                chunk_transform_apply(&transform, call);
                chunk_render(call);
        }
        chunk_transform_finish(&transform);
        glx_client_state_end();
#if !defined(OPENGL_ES) && !defined(OPENGL_CORE)
        if(legacy_texturing)
                glDisable(GL_TEXTURE_2D);
#endif
}

void chunk_draw_shadow(float render_distance) {
        int count = chunk_collect_draw_calls(fmaxf(render_distance, 0.0F), false);
        if(count < 0)
                return;
        /* The depth-only shader does not sample the terrain atlas. Upload its
           model transform only when a wrapped map copy changes it. */
        struct chunk_transform_state transform = {0};
        glx_client_state_begin();
        for(int k = 0; k < count; k++) {
                struct chunk_render_call* call = chunk_draw_buf + k;
                chunk_transform_apply(&transform, call);
                chunk_render(call);
        }
        chunk_transform_finish(&transform);
        glx_client_state_end();
}

/* Client-side render hiding of single cells, the smoke extension's
   turret pillars: the cell stays solid and collidable in libvxl; the
   meshers keep it out of the terrain mesh, the way XRSpades'
   GameMap::SetHidden does. One bit per cell over the whole 512 x 64 x
   512 map; writes are word-atomic so a worker meshing a chunk never
   reads a half-flipped word. */
#define CHUNK_HIDDEN_DIM 512
#define CHUNK_HIDDEN_HEIGHT 64
/* Both dimensions are fixed by libvxl_create(&map, 512, 512, 64, ...) in
   map_init(); the runtime guards below must stay in step with them. */
_Static_assert(CHUNK_HIDDEN_DIM == 512 && CHUNK_HIDDEN_HEIGHT == 64,
               "chunk_hidden_bitmap must match the dimensions passed to libvxl_create()");
static uint32_t chunk_hidden_bitmap[(CHUNK_HIDDEN_DIM * CHUNK_HIDDEN_DIM * CHUNK_HIDDEN_HEIGHT) / 32];
/* Population count of the bitmap, maintained next to the bit flips. Meshing
   probes the bitmap once per voxel plus once per neighbour, which is tens of
   millions of atomic loads on a full map load; the count lets the common
   "nothing is hidden" case cost one load instead. */
static volatile uint32_t chunk_hidden_count = 0;

bool chunk_cell_hidden(int x, int y, int z) {
        if(!chunk_hidden_count)
                return false;
        if(x < 0 || x >= map_size_x || y < 0 || y >= map_size_y || z < 0 || z >= map_size_z)
                return false;
        size_t bit = (size_t)x + ((size_t)z + (size_t)y * CHUNK_HIDDEN_DIM) * CHUNK_HIDDEN_DIM;
        uint32_t word = __atomic_load_n(chunk_hidden_bitmap + bit / 32, __ATOMIC_RELAXED);
        return (word >> (bit % 32)) & 1U;
}

void chunk_set_cell_hidden(int x, int y, int z, bool hidden) {
        if(x < 0 || x >= map_size_x || y < 0 || y >= map_size_y || z < 0 || z >= map_size_z)
                return;
        size_t bit = (size_t)x + ((size_t)z + (size_t)y * CHUNK_HIDDEN_DIM) * CHUNK_HIDDEN_DIM;
        uint32_t* word = chunk_hidden_bitmap + bit / 32;
        uint32_t mask = 1U << (bit % 32);
        bool was = (__atomic_load_n(word, __ATOMIC_RELAXED) & mask) != 0;
        if(was == hidden)
                return;
        if(hidden) {
                __atomic_fetch_or(word, mask, __ATOMIC_RELAXED);
                __atomic_fetch_add(&chunk_hidden_count, 1U, __ATOMIC_RELAXED);
        } else {
                __atomic_fetch_and(word, ~mask, __ATOMIC_RELAXED);
                __atomic_fetch_sub(&chunk_hidden_count, 1U, __ATOMIC_RELAXED);
        }
        chunk_refile_cell(x, y, z);
}

/* The cell and its six neighbours: the chunk itself and any chunk
   whose face culling looks at the cell. Asked for on its own so a
   rebuild lost in the join storm can be asked for again. */
void chunk_refile_cell(int x, int y, int z) {
        chunk_block_update(x, y, z);
        chunk_block_update(x - 1, y, z);
        chunk_block_update(x + 1, y, z);
        chunk_block_update(x, y - 1, z);
        chunk_block_update(x, y + 1, z);
        chunk_block_update(x, y, z - 1);
        chunk_block_update(x, y, z + 1);
}

static __attribute__((always_inline)) inline bool solid_array_isair(struct libvxl_chunk_copy* blocks, uint32_t x,
                                                                                                                                        int32_t y, uint32_t z) {
        if(y < 0)
                return false;
        if(y >= map_size_y)
                return true;

        return !libvxl_copy_chunk_is_solid(blocks, x % map_size_x, z % map_size_z, map_size_y - 1 - y) ||
               chunk_cell_hidden((int)(x % map_size_x), y, (int)(z % map_size_z));
}

/* The dedicated water pass replaces seabed geometry only in actual water
   columns. A solid block at WATER_LEVEL makes the column dry, so its floor
   must stay in the terrain mesh instead of leaving the holes fixed in PR #12. */
static __attribute__((always_inline)) inline bool chunk_block_hidden_by_water(
        struct libvxl_chunk_copy* blocks, int x, int y, int z, bool separate_water_surface) {
        return separate_water_surface && (float)y < WATER_LEVEL
               && solid_array_isair(blocks, x, (int)WATER_LEVEL, z);
}

static __attribute__((always_inline)) inline float solid_sunblock(struct libvxl_chunk_copy* blocks, uint32_t x,
                                                                                                                                  uint32_t y, uint32_t z) {
        int dec = 18;
        int i = 127;

        while(dec && y < map_size_y) {
                if(!solid_array_isair(blocks, x, ++y, --z))
                        i -= dec;
                dec -= 2;
        }

        return (float)i / 127.0F;
}

void* chunk_generate(void* data) {
        while(1) {
                struct chunk_work_packet work;
                channel_await(&chunk_work_queue, &work);

                if(!work.chunk)
                        break;

                struct chunk_result_packet result;
                result.chunk = work.chunk;
                result.gen = work.gen;
                result.bulk = work.bulk;
                result.minimap_data = calloc(CHUNK_SIZE * CHUNK_SIZE, sizeof(uint32_t));
                CHECK_ALLOCATION_ERROR(result.minimap_data)
                /* Keep flat face normals in terrain VBOs while the terrain shader
                   is active. They are generated automatically by the tesselator
                   and dropped again when the runtime setting is disabled. */
                tesselator_create(&result.tesselator, VERTEX_INT, work.snapshot.world_lighting,
                                  work.snapshot.textured_blocks);

                struct libvxl_chunk_copy blocks;
                map_copy_blocks(&blocks, work.chunk_x * CHUNK_SIZE, work.chunk_y * CHUNK_SIZE);

                if(work.snapshot.textured_blocks) {
                        chunk_generate_textured_snap(&blocks, &result.tesselator, &result.max_height,
                                                     &work.snapshot);
                } else if(work.snapshot.greedy_meshing)
                        chunk_generate_greedy_snap(&blocks, work.chunk_x * CHUNK_SIZE, work.chunk_y * CHUNK_SIZE,
                                                   &result.tesselator, &result.max_height, &work.snapshot);
                else
                        chunk_generate_naive_snap(&blocks, &result.tesselator, &result.max_height,
                                                  work.snapshot.ambient_occlusion, &work.snapshot);

                // use the fact that libvxl orders libvxl_blocks by top-down coordinate first in its data structure
                size_t chunk_x = work.chunk_x * CHUNK_SIZE;
                size_t chunk_y = work.chunk_y * CHUNK_SIZE;
                uint32_t last_position = 0;
                for(int k = blocks.blocks_sorted_count - 1; k >= 0; k--) {
                        struct libvxl_block* blk = blocks.blocks_sorted + k;

                        if(blk->position != last_position || k == blocks.blocks_sorted_count - 1) {
                                last_position = blk->position;

                                int x = key_getx(blk->position);
                                int z = key_gety(blk->position);

                                uint32_t* out = result.minimap_data + (x - chunk_x + (z - chunk_y) * CHUNK_SIZE);

                                if((x % 64) > 0 && (z % 64) > 0) {
                                        *out = rgb2bgr(blk->color) | 0xFF000000;
                                } else {
                                        *out = rgba(255, 255, 255, 255);
                                }
                        }
                }

                libvxl_copy_chunk_destroy(&blocks);

                channel_put(&chunk_result_queue, &result);
        }

        return NULL;
}

/* ── Glowing blocks ────────────────────────────────────────────────────────
   A block placed with the colour picker's glow toggle is the light itself, so
   its own faces are meshed at the colour it emits: no sun shade, no AO, and a
   vertex alpha the terrain shaders read as "this surface is the light". The
   registry sits behind a mutex and meshing runs on a worker thread, so each
   chunk snapshots it once instead of locking per voxel. */

#define CHUNK_GLOWING_MAX 64

static int chunk_glow_snapshot(const struct libvxl_chunk_copy* blocks, struct glowing_block_sample* out) {
        if(!blocks)
                return 0;
        return glowing_blocks_collect((int)blocks->grid_x, 0, (int)blocks->grid_y,
                                      (int)blocks->grid_x + CHUNK_SIZE - 1, (int)blocks->depth - 1,
                                      (int)blocks->grid_y + CHUNK_SIZE - 1, out, CHUNK_GLOWING_MAX);
}

static const struct glowing_block_sample* chunk_glow_at(const struct glowing_block_sample* list, int count,
                                                       int x, int y, int z) {
        for(int i = 0; i < count; i++)
                if(list[i].x == x && list[i].y == y && list[i].z == z)
                        return &list[i];
        return NULL;
}

/* The vertex colour of an emissive face. `white` keeps a textured face neutral so
   the atlas shows its own colours at full brightness. The marker is only written
   where a shader can act on it; the fixed-function path bakes vertex light and
   would only see a stray alpha. */
static uint32_t chunk_glow_vertex_color(const struct glowing_block_sample* block, bool white, bool world_lighting) {
        uint32_t vertex_alpha = world_lighting ? GLOWING_BLOCK_VERTEX_ALPHA : 255U;
        if(white)
                return rgba(255, 255, 255, vertex_alpha);

        float rgb[3];
        glowing_blocks_light_color(block->color, rgb, NULL);
        return rgba((int)(rgb[0] * 255.0F + 0.5F), (int)(rgb[1] * 255.0F + 0.5F),
                    (int)(rgb[2] * 255.0F + 0.5F), vertex_alpha);
}

/* Greedy merging keys on colour alone, so a glowing block would otherwise merge
   with a neighbour of the same colour and repaint rows of ordinary terrain --
   and a neighbour would merge into the glowing block's quad. Neither side of a
   merge may be glowing: `seed` is the voxel whose quad is being built. */
static bool chunk_glow_merge_matches(struct libvxl_chunk_copy* blocks, const struct glowing_block_sample* list,
                                     int count, int seed_x, int seed_y, int seed_z,
                                     int x, int y, int z, uint32_t color) {
        if(count > 0
           && (chunk_glow_at(list, count, seed_x, seed_y, seed_z) || chunk_glow_at(list, count, x, y, z)))
                return false;
        return libvxl_copy_chunk_get_color(blocks, x, z, map_size_y - 1 - y) == color;
}

static void chunk_generate_greedy_snap(struct libvxl_chunk_copy* blocks, size_t start_x, size_t start_z, struct tesselator* tess,
                                       int* max_height, const struct chunk_render_snapshot* snap) {
        *max_height = 0;
        /* Hide static seabed blocks only where the animated surface actually
           replaces them; dry-ground floor blocks must remain meshed.
           Match naive/AO meshes: shader-lit chunks keep raw colours, while
           fixed-function chunks bake the current sky/sunlight level. */
        bool separate_water_surface = snap->separate_water;
        const bool world_lighting = snap->world_lighting;
        float baked_sunlight = world_lighting ? 1.0F : snap->sun_scale;

        struct glowing_block_sample glows[CHUNK_GLOWING_MAX];
        int glow_count = chunk_glow_snapshot(blocks, glows);

        int checked_voxels[2][CHUNK_SIZE * CHUNK_SIZE];
        int checked_voxels2[2][CHUNK_SIZE * map_size_y];

        for(int z = start_z; z < start_z + CHUNK_SIZE; z++) {
                memset(checked_voxels2[0], 0, sizeof(int) * CHUNK_SIZE * map_size_y);
                memset(checked_voxels2[1], 0, sizeof(int) * CHUNK_SIZE * map_size_y);

                for(int x = start_x; x < start_x + CHUNK_SIZE; x++) {
                        for(int y = 0; y < map_size_y; y++) {
                                if(!solid_array_isair(blocks, x, y, z)) {
                                        if(*max_height < y) {
                                                *max_height = y;
                                        }
                                        if(chunk_block_hidden_by_water(blocks, x, y, z, separate_water_surface))
                                                continue;
                                        if(chunk_cell_hidden(x, y, z))
                                                continue;

                                        uint32_t col = libvxl_copy_chunk_get_color(blocks, x, z, map_size_y - 1 - y);
                                        int r = blue(col) * baked_sunlight;
                                        int g = green(col) * baked_sunlight;
                                        int b = red(col) * baked_sunlight;
                                        const struct glowing_block_sample* glow
                                                = glow_count > 0
                                                        ? chunk_glow_at(glows, glow_count, x, y, z)
                                                        : NULL;

                                        if((z == 0 && solid_array_isair(blocks, x, y, map_size_z - 1))
                                           || (z > 0 && solid_array_isair(blocks, x, y, z - 1))) {
                                                if(checked_voxels2[0][y + (x - start_x) * map_size_y] == 0) {
                                                        int len_y = 1;
                                                        int len_x = 1;

                                                        for(int a = 1; a < map_size_y - y; a++) {
                                                                if(!solid_array_isair(blocks, x, y + a, z)
                                                                   && chunk_glow_merge_matches(blocks, glows, glow_count, x, y, z, x, (y + a), z, col)
                                                                   && checked_voxels2[0][y + a + (x - start_x) * map_size_y] == 0
                                                                   && ((z == 0 && solid_array_isair(blocks, x, y + a, map_size_z - 1))
                                                                           || (z > 0 && solid_array_isair(blocks, x, y + a, z - 1))))
                                                                        len_y++;
                                                                else
                                                                        break;
                                                        }

                                                        for(int b = 1; b < (start_x + CHUNK_SIZE - x); b++) {
                                                                int a;
                                                                for(a = 0; a < len_y; a++) {
                                                                        if(solid_array_isair(blocks, x + b, y + a, z)
                                                                           || !chunk_glow_merge_matches(blocks, glows, glow_count, x, y, z, x + b, (y + a), z, col)
                                                                           || checked_voxels2[0][y + a + (x + b - start_x) * map_size_y] != 0
                                                                           || !((z == 0 && solid_array_isair(blocks, x + b, y + a, map_size_z - 1))
                                                                                        || (z > 0 && solid_array_isair(blocks, x + b, y + a, z - 1))))
                                                                                break;
                                                                }
                                                                if(a == len_y)
                                                                        len_x++;
                                                                else
                                                                        break;
                                                        }

                                                        for(int b = 0; b < len_x; b++)
                                                                for(int a = 0; a < len_y; a++)
                                                                        checked_voxels2[0][y + a + (x + b - start_x) * map_size_y] = 1;

                                                        tesselator_set_color(tess, glow ? chunk_glow_vertex_color(glow, false, world_lighting) : rgba(r * 0.875F, g * 0.875F, b * 0.875F, 255));
                                                        tesselator_addi_simple(
                                                                tess, (int16_t[]) {x, y, z, x, y + len_y, z, x + len_x, y + len_y, z, x + len_x, y, z});
                                                }
                                        }

                                        if((z == map_size_z - 1 && solid_array_isair(blocks, x, y, 0))
                                           || (z < map_size_z - 1 && solid_array_isair(blocks, x, y, z + 1))) {
                                                if(checked_voxels2[1][y + (x - start_x) * map_size_y] == 0) {
                                                        int len_y = 1;
                                                        int len_x = 1;

                                                        for(int a = 1; a < map_size_y - y; a++) {
                                                                if(!solid_array_isair(blocks, x, y + a, z)
                                                                   && chunk_glow_merge_matches(blocks, glows, glow_count, x, y, z, x, (y + a), z, col)
                                                                   && checked_voxels2[1][y + a + (x - start_x) * map_size_y] == 0
                                                                   && ((z == map_size_z - 1 && solid_array_isair(blocks, x, y + a, 0))
                                                                           || (z < map_size_z - 1 && solid_array_isair(blocks, x, y + a, z + 1))))
                                                                        len_y++;
                                                                else
                                                                        break;
                                                        }

                                                        for(int b = 1; b < (start_x + CHUNK_SIZE - x); b++) {
                                                                int a;
                                                                for(a = 0; a < len_y; a++) {
                                                                        if(solid_array_isair(blocks, x + b, y + a, z)
                                                                           || !chunk_glow_merge_matches(blocks, glows, glow_count, x, y, z, x + b, (y + a), z, col)
                                                                           || checked_voxels2[1][y + a + (x + b - start_x) * map_size_y] != 0
                                                                           || !((z == map_size_z - 1 && solid_array_isair(blocks, x + b, y + a, 0))
                                                                                        || (z < map_size_z - 1 && solid_array_isair(blocks, x + b, y + a, z + 1))))
                                                                                break;
                                                                }
                                                                if(a == len_y)
                                                                        len_x++;
                                                                else
                                                                        break;
                                                        }

                                                        for(int b = 0; b < len_x; b++)
                                                                for(int a = 0; a < len_y; a++)
                                                                        checked_voxels2[1][y + a + (x + b - start_x) * map_size_y] = 1;

                                                        tesselator_set_color(tess, glow ? chunk_glow_vertex_color(glow, false, world_lighting) : rgba(r * 0.625F, g * 0.625F, b * 0.625F, 255));
                                                        tesselator_addi_simple(tess,
                                                                                                   (int16_t[]) {x, y, z + 1, x + len_x, y, z + 1, x + len_x, y + len_y,
                                                                                                                                z + 1, x, y + len_y, z + 1});
                                                }
                                        }
                                }
                        }
                }
        }

        for(int x = start_x; x < start_x + CHUNK_SIZE; x++) {
                memset(checked_voxels2[0], 0, sizeof(int) * CHUNK_SIZE * map_size_y);
                memset(checked_voxels2[1], 0, sizeof(int) * CHUNK_SIZE * map_size_y);

                for(int z = start_z; z < start_z + CHUNK_SIZE; z++) {
                        for(int y = 0; y < map_size_y; y++) {
                                if(!solid_array_isair(blocks, x, y, z)) {
                                        if(*max_height < y) {
                                                *max_height = y;
                                        }
                                        if(chunk_block_hidden_by_water(blocks, x, y, z, separate_water_surface))
                                                continue;
                                        if(chunk_cell_hidden(x, y, z))
                                                continue;

                                        unsigned int col = libvxl_copy_chunk_get_color(blocks, x, z, map_size_y - 1 - y);
                                        int r = blue(col) * baked_sunlight;
                                        int g = green(col) * baked_sunlight;
                                        int b = red(col) * baked_sunlight;
                                        const struct glowing_block_sample* glow
                                                = glow_count > 0
                                                        ? chunk_glow_at(glows, glow_count, x, y, z)
                                                        : NULL;

                                        if((x == 0 && solid_array_isair(blocks, map_size_x - 1, y, z))
                                           || (x > 0 && solid_array_isair(blocks, x - 1, y, z))) {
                                                if(checked_voxels2[0][y + (z - start_z) * map_size_y] == 0) {
                                                        int len_y = 1;
                                                        int len_z = 1;

                                                        for(int a = 1; a < map_size_y - y; a++) {
                                                                if(!solid_array_isair(blocks, x, y + a, z)
                                                                   && chunk_glow_merge_matches(blocks, glows, glow_count, x, y, z, x, (y + a), z, col)
                                                                   && checked_voxels2[0][y + a + (z - start_z) * map_size_y] == 0
                                                                   && ((x == 0 && solid_array_isair(blocks, map_size_x - 1, y + a, z))
                                                                           || (x > 0 && solid_array_isair(blocks, x - 1, y + a, z))))
                                                                        len_y++;
                                                                else
                                                                        break;
                                                        }

                                                        for(int b = 1; b < (start_z + CHUNK_SIZE - z); b++) {
                                                                int a;
                                                                for(a = 0; a < len_y; a++) {
                                                                        if(solid_array_isair(blocks, x, y + a, z + b)
                                                                           || !chunk_glow_merge_matches(blocks, glows, glow_count, x, y, z, x, (y + a), z + b, col)
                                                                           || checked_voxels2[0][y + a + (z + b - start_z) * map_size_y] != 0
                                                                           || !((x == 0 && solid_array_isair(blocks, map_size_x - 1, y + a, z + b))
                                                                                        || (x > 0 && solid_array_isair(blocks, x - 1, y + a, z + b))))
                                                                                break;
                                                                }
                                                                if(a == len_y)
                                                                        len_z++;
                                                                else
                                                                        break;
                                                        }

                                                        for(int b = 0; b < len_z; b++)
                                                                for(int a = 0; a < len_y; a++)
                                                                        checked_voxels2[0][y + a + (z + b - start_z) * map_size_y] = 1;

                                                        tesselator_set_color(tess, glow ? chunk_glow_vertex_color(glow, false, world_lighting) : rgba(r * 0.75F, g * 0.75F, b * 0.75F, 255));
                                                        tesselator_addi_simple(
                                                                tess, (int16_t[]) {x, y, z, x, y, z + len_z, x, y + len_y, z + len_z, x, y + len_y, z});
                                                }
                                        }

                                        if((x == map_size_x - 1 && solid_array_isair(blocks, 0, y, z))
                                           || (x < map_size_x - 1 && solid_array_isair(blocks, x + 1, y, z))) {
                                                if(checked_voxels2[1][y + (z - start_z) * map_size_y] == 0) {
                                                        int len_y = 1;
                                                        int len_z = 1;

                                                        for(int a = 1; a < map_size_y - y; a++) {
                                                                if(!solid_array_isair(blocks, x, y + a, z)
                                                                   && chunk_glow_merge_matches(blocks, glows, glow_count, x, y, z, x, (y + a), z, col)
                                                                   && checked_voxels2[1][y + a + (z - start_z) * map_size_y] == 0
                                                                   && ((x == map_size_x - 1 && solid_array_isair(blocks, 0, y + a, z))
                                                                           || (x < map_size_x - 1 && solid_array_isair(blocks, x + 1, y + a, z))))
                                                                        len_y++;
                                                                else
                                                                        break;
                                                        }

                                                        for(int b = 1; b < (start_z + CHUNK_SIZE - z); b++) {
                                                                int a;
                                                                for(a = 0; a < len_y; a++) {
                                                                        if(solid_array_isair(blocks, x, y + a, z + b)
                                                                           || !chunk_glow_merge_matches(blocks, glows, glow_count, x, y, z, x, (y + a), z + b, col)
                                                                           || checked_voxels2[1][y + a + (z + b - start_z) * map_size_y] != 0
                                                                           || !((x == map_size_x - 1 && solid_array_isair(blocks, 0, y + a, z + b))
                                                                                        || (x < map_size_x - 1 && solid_array_isair(blocks, x + 1, y + a, z + b))))
                                                                                break;
                                                                }
                                                                if(a == len_y)
                                                                        len_z++;
                                                                else
                                                                        break;
                                                        }

                                                        for(int b = 0; b < len_z; b++)
                                                                for(int a = 0; a < len_y; a++)
                                                                        checked_voxels2[1][y + a + (z + b - start_z) * map_size_y] = 1;

                                                        tesselator_set_color(tess, glow ? chunk_glow_vertex_color(glow, false, world_lighting) : rgba(r * 0.75F, g * 0.75F, b * 0.75F, 255));
                                                        tesselator_addi_simple(tess,
                                                                                                   (int16_t[]) {x + 1, y, z, x + 1, y + len_y, z, x + 1, y + len_y,
                                                                                                                                z + len_z, x + 1, y, z + len_z});
                                                }
                                        }
                                }
                        }
                }
        }

        for(int y = 0; y < map_size_y; y++) {
                memset(checked_voxels[0], 0, sizeof(int) * CHUNK_SIZE * CHUNK_SIZE);
                memset(checked_voxels[1], 0, sizeof(int) * CHUNK_SIZE * CHUNK_SIZE);

                for(int x = start_x; x < start_x + CHUNK_SIZE; x++) {
                        for(int z = start_z; z < start_z + CHUNK_SIZE; z++) {
                                if(!solid_array_isair(blocks, x, y, z)) {
                                        if(*max_height < y) {
                                                *max_height = y;
                                        }
                                        if(chunk_block_hidden_by_water(blocks, x, y, z, separate_water_surface))
                                                continue;
                                        if(chunk_cell_hidden(x, y, z))
                                                continue;

                                        unsigned int col = libvxl_copy_chunk_get_color(blocks, x, z, map_size_y - 1 - y);
                                        int r = blue(col) * baked_sunlight;
                                        int g = green(col) * baked_sunlight;
                                        int b = red(col) * baked_sunlight;
                                        const struct glowing_block_sample* glow
                                                = glow_count > 0
                                                        ? chunk_glow_at(glows, glow_count, x, y, z)
                                                        : NULL;

                                        if(y == map_size_y - 1 || solid_array_isair(blocks, x, y + 1, z)) {
                                                if(checked_voxels[0][(x - start_x) + (z - start_z) * CHUNK_SIZE] == 0) {
                                                        int len_x = 1;
                                                        int len_z = 1;

                                                        for(int a = 1; a < (start_x + CHUNK_SIZE - x); a++) {
                                                                if(!solid_array_isair(blocks, x + a, y, z)
                                                                   && chunk_glow_merge_matches(blocks, glows, glow_count, x, y, z, x + a, y, z, col)
                                                                   && checked_voxels[0][(x + a - start_x) + (z - start_z) * CHUNK_SIZE] == 0
                                                                   && (y == map_size_y - 1 || solid_array_isair(blocks, x + a, y + 1, z)))
                                                                        len_x++;
                                                                else
                                                                        break;
                                                        }

                                                        for(int b = 1; b < (start_z + CHUNK_SIZE - z); b++) {
                                                                int a;
                                                                for(a = 0; a < len_x; a++) {
                                                                        if(solid_array_isair(blocks, x + a, y, z + b)
                                                                           || !chunk_glow_merge_matches(blocks, glows, glow_count, x, y, z, x + a, y, z + b, col)
                                                                           || checked_voxels[0][(x + a - start_x) + (z + b - start_z) * CHUNK_SIZE] != 0
                                                                           || !(y == map_size_y - 1 || solid_array_isair(blocks, x + a, y + 1, z + b)))
                                                                                break;
                                                                }
                                                                if(a == len_x)
                                                                        len_z++;
                                                                else
                                                                        break;
                                                        }

                                                        for(int b = 0; b < len_z; b++)
                                                                for(int a = 0; a < len_x; a++)
                                                                        checked_voxels[0][(x + a - start_x) + (z + b - start_z) * CHUNK_SIZE] = 1;

                                                        tesselator_set_color(tess, glow ? chunk_glow_vertex_color(glow, false, world_lighting) : rgba(r, g, b, 255));
                                                        tesselator_addi_simple(tess,
                                                                                                   (int16_t[]) {x, y + 1, z, x, y + 1, z + len_z, x + len_x, y + 1,
                                                                                                                                z + len_z, x + len_x, y + 1, z});
                                                }
                                        }

                                        if(y > 0 && solid_array_isair(blocks, x, y - 1, z)) {
                                                if(checked_voxels[1][(x - start_x) + (z - start_z) * CHUNK_SIZE] == 0) {
                                                        int len_x = 1;
                                                        int len_z = 1;

                                                        for(int a = 1; a < (start_x + CHUNK_SIZE - x); a++) {
                                                                if(!solid_array_isair(blocks, x + a, y, z)
                                                                   && chunk_glow_merge_matches(blocks, glows, glow_count, x, y, z, x + a, y, z, col)
                                                                   && checked_voxels[1][(x + a - start_x) + (z - start_z) * CHUNK_SIZE] == 0
                                                                   && (y > 0 && solid_array_isair(blocks, x + a, y - 1, z)))
                                                                        len_x++;
                                                                else
                                                                        break;
                                                        }

                                                        for(int b = 1; b < (start_z + CHUNK_SIZE - z); b++) {
                                                                int a;
                                                                for(a = 0; a < len_x; a++) {
                                                                        if(solid_array_isair(blocks, x + a, y, z + b)
                                                                           || !chunk_glow_merge_matches(blocks, glows, glow_count, x, y, z, x + a, y, z + b, col)
                                                                           || checked_voxels[1][(x + a - start_x) + (z + b - start_z) * CHUNK_SIZE] != 0
                                                                           || !(y > 0 && solid_array_isair(blocks, x + a, y - 1, z + b)))
                                                                                break;
                                                                }
                                                                if(a == len_x)
                                                                        len_z++;
                                                                else
                                                                        break;
                                                        }

                                                        for(int b = 0; b < len_z; b++)
                                                                for(int a = 0; a < len_x; a++)
                                                                        checked_voxels[1][(x + a - start_x) + (z + b - start_z) * CHUNK_SIZE] = 1;

                                                        tesselator_set_color(tess, glow ? chunk_glow_vertex_color(glow, false, world_lighting) : rgba(r * 0.5F, g * 0.5F, b * 0.5F, 255));
                                                        tesselator_addi_simple(
                                                                tess, (int16_t[]) {x, y, z, x + len_x, y, z, x + len_x, y, z + len_z, x, y, z + len_z});
                                                }
                                        }
                                }
                        }
                }
        }

        (*max_height)++;
}

//+X = 0.75
//-X = 0.75
//+Y = 1.0
//-Y = 0.5
//+Z = 0.625
//-Z = 0.875

// credit: https://0fps.net/2013/07/03/ambient-occlusion-for-minecraft-like-worlds/
// returns index into ao_curve / color LUT (1..4)
static __attribute__((always_inline)) inline int vertexAO_idx(int side1, int side2, int corner) {
        if(!side1 && !side2)
                return 1;

        return 4 - (!side1 + !side2 + !corner);
}

/* Triangulated renderers must choose the quad diagonal that best follows the
   four AO values. Always splitting vertices 0--2 produces a visible diagonal
   seam when the opposite corners have very different occlusion. A cyclic
   rotation preserves winding and switches the generated triangles to 1--3;
   legacy GL_QUADS remains geometrically identical. */
static void chunk_add_ao_face(struct tesselator* tess, int16_t coords[12],
                              const uint32_t clut[5], const float ao_curve[5], int ao[4]) {
        uint32_t colors[4] = {clut[ao[0]], clut[ao[1]], clut[ao[2]], clut[ao[3]]};
        if(ao_curve[ao[0]] + ao_curve[ao[2]] > ao_curve[ao[1]] + ao_curve[ao[3]]) {
                int16_t rotated_coords[12];
                uint32_t rotated_colors[4];
                for(int i = 0; i < 4; i++) {
                        int source = (i + 1) & 3;
                        memcpy(rotated_coords + i * 3, coords + source * 3, sizeof(int16_t) * 3);
                        rotated_colors[i] = colors[source];
                }
                tesselator_addi(tess, rotated_coords, rotated_colors, NULL);
        } else {
                tesselator_addi(tess, coords, colors, NULL);
        }
}

static void chunk_generate_naive_snap(struct libvxl_chunk_copy* blocks, struct tesselator* tess, int* max_height,
                                      int ao, const struct chunk_render_snapshot* snap) {
        *max_height = 0;
        bool separate_water_surface = snap->separate_water;
        const bool world_lighting = snap->world_lighting;
        /* Zero is a valid user setting and means no AO darkening. The old
           fallback silently treated 0 as 1, making the slider's minimum lie. */
        struct glowing_block_sample glows[CHUNK_GLOWING_MAX];
        int glow_count = chunk_glow_snapshot(blocks, glows);
        float ao_mult = fmaxf(snap->ao_multiplier, 0.0F);
        float ao_curve[5];
        ao_curve[1] = powf(0.25F, ao_mult);
        ao_curve[2] = powf(0.50F, ao_mult);
        ao_curve[3] = powf(0.75F, ao_mult);
        ao_curve[4] = 1.0F;

        /* Snapshot this decision so a settings change cannot unbalance the
           map lock while a worker is midway through a chunk. */
        /* Legacy terrain has baked vertex lighting; programmable terrain
           applies the sun percentage per frame in its shader instead. */
        float sun = snap->sun_scale;
        float baked_sunlight = world_lighting ? 1.0F : sun;
        bool baked_shadows = snap->baked_shadows && sun > 0.0F;
        float baked_shadow_intensity = snap->shadow_intensity * sun;

        /* NOTE: deliberately do NOT hold map_read_lock() here. blocks is a
           local snapshot taken under the map lock earlier (map_copy_blocks),
           and map_sun_shadow() self-locks when it reads the live map. Taking
           the rwlock here would self-deadlock because map_sun_shadow() is
           non-recursive. */
        for(size_t k = 0; k < blocks->blocks_sorted_count; k++) {
                struct libvxl_block* blk = blocks->blocks_sorted + k;

                int x = key_getx(blk->position);
                int y = map_size_y - 1 - key_getz(blk->position);
                int z = key_gety(blk->position);

                *max_height = max(*max_height, y);
                if(chunk_block_hidden_by_water(blocks, x, y, z, separate_water_surface))
                        continue;
                if(chunk_cell_hidden(x, y, z))
                        continue;

                uint32_t col = blk->color;
                int r = blue(col);
                int g = green(col);
                int b = red(col);
                const struct glowing_block_sample* glow
                        = glow_count > 0 ? chunk_glow_at(glows, glow_count, x, y, z) : NULL;

                float shade = solid_sunblock(blocks, x, y, z) * baked_sunlight;
                if(baked_shadows) {
                        float dir_shade = map_sun_shadow(x, y, z, 32);
                        float sf = (1.0F - baked_shadow_intensity) + baked_shadow_intensity * dir_shade;
                        shade *= sf;
                }
                r *= shade;
                g *= shade;
                b *= shade;

                if(ao) {
                        // wrap x/z once per block instead of per neighbor lookup
                        uint32_t X[3] = {(uint32_t)(x - 1 + map_size_x) % map_size_x, (uint32_t)x % map_size_x,
                                                         (uint32_t)(x + 1) % map_size_x};
                        uint32_t Z[3] = {(uint32_t)(z - 1 + map_size_z) % map_size_z, (uint32_t)z % map_size_z,
                                                         (uint32_t)(z + 1) % map_size_z};

                        // sample the full 3x3x3 air neighborhood exactly once
                        // (replaces up to ~54 redundant lookups, each with modulo, in the old code)
                        int n[3][3][3];
                        for(int dy = 0; dy < 3; dy++) {
                                int yy = y + dy - 1;
                                if(yy < 0) {
                                        for(int dx = 0; dx < 3; dx++)
                                                for(int dz = 0; dz < 3; dz++)
                                                        n[dx][dy][dz] = 0;
                                } else if(yy >= map_size_y) {
                                        for(int dx = 0; dx < 3; dx++)
                                                for(int dz = 0; dz < 3; dz++)
                                                        n[dx][dy][dz] = 1;
                                } else {
                                        int wy = map_size_y - 1 - yy;
                                        for(int dx = 0; dx < 3; dx++)
                                                for(int dz = 0; dz < 3; dz++)
                                                        n[dx][dy][dz] = !libvxl_copy_chunk_is_solid(blocks, X[dx], Z[dz], wy) ||
                                                                                                chunk_cell_hidden((int)X[dx], yy, (int)Z[dz]);
                                }
                        }

                        // per-face color LUT: 4 packed colors per face instead of
                        // 3 float multiplies + rgba pack per vertex
                        uint32_t clut[5];
#define BUILD_CLUT(f)                                                                                                  \
        do {                                                                                                               \
                float fr = r * (f), fg = g * (f), fb = b * (f);                                                                \
                clut[1] = rgba(fr * ao_curve[1], fg * ao_curve[1], fb * ao_curve[1], 255);                                     \
                clut[2] = rgba(fr * ao_curve[2], fg * ao_curve[2], fb * ao_curve[2], 255);                                     \
                clut[3] = rgba(fr * ao_curve[3], fg * ao_curve[3], fb * ao_curve[3], 255);                                     \
                clut[4] = rgba(fr * ao_curve[4], fg * ao_curve[4], fb * ao_curve[4], 255);                                     \
                /* A glowing block is the light: every corner goes flat and unshaded. */                                        \
                if(glow) {                                                                                                     \
                        uint32_t emissive = chunk_glow_vertex_color(glow, false, world_lighting);                                              \
                        clut[1] = clut[2] = clut[3] = clut[4] = emissive;                                                      \
                }                                                                                                              \
        } while(0)

                        if(n[1][1][0]) { // -Z
                                BUILD_CLUT(0.875F);
                                chunk_add_ao_face(tess,
                                                  (int16_t[]) {x, y, z, x, y + 1, z,
                                                               x + 1, y + 1, z, x + 1, y, z},
                                                  clut, ao_curve,
                                                  (int[]) {
                                                          vertexAO_idx(n[0][1][0], n[1][0][0], n[0][0][0]),
                                                          vertexAO_idx(n[0][1][0], n[1][2][0], n[0][2][0]),
                                                          vertexAO_idx(n[2][1][0], n[1][2][0], n[2][2][0]),
                                                          vertexAO_idx(n[2][1][0], n[1][0][0], n[2][0][0]),
                                                  });
                        }

                        if(n[1][1][2]) { // +Z
                                BUILD_CLUT(0.625F);
                                chunk_add_ao_face(tess,
                                                  (int16_t[]) {x, y, z + 1, x + 1, y, z + 1,
                                                               x + 1, y + 1, z + 1, x, y + 1, z + 1},
                                                  clut, ao_curve,
                                                  (int[]) {
                                                          vertexAO_idx(n[0][1][2], n[1][0][2], n[0][0][2]),
                                                          vertexAO_idx(n[2][1][2], n[1][0][2], n[2][0][2]),
                                                          vertexAO_idx(n[2][1][2], n[1][2][2], n[2][2][2]),
                                                          vertexAO_idx(n[0][1][2], n[1][2][2], n[0][2][2]),
                                                  });
                        }

                        if(n[0][1][1]) { // -X
                                BUILD_CLUT(0.75F);
                                chunk_add_ao_face(tess,
                                                  (int16_t[]) {x, y, z, x, y, z + 1,
                                                               x, y + 1, z + 1, x, y + 1, z},
                                                  clut, ao_curve,
                                                  (int[]) {
                                                          vertexAO_idx(n[0][0][1], n[0][1][0], n[0][0][0]),
                                                          vertexAO_idx(n[0][0][1], n[0][1][2], n[0][0][2]),
                                                          vertexAO_idx(n[0][2][1], n[0][1][2], n[0][2][2]),
                                                          vertexAO_idx(n[0][2][1], n[0][1][0], n[0][2][0]),
                                                  });
                        }

                        if(n[2][1][1]) { // +X
                                BUILD_CLUT(0.75F);
                                chunk_add_ao_face(tess,
                                                  (int16_t[]) {x + 1, y, z, x + 1, y + 1, z,
                                                               x + 1, y + 1, z + 1, x + 1, y, z + 1},
                                                  clut, ao_curve,
                                                  (int[]) {
                                                          vertexAO_idx(n[2][0][1], n[2][1][0], n[2][0][0]),
                                                          vertexAO_idx(n[2][2][1], n[2][1][0], n[2][2][0]),
                                                          vertexAO_idx(n[2][2][1], n[2][1][2], n[2][2][2]),
                                                          vertexAO_idx(n[2][0][1], n[2][1][2], n[2][0][2]),
                                                  });
                        }

                        if(n[1][2][1]) { // +Y (n handles y == map_size_y - 1 as air)
                                BUILD_CLUT(1.0F);
                                chunk_add_ao_face(tess,
                                                  (int16_t[]) {x, y + 1, z, x, y + 1, z + 1,
                                                               x + 1, y + 1, z + 1, x + 1, y + 1, z},
                                                  clut, ao_curve,
                                                  (int[]) {
                                                          vertexAO_idx(n[0][2][1], n[1][2][0], n[0][2][0]),
                                                          vertexAO_idx(n[0][2][1], n[1][2][2], n[0][2][2]),
                                                          vertexAO_idx(n[2][2][1], n[1][2][2], n[2][2][2]),
                                                          vertexAO_idx(n[2][2][1], n[1][2][0], n[2][2][0]),
                                                  });
                        }

                        if(y > 0 && n[1][0][1]) { // -Y
                                BUILD_CLUT(0.5F);
                                chunk_add_ao_face(tess,
                                                  (int16_t[]) {x, y, z, x + 1, y, z,
                                                               x + 1, y, z + 1, x, y, z + 1},
                                                  clut, ao_curve,
                                                  (int[]) {
                                                          vertexAO_idx(n[0][0][1], n[1][0][0], n[0][0][0]),
                                                          vertexAO_idx(n[2][0][1], n[1][0][0], n[2][0][0]),
                                                          vertexAO_idx(n[2][0][1], n[1][0][2], n[2][0][2]),
                                                          vertexAO_idx(n[0][0][1], n[1][0][2], n[0][0][2]),
                                                  });
                        }
#undef BUILD_CLUT
                } else {
                        if(solid_array_isair(blocks, x, y, z - 1)) {
                                tesselator_set_color(tess, glow ? chunk_glow_vertex_color(glow, false, world_lighting) : rgba(r * 0.875F, g * 0.875F, b * 0.875F, 255));
                                tesselator_addi_cube_face(tess, CUBE_FACE_Z_N, x, y, z);
                        }

                        if(solid_array_isair(blocks, x, y, z + 1)) {
                                tesselator_set_color(tess, glow ? chunk_glow_vertex_color(glow, false, world_lighting) : rgba(r * 0.625F, g * 0.625F, b * 0.625F, 255));
                                tesselator_addi_cube_face(tess, CUBE_FACE_Z_P, x, y, z);
                        }

                        if(solid_array_isair(blocks, x - 1, y, z)) {
                                tesselator_set_color(tess, glow ? chunk_glow_vertex_color(glow, false, world_lighting) : rgba(r * 0.75F, g * 0.75F, b * 0.75F, 255));
                                tesselator_addi_cube_face(tess, CUBE_FACE_X_N, x, y, z);
                        }

                        if(solid_array_isair(blocks, x + 1, y, z)) {
                                tesselator_set_color(tess, glow ? chunk_glow_vertex_color(glow, false, world_lighting) : rgba(r * 0.75F, g * 0.75F, b * 0.75F, 255));
                                tesselator_addi_cube_face(tess, CUBE_FACE_X_P, x, y, z);
                        }

                        if(y == map_size_y - 1 || solid_array_isair(blocks, x, y + 1, z)) {
                                tesselator_set_color(tess, glow ? chunk_glow_vertex_color(glow, false, world_lighting) : rgba(r, g, b, 255));
                                tesselator_addi_cube_face(tess, CUBE_FACE_Y_P, x, y, z);
                        }

                        if(y > 0 && solid_array_isair(blocks, x, y - 1, z)) {
                                tesselator_set_color(tess, glow ? chunk_glow_vertex_color(glow, false, world_lighting) : rgba(r * 0.5F, g * 0.5F, b * 0.5F, 255));
                                tesselator_addi_cube_face(tess, CUBE_FACE_Y_N, x, y, z);
                        }
                }
        }

        /* max_height bounds vertex positions, not block indices: the highest
           block's top face is at y + 1. Match the greedy/textured meshers. */
        (*max_height)++;
}

static void emit_textured_face(struct tesselator* tess, enum tesselator_cube_face face,
                                int16_t x, int16_t y, int16_t z,
                                float u0, float v0, float u1, float v1) {
        switch(face) {
                case CUBE_FACE_Z_N:
                        tesselator_addi_uv(tess, (int16_t[]){x, y, z, x, y+1, z, x+1, y+1, z, x+1, y, z},
                                                           (float[]){u0, v1, u0, v0, u1, v0, u1, v1});
                        break;
                case CUBE_FACE_Z_P:
                        tesselator_addi_uv(tess, (int16_t[]){x, y, z+1, x+1, y, z+1, x+1, y+1, z+1, x, y+1, z+1},
                                                           (float[]){u0, v1, u1, v1, u1, v0, u0, v0});
                        break;
                case CUBE_FACE_X_N:
                        tesselator_addi_uv(tess, (int16_t[]){x, y, z, x, y, z+1, x, y+1, z+1, x, y+1, z},
                                                           (float[]){u0, v1, u1, v1, u1, v0, u0, v0});
                        break;
                case CUBE_FACE_X_P:
                        tesselator_addi_uv(tess, (int16_t[]){x+1, y, z, x+1, y+1, z, x+1, y+1, z+1, x+1, y, z+1},
                                                           (float[]){u0, v1, u0, v0, u1, v0, u1, v1});
                        break;
                case CUBE_FACE_Y_P:
                        tesselator_addi_uv(tess, (int16_t[]){x, y+1, z, x, y+1, z+1, x+1, y+1, z+1, x+1, y+1, z},
                                                           (float[]){u0, v0, u0, v1, u1, v1, u1, v0});
                        break;
                case CUBE_FACE_Y_N:
                        tesselator_addi_uv(tess, (int16_t[]){x, y, z, x+1, y, z, x+1, y, z+1, x, y, z+1},
                                                           (float[]){u0, v0, u1, v0, u1, v1, u0, v1});
                        break;
        }
}

static void chunk_generate_textured_snap(struct libvxl_chunk_copy* blocks, struct tesselator* tess, int* max_height,
                                         const struct chunk_render_snapshot* snap) {
        *max_height = 0;
        bool separate_water_surface = snap->separate_water;
        const bool world_lighting = snap->world_lighting;
        struct glowing_block_sample glows[CHUNK_GLOWING_MAX];
        int glow_count = chunk_glow_snapshot(blocks, glows);

        /* Legacy terrain has baked vertex lighting; programmable terrain
           applies the sun percentage per frame in its shader instead. */
        float sun = snap->sun_scale;
        float baked_sunlight = world_lighting ? 1.0F : sun;
        bool baked_shadows = snap->baked_shadows && sun > 0.0F;
        float baked_shadow_intensity = snap->shadow_intensity * sun;

        /* NOTE: deliberately do NOT hold map_read_lock() here. blocks is a
           local snapshot taken under the map lock earlier (map_copy_blocks),
           and map_sun_shadow() self-locks when it reads the live map. Taking
           the rwlock here would self-deadlock because map_sun_shadow() is
           non-recursive. */

        for(size_t k = 0; k < blocks->blocks_sorted_count; k++) {
                struct libvxl_block* blk = blocks->blocks_sorted + k;

                int x = key_getx(blk->position);
                int y = map_size_y - 1 - key_getz(blk->position);
                int z = key_gety(blk->position);

                *max_height = max(*max_height, y);
                if(chunk_block_hidden_by_water(blocks, x, y, z, separate_water_surface))
                        continue;
                if(chunk_cell_hidden(x, y, z))
                        continue;

                uint32_t col = blk->color;
                int br = blue(col);
                int bg = green(col);
                int bb = red(col);
                const struct glowing_block_sample* glow
                        = glow_count > 0 ? chunk_glow_at(glows, glow_count, x, y, z) : NULL;

                float shade;
                {
                        shade = solid_sunblock(blocks, x, y, z) * baked_sunlight;
                        if(baked_shadows) {
                                float dir_shade = map_sun_shadow(x, y, z, 32);
                                float sf = (1.0F - baked_shadow_intensity) + baked_shadow_intensity * dir_shade;
                                shade *= sf;
                        }
                }

                if(texture_blocks_custom_loaded) {
                        /* Custom textures: choose the tile whose average colour is
                           closest to the block's colour, then shade it with a
                           grayscale brightness so the texture's own colours show
                           (lit faces bright, shadowed faces dark). */
                        int tile = texture_blocks_custom_tile(col);
                        int grid = texture_blocks_custom_grid();
                        float inv = 1.0F / (float)(grid * CUSTOM_BLOCK_TILE);
                        int ct = tile % grid;
                        int rt = tile / grid;
                        float u0 = (float)(ct * CUSTOM_BLOCK_TILE) * inv;
                        float v0 = (float)(rt * CUSTOM_BLOCK_TILE) * inv;
                        float u1 = (float)(ct * CUSTOM_BLOCK_TILE + CUSTOM_BLOCK_TILE) * inv;
                        float v1 = (float)(rt * CUSTOM_BLOCK_TILE + CUSTOM_BLOCK_TILE) * inv;

                        if(solid_array_isair(blocks, x, y, z - 1)) {
                                int lum = (int)(255.0F * shade * 0.875F);
                                tesselator_set_color(tess, glow ? chunk_glow_vertex_color(glow, true, world_lighting)
                                                        : rgba(lum, lum, lum, 255));
                                emit_textured_face(tess, CUBE_FACE_Z_N, x, y, z, u0, v0, u1, v1);
                        }

                        if(solid_array_isair(blocks, x, y, z + 1)) {
                                int lum = (int)(255.0F * shade * 0.625F);
                                tesselator_set_color(tess, glow ? chunk_glow_vertex_color(glow, true, world_lighting)
                                                        : rgba(lum, lum, lum, 255));
                                emit_textured_face(tess, CUBE_FACE_Z_P, x, y, z, u0, v0, u1, v1);
                        }

                        if(solid_array_isair(blocks, x - 1, y, z)) {
                                int lum = (int)(255.0F * shade * 0.75F);
                                tesselator_set_color(tess, glow ? chunk_glow_vertex_color(glow, true, world_lighting)
                                                        : rgba(lum, lum, lum, 255));
                                emit_textured_face(tess, CUBE_FACE_X_N, x, y, z, u0, v0, u1, v1);
                        }

                        if(solid_array_isair(blocks, x + 1, y, z)) {
                                int lum = (int)(255.0F * shade * 0.75F);
                                tesselator_set_color(tess, glow ? chunk_glow_vertex_color(glow, true, world_lighting)
                                                        : rgba(lum, lum, lum, 255));
                                emit_textured_face(tess, CUBE_FACE_X_P, x, y, z, u0, v0, u1, v1);
                        }

                        if(y == map_size_y - 1 || solid_array_isair(blocks, x, y + 1, z)) {
                                int lum = (int)(255.0F * shade * 1.0F);
                                tesselator_set_color(tess, glow ? chunk_glow_vertex_color(glow, true, world_lighting)
                                                        : rgba(lum, lum, lum, 255));
                                emit_textured_face(tess, CUBE_FACE_Y_P, x, y, z, u0, v0, u1, v1);
                        }

                        if(y > 0 && solid_array_isair(blocks, x, y - 1, z)) {
                                int lum = (int)(255.0F * shade * 0.5F);
                                tesselator_set_color(tess, glow ? chunk_glow_vertex_color(glow, true, world_lighting)
                                                        : rgba(lum, lum, lum, 255));
                                emit_textured_face(tess, CUBE_FACE_Y_N, x, y, z, u0, v0, u1, v1);
                        }
                } else {
                        int r = (int)(br * shade);
                        int g = (int)(bg * shade);
                        int b = (int)(bb * shade);

                        int tile_x = (r / 64) + ((b / 64 == 1 || b / 64 == 3) ? 4 : 0);
                        int tile_y = (g / 64) + ((b / 64 == 2 || b / 64 == 3) ? 4 : 0);
                        tile_x = min(tile_x, 7);
                        tile_y = min(tile_y, 7);
                        float u0 = tile_x / 8.0f;
                        float v0 = tile_y / 8.0f;
                        float u1 = (tile_x + 1) / 8.0f;
                        float v1 = (tile_y + 1) / 8.0f;

                        if(solid_array_isair(blocks, x, y, z - 1)) {
                                tesselator_set_color(tess, glow ? chunk_glow_vertex_color(glow, false, world_lighting) : rgba(r * 0.875F, g * 0.875F, b * 0.875F, 255));
                                emit_textured_face(tess, CUBE_FACE_Z_N, x, y, z, u0, v0, u1, v1);
                        }

                        if(solid_array_isair(blocks, x, y, z + 1)) {
                                tesselator_set_color(tess, glow ? chunk_glow_vertex_color(glow, false, world_lighting) : rgba(r * 0.625F, g * 0.625F, b * 0.625F, 255));
                                emit_textured_face(tess, CUBE_FACE_Z_P, x, y, z, u0, v0, u1, v1);
                        }

                        if(solid_array_isair(blocks, x - 1, y, z)) {
                                tesselator_set_color(tess, glow ? chunk_glow_vertex_color(glow, false, world_lighting) : rgba(r * 0.75F, g * 0.75F, b * 0.75F, 255));
                                emit_textured_face(tess, CUBE_FACE_X_N, x, y, z, u0, v0, u1, v1);
                        }

                        if(solid_array_isair(blocks, x + 1, y, z)) {
                                tesselator_set_color(tess, glow ? chunk_glow_vertex_color(glow, false, world_lighting) : rgba(r * 0.75F, g * 0.75F, b * 0.75F, 255));
                                emit_textured_face(tess, CUBE_FACE_X_P, x, y, z, u0, v0, u1, v1);
                        }

                        if(y == map_size_y - 1 || solid_array_isair(blocks, x, y + 1, z)) {
                                tesselator_set_color(tess, glow ? chunk_glow_vertex_color(glow, false, world_lighting) : rgba(r, g, b, 255));
                                emit_textured_face(tess, CUBE_FACE_Y_P, x, y, z, u0, v0, u1, v1);
                        }

                        if(y > 0 && solid_array_isair(blocks, x, y - 1, z)) {
                                tesselator_set_color(tess, glow ? chunk_glow_vertex_color(glow, false, world_lighting) : rgba(r * 0.5F, g * 0.5F, b * 0.5F, 255));
                                emit_textured_face(tess, CUBE_FACE_Y_N, x, y, z, u0, v0, u1, v1);
                        }
                }
        }

        (*max_height)++;
}

/* The public meshers: they take the world as it stands now and hand it
   to the snapshot-carrying workers of the same name. */
void chunk_generate_greedy(struct libvxl_chunk_copy* blocks, size_t start_x, size_t start_z, struct tesselator* tess,
                           int* max_height) {
        struct chunk_render_snapshot snap;
        chunk_render_snapshot_take(&snap);
        chunk_generate_greedy_snap(blocks, start_x, start_z, tess, max_height, &snap);
}

void chunk_generate_naive(struct libvxl_chunk_copy* blocks, struct tesselator* tess, int* max_height, int ao) {
        struct chunk_render_snapshot snap;
        chunk_render_snapshot_take(&snap);
        chunk_generate_naive_snap(blocks, tess, max_height, ao, &snap);
}

void chunk_generate_textured(struct libvxl_chunk_copy* blocks, struct tesselator* tess, int* max_height) {
        struct chunk_render_snapshot snap;
        chunk_render_snapshot_take(&snap);
        chunk_generate_textured_snap(blocks, tess, max_height, &snap);
}

/* A result the frame budget could not spend is stashed for the next
   frame, never dropped on the floor: a dropped result is a lost
   rebuild and a leaked tesselator. */
void chunk_update_all() {
        /* The cost estimate per quad, carried across frames. The estimate
           that deferred a chunk in one frame must still speak for it in the
           next: a frame's own estimate starts at nothing, so without this
           the very chunk that was too expensive to upload would be uploaded
           unbudgeted as the first upload of the new frame. */
        static float chunk_ms_per_quad = 0.0F;
        /* A map load queues every chunk at once. 50 ms of upload work in one
           frame guaranteed ~20 fps for the whole drain (and landed on the
           team-select screen); spreading the same uploads over more frames at
           a frame-sized budget keeps the screen responsive without changing
           what is uploaded. */
        float budget = (chunk_bulk_pending > 0) ? 0.010F : 0.006F;

        struct chunk_result_packet result;
        bool shadow_dirty = false;
        /* Bind the minimap atlas once for the whole batch instead of doing a
           bind/unbind pair per uploaded chunk (two driver round-trips each). */
        bool minimap_bound = false;
        /* Running estimate of upload cost per quad, used to defer a chunk that
           would blow the remaining budget before we spend time processing it. */
        int quads_processed = 0;
        float elapsed = 0.0F;

        while(1) {
                if(chunk_result_deferred) {
                        result = chunk_result_stash;
                        chunk_result_deferred = false;
                } else if(!channel_try_await(&chunk_result_queue, &result))
                        break;

                /* Estimate cost before starting work on this result. A single
                   large textured chunk can exceed the whole 6 ms budget alone;
                   defer it rather than stalling the frame. The same estimate
                   covers the stash: a chunk that was too big for one frame
                   would otherwise be uploaded unbudgeted on the next one. */
                {
                        const float remaining = budget - elapsed;
                        /* A result that cannot be priced is charged the whole
                           budget: an upload of unknown cost is assumed to be
                           the whole of what the frame has. */
                        const float est_seconds = (chunk_ms_per_quad > 0.0F)
                                                  ? result.tesselator.quad_count * chunk_ms_per_quad * 0.001F
                                                  : budget;
                        /* Nothing has been spent yet this frame, so the result
                           goes first and is charged: it waits for a later
                           frame only if there is a later frame to wait in. */
                        if(elapsed > 0.0F && est_seconds > remaining) {
                                chunk_result_stash = result;
                                chunk_result_deferred = true;
                                break;
                        }
                }

                float chunk_start = window_time();

                if(result.bulk && result.gen == chunk_gen && chunk_bulk_pending > 0)
                        chunk_bulk_pending--;

                if(result.gen == result.chunk->gen) {
                        if(!result.chunk->created) {
                                glx_displaylist_create(&result.chunk->display_list, true, result.tesselator.has_normal);
                                result.chunk->created = true;
                        }

                        result.chunk->max_height = result.max_height;

                        tesselator_glx(&result.tesselator, &result.chunk->display_list);
                        /* The depth map caches terrain-only geometry; rebuild it
                           after an updated chunk reaches the GPU. Deferred to
                           once per frame after the result-drain loop. */
                        shadow_dirty = true;

                        if(!minimap_bound) {
                                glBindTexture(GL_TEXTURE_2D, texture_minimap.texture_id);
                                minimap_bound = true;
                        }
                        glTexSubImage2D(GL_TEXTURE_2D, 0, result.chunk->x * CHUNK_SIZE, result.chunk->y * CHUNK_SIZE,
                                                        CHUNK_SIZE, CHUNK_SIZE, GL_RGBA, GL_UNSIGNED_BYTE, result.minimap_data);
                }

                float chunk_ms = window_time() - chunk_start;
                elapsed += chunk_ms;
                quads_processed += result.tesselator.quad_count;
                if(quads_processed > 0) {
                        /* The frame's own estimate is blended into the carried
                           one, so the next frame starts with what this one
                           learned rather than with nothing. */
                        const float frame_estimate = elapsed * 1000.0F / (float)quads_processed;
                        chunk_ms_per_quad = (chunk_ms_per_quad > 0.0F)
                                            ? (chunk_ms_per_quad * 0.75F + frame_estimate * 0.25F)
                                            : frame_estimate;
                }

                tesselator_free(&result.tesselator);
                free(result.minimap_data);

        if(elapsed > budget)
                break;
        }

        /* Invalidate the shadow map once per frame if any chunk was updated,
           not once per chunk. */
        if(shadow_dirty)
                shadow_invalidate();

        if(minimap_bound)
                glBindTexture(GL_TEXTURE_2D, 0);
}

void chunk_rebuild_all() {
        channel_clear(&chunk_work_queue);
        chunk_gen++;
        chunk_bulk_pending = CHUNKS_PER_DIM * CHUNKS_PER_DIM;

        for(int k = 0; k < CHUNKS_PER_DIM; k++)
                for(int i = 0; i < CHUNKS_PER_DIM; i++)
                        chunks[i + k * CHUNKS_PER_DIM].gen = chunk_gen;

        /* Walk each concentric perimeter once; corners belong to the rows. */
        for(int k = (CHUNKS_PER_DIM - 1) / 2; k >= 0; k--) {
                int last = CHUNKS_PER_DIM - k - 1;
                for(int y = k; y <= last; y++) {
                        for(int x = k; x <= last; x++) {
                                if(x != k && x != last && y != k && y != last) continue;
                                struct chunk* c = chunks + x + y * CHUNKS_PER_DIM;
                                struct chunk_work_packet work = {
                                        .chunk = c, .chunk_x = c->x, .chunk_y = c->y,
                                        .gen = chunk_gen, .bulk = true,
                                };
                                chunk_render_snapshot_take(&work.snapshot);
                                channel_put(&chunk_work_queue, &work);
                        }
                }
        }
}

void chunk_block_update(int x, int y, int z) {
        if(x < 0 || x >= map_size_x || x >= CHUNKS_PER_DIM * CHUNK_SIZE ||
           y < 0 || y >= map_size_y || z < 0 || z >= map_size_z || z >= CHUNKS_PER_DIM * CHUNK_SIZE)
                return;
        struct chunk* c = chunks + (x / CHUNK_SIZE) + (z / CHUNK_SIZE) * CHUNKS_PER_DIM;

        chunk_lock_lock(&chunk_block_queue_lock);
        ht_insert(&chunk_block_queue, &c,
                          &(struct chunk_work_packet) {
                                  .chunk = c,
                                  .chunk_x = c->x,
                                  .chunk_y = c->y,
                          });
        chunk_lock_unlock(&chunk_block_queue_lock);
}

#define CHUNK_QUEUE_MAX_PENDING 64

struct chunk_queue_ctx {
        struct chunk_work_packet* items;
        int* count;
        int cap;
};

static bool take_chunk_update(void* key, void* value, void* user) {
        struct chunk_queue_ctx* ctx = (struct chunk_queue_ctx*)user;
        if(*ctx->count >= ctx->cap)
                return false; /* Leave this entry pending for the next frame. */
        ctx->items[*ctx->count] = *(struct chunk_work_packet*)value;
        (*ctx->count)++;
        return true;
}

void chunk_queue_blocks() {
        /* Snapshot pending chunk rebuilds under the spinlock, then enqueue
           outside it: channel_put() can take the channel mutex and grow the
           queue (realloc/memmove), which must not happen while holding a
           spinlock (deadlock / priority-inversion risk on single-core). */
        struct chunk_work_packet pending[CHUNK_QUEUE_MAX_PENDING];
        int count = 0;
        struct chunk_queue_ctx ctx = { pending, &count, CHUNK_QUEUE_MAX_PENDING };

        chunk_lock_lock(&chunk_block_queue_lock);
        ht_iterate_remove(&chunk_block_queue, &ctx, take_chunk_update);
        chunk_lock_unlock(&chunk_block_queue_lock);

        for(int k = 0; k < count; k++) {
                pending[k].gen = chunk_gen;
                pending[k].bulk = false;
                chunk_render_snapshot_take(&pending[k].snapshot);
                channel_put(&chunk_work_queue, &pending[k]);
        }
}
