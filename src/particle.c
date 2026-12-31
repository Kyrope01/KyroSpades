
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
#include <string.h>
#include <math.h>

#include "common.h"
#include "window.h"
#include "camera.h"
#include "map.h"
#include "water.h"
#include "matrix.h"
#include "particle.h"
#include "model.h"
#include "weapon.h"
#include "config.h"
#include "glx.h"
#include "tesselator.h"
#include "entitysystem.h"
#include "player.h"
#include "texture.h"
#include "lighting.h"

struct entity_system particles;
struct tesselator particle_tesselator;
struct tesselator rain_tesselator[3];
static struct tesselator anim_tesselator; // animated block-debris sprites ("Particle animations")

/* Sprite sheet animation settings.  The sheet is a grid of equally sized
   frames read left-to-right, top-to-bottom.  A square sheet is treated as an
   8x8 grid (64 frames, the supplied tumbling-cube sheet); a wide or tall sheet
   is treated as a single row/column strip of square frames. */
#define PARTICLE_ANIM_GRID 8
#define PARTICLE_ANIM_FPS 24.0F

static float rain_timer = 0.0F;
static float snow_timer = 0.0F;
static float puddle_timer = 0.0F;

/* Upper bound on simultaneously live snow flakes. Snow is the only emitter
   with an unbounded rate and a multi-second lifetime. */
#define PARTICLE_SNOW_MAX 12000
#define PARTICLE_PUDDLE_MAX 900

int particle_stats_count = 0;
int particle_stats_total_created = 0;
int particle_stats_vertices = 0;

void particle_deinit(void) {
	entitysys_destroy(&particles);
	tesselator_free(&particle_tesselator);
	for(int i = 0; i < 3; i++) tesselator_free(&rain_tesselator[i]);
	tesselator_free(&anim_tesselator);
}

void particle_init() {
        entitysys_create(&particles, sizeof(struct Particle), 256);
        tesselator_create(&particle_tesselator, VERTEX_FLOAT, 0, 0);
        for(int i = 0; i < 3; i++)
                tesselator_create(&rain_tesselator[i], VERTEX_FLOAT, 0, 1);
        tesselator_create(&anim_tesselator, VERTEX_FLOAT, 0, 1);
}

static void particle_anim_layout(int* cols, int* rows) {
        int w = texture_particle_anim.width;
        int h = texture_particle_anim.height;
        if(w <= 0 || h <= 0 || w == h) {
                *cols = PARTICLE_ANIM_GRID;
                *rows = PARTICLE_ANIM_GRID;
        } else if(w > h) {
                *cols = max(1, (w + h / 2) / h);
                *rows = 1;
        } else {
                *cols = 1;
                *rows = max(1, (h + w / 2) / w);
        }
}

struct particle_update_ctx {
        float dt;
        float now; // window_time() hoisted: one call per frame, not per particle
};

static bool particle_update_single(void* obj, void* user) {
        struct Particle* p = (struct Particle*)obj;
        struct particle_update_ctx* ctx = (struct particle_update_ctx*)user;
        float dt = ctx->dt;

        // Rain puddle (type 246): flat on the ground, slowly evaporates.
        if(p->type == 246) {
                p->lifetime -= dt;
                return p->lifetime <= 0.0F;
        }

        // Rain (type 253) - Mineclonia-style: gravity, lifetime
        if(p->type == 253) {
                p->lifetime -= dt;
                if(p->lifetime <= 0.0F)
                        return true;

                // Mineclonia gravity: -0.8 m/s² on top of initial velocity
                p->vy += -0.8F * dt;

                float movement_y = p->vy * dt;

                // Cached ground check (same optimization as before)
                if(p->vx == 0.0F && p->vz == 0.0F) {
                        if(p->y + movement_y <= p->ground_y)
                                return true; // rain dies on impact
                        p->y += movement_y;
                        return false;
                }

                float movement_x = p->vx * dt;
                float movement_z = p->vz * dt;

                if(movement_x != 0.0F && !map_isair(p->x + movement_x, p->y, p->z))
                        return true;
                if(movement_y != 0.0F && !map_isair(p->x + movement_x, p->y + movement_y, p->z))
                        return true;
                if(movement_z != 0.0F && !map_isair(p->x + movement_x, p->y + movement_y, p->z + movement_z))
                        return true;

                p->x += movement_x;
                p->y += movement_y;
                p->z += movement_z;
                return false;
        }

        // Determine fade time based on particle type (snow lingers, a
        // trail knot outlives the session, a muzzle flash is 0.2 s,
        // the rocket's wake thins in 0.8 s)
        float fade_time = (p->type == 254) ? 16.0F : (p->type == 252) ? 6.0F
            : (p->type == 251) ? 1.0e9F : (p->type == 250) ? 0.2F
            : (p->type == 249) ? 0.8F : 2.6F;
        float size = p->size * (1.0F - ((ctx->now - p->fade) / fade_time));

        if(size < 0.01F) {
                return true;
        } else {
                // Extension smoke (types 252/251): no gravity, no block
                // hits - the server owns the shape. A puff (252) rises
                // slowly; a trail crumb (251) sits still on its point;
                // the rocket's wake (249) drifts its own seed and thins.
                if(p->type == 252 || p->type == 251 || p->type == 250 || p->type == 249) {
                        if(p->type == 252) {
                                p->vy += 0.6F * dt;
                                if(p->vy > 0.8F)
                                        p->vy = 0.8F;
                                p->x += p->vx * dt;
                                p->y += p->vy * dt;
                                p->z += p->vz * dt;
                        }
                        if(p->type == 249) {
                                p->x += p->vx * dt;
                                p->y += p->vy * dt;
                                p->z += p->vz * dt;
                        }
                        return false;
                }
                float acc_y = -32.0F * dt;

                // Apply gravity to all particles
                p->vy += acc_y;

                // Cap snow particle velocity to prevent accelerating too fast
                if(p->type == 254) {
                        if(p->vy < -6.0F) p->vy = -6.0F;
                }

                float movement_x = p->vx * dt;
                float movement_y = p->vy * dt;
                float movement_z = p->vz * dt;
                bool on_ground = false;

                // Snow (type 254) - cached ground check
                if(p->type == 254 && p->vx == 0.0F && p->vz == 0.0F) {
                        if(p->y + movement_y <= p->ground_y) {
                                p->y = p->ground_y;
                                p->vy = 0.0F;
                                /* Fade from the landing, so a flake that spent
                                   several seconds falling still gets its full
                                   settle time on the ground. */
                                p->fade = ctx->now;
                                return false;
                        }
                        p->y += movement_y;
                        return false;
                }

                // general path (debris, casings, deflected snow)
                if(movement_x != 0.0F && !map_isair(p->x + movement_x, p->y, p->z)) {
                        movement_x = 0.0F;
                        if(p->type == 254) { p->vx = 0.0F; } else { p->vx = -p->vx * 0.6F; }
                        on_ground = true;
                }
                if(movement_y != 0.0F && !map_isair(p->x + movement_x, p->y + movement_y, p->z)) {
                        movement_y = 0.0F;
                        if(p->type == 254) { p->vy = 0.0F; } else { p->vy = -p->vy * 0.6F; }
                        on_ground = true;
                }
                if(movement_z != 0.0F && !map_isair(p->x + movement_x, p->y + movement_y, p->z + movement_z)) {
                        movement_z = 0.0F;
                        if(p->type == 254) { p->vz = 0.0F; } else { p->vz = -p->vz * 0.6F; }
                        on_ground = true;
                }

                float pow1_tys = 0.999991F + (2.55114F * dt - 2.30093F) * dt;
                float pow4_tys = 1.0F + (0.413432 * dt - 0.916185F) * dt;

                // air and ground friction
                if(on_ground) {
                        p->vx *= pow1_tys;
                        p->vy *= pow1_tys;
                        p->vz *= pow1_tys;

                        if(fabsf(p->vx) < 0.1F)
                                p->vx = 0.0F;
                        if(fabsf(p->vy) < 0.1F)
                                p->vy = 0.0F;
                        if(fabsf(p->vz) < 0.1F)
                                p->vz = 0.0F;
                } else {
                        p->vx *= pow4_tys;
                        p->vy *= pow4_tys;
                        p->vz *= pow4_tys;
                }

                p->x += movement_x;
                p->y += movement_y;
                p->z += movement_z;

                return false;
        }
}

void particle_update(float dt) {
        struct particle_update_ctx ctx = {.dt = dt, .now = window_time()};
        entitysys_iterate(&particles, &ctx, particle_update_single);
        particle_stats_count = particles.count;
}

struct particle_render_ctx {
        struct tesselator* tess;
        struct tesselator* anim_tess; // NULL when animations are off / texture missing
        int anim_cols, anim_rows;
        struct tesselator* rain_tess[3];
        float now;   // window_time() hoisted: one call per frame
        float rd_sq; // render distance squared, precomputed
};


/* Particles and weather billboards are unlit geometry: darken them by the
   light where they are. Without this snow, rain and debris keep daylight
   colours in a night map, and a flashlight beam cannot pick them out. */
static unsigned int particle_lit_color(unsigned int color, float x, float y, float z) {
        float light = lighting_particle_light(x, y, z);
        if(!(light > 0.0F))
                light = 0.0F;
        if(light > 1.5F)
                light = 1.5F;
        int r = (int)((float)((color >> 0) & 0xFF) * light);
        int g = (int)((float)((color >> 8) & 0xFF) * light);
        int b = (int)((float)((color >> 16) & 0xFF) * light);
        if(r > 255) r = 255;
        if(g > 255) g = 255;
        if(b > 255) b = 255;
        return (color & 0xFF000000u) | ((unsigned int)b << 16) | ((unsigned int)g << 8)
                | (unsigned int)r;
}

static bool particle_render_single(void* obj, void* user) {
        struct Particle* p = (struct Particle*)obj;
        struct particle_render_ctx* ctx = (struct particle_render_ctx*)user;
        struct tesselator* tess = ctx->tess;

        if(distance2D(camera_x, camera_z, p->x, p->z) > ctx->rd_sq)
                return false;

        // Rain puddle (type 246): a cluster of small normal particles that
        // sit together on the ground and fade out.  They use the same
        // billboard / 3D particle shapes as the rest of the weather effects.
        if(p->type == 246) {
                float life_fade = fminf(1.0F, p->lifetime / 1.2F);
                if(life_fade <= 0.01F)
                        return false;
                float half = p->size * 0.5F * life_fade;
                tesselator_set_color(tess, particle_lit_color(p->color, p->x, p->y, p->z));
                if(settings.rain_snow_3d) {
                        particle_stats_vertices += 24;
                        tesselator_addf_cube_face(tess, CUBE_FACE_X_N, p->x - half, p->y - half, p->z - half, half * 2.0F);
                        tesselator_addf_cube_face(tess, CUBE_FACE_X_P, p->x - half, p->y - half, p->z - half, half * 2.0F);
                        tesselator_addf_cube_face(tess, CUBE_FACE_Y_N, p->x - half, p->y - half, p->z - half, half * 2.0F);
                        tesselator_addf_cube_face(tess, CUBE_FACE_Y_P, p->x - half, p->y - half, p->z - half, half * 2.0F);
                        tesselator_addf_cube_face(tess, CUBE_FACE_Z_N, p->x - half, p->y - half, p->z - half, half * 2.0F);
                        tesselator_addf_cube_face(tess, CUBE_FACE_Z_P, p->x - half, p->y - half, p->z - half, half * 2.0F);
                } else {
                        /* Camera-facing small billboard like a normal weather particle. */
                        float dx = camera_x - p->x;
                        float dz = camera_z - p->z;
                        float len = sqrtf(dx * dx + dz * dz);
                        if(len < 0.0001F) {
                                dx = 1.0F;
                                dz = 0.0F;
                        } else {
                                dx /= len;
                                dz /= len;
                        }
                        float rx = -dz * half;
                        float rz = dx * half;
                        float coords[12] = {
                                p->x - rx, p->y - half, p->z - rz,
                                p->x - rx, p->y + half, p->z - rz,
                                p->x + rx, p->y + half, p->z + rz,
                                p->x + rx, p->y - half, p->z + rz,
                        };
                        tesselator_addf_simple(tess, coords);
                        particle_stats_vertices += 4;
                }
                return false;
        }

        // Rain (type 253) - Mineclonia-style vertical billboard textured with raindrop PNGs.
        // Mineclonia's psdef has vertical=true, meaning each particle is a quad that stays
        // vertical (Y-up) but rotates around Y to face the camera. We compute the camera
        // direction in the XZ plane and orient the quad accordingly, so raindrops are
        // always visible as front-facing streaks regardless of camera angle.
        if(p->type == 253) {
                // Size: thin vertical streak matching Mineclonia's raindrop aspect ratio
                float w = p->size * 0.3F;       // half-width  (thin)
                float h = p->size * 2.0F;       // half-height (tall streak)

                int tex_idx = p->texture_id;
                if(tex_idx < 0 || tex_idx > 2)
                        tex_idx = 0;
                struct tesselator* rtess = ctx->rain_tess[tex_idx];

                // Camera-facing direction in XZ plane (particle → camera)
                float dx = camera_x - p->x;
                float dz = camera_z - p->z;
                float len = sqrtf(dx * dx + dz * dz);
                if(len < 0.0001F) {
                        dx = 1.0F;
                        dz = 0.0F;
                } else {
                        dx /= len;
                        dz /= len;
                }
                // "right" vector = perpendicular to view dir in XZ plane = (-dz, 0, dx)
                float rx = -dz * w;
                float rz = dx * w;

                // Vertical billboard quad — 4 corners, CCW from camera, full UV (0,0)→(1,1)
                float coords[12] = {
                        p->x - rx, p->y - h, p->z - rz, // bottom-left
                        p->x + rx, p->y - h, p->z + rz, // bottom-right
                        p->x + rx, p->y + h, p->z + rz, // top-right
                        p->x - rx, p->y + h, p->z - rz, // top-left
                };
                float uvs[8] = {0.0F, 0.0F, 1.0F, 0.0F, 1.0F, 1.0F, 0.0F, 1.0F};

                tesselator_set_color(rtess, particle_lit_color(p->color, p->x, p->y, p->z));
                tesselator_addf_uv(rtess, coords, uvs);
                particle_stats_vertices += 4;
                return false;
        }

        // Determine fade time based on particle type (snow lingers, a
        // trail knot outlives the session, a muzzle flash is 0.2 s,
        // the rocket's wake thins in 0.8 s)
        float fade_time = (p->type == 254) ? 16.0F : (p->type == 252) ? 6.0F
            : (p->type == 251) ? 1.0e9F : (p->type == 250) ? 0.2F
            : (p->type == 249) ? 0.8F : 2.6F;
        float size = p->size / 2.0F * (1.0F - ((ctx->now - p->fade) / fade_time));

        if(size < 0.01F)
                return false;

        /* A muzzle flash is a light of its own; every other particle follows
           the light where it is. */
        tesselator_set_color(tess, p->type == 250 ? p->color
                               : particle_lit_color(p->color, p->x, p->y, p->z));

        // The trail's knot (type 251): a small cube straddling its point,
        // the way XRSpades' Breadcrumb model stands on the ground face.
        // It never fades on its own: the trail's redraw takes it.
        if(p->type == 251) {
                particle_stats_vertices += 24;
                tesselator_addf_cube_face(tess, CUBE_FACE_X_N, p->x - size, p->y - size, p->z - size, size * 2.0F);
                tesselator_addf_cube_face(tess, CUBE_FACE_X_P, p->x - size, p->y - size, p->z - size, size * 2.0F);
                tesselator_addf_cube_face(tess, CUBE_FACE_Y_N, p->x - size, p->y - size, p->z - size, size * 2.0F);
                tesselator_addf_cube_face(tess, CUBE_FACE_Y_P, p->x - size, p->y - size, p->z - size, size * 2.0F);
                tesselator_addf_cube_face(tess, CUBE_FACE_Z_N, p->x - size, p->y - size, p->z - size, size * 2.0F);
                tesselator_addf_cube_face(tess, CUBE_FACE_Z_P, p->x - size, p->y - size, p->z - size, size * 2.0F);
                return false;
        }

        // Extension smoke puffs, the muzzle flash and the rocket's wake
        // (types 252/250/249): one camera-facing square, no texture, no
        // alpha - the puff thins as its fade eats its size.
        if(p->type == 252 || p->type == 250 || p->type == 249) {
                float dx = camera_x - p->x;
                float dz = camera_z - p->z;
                float len = sqrtf(dx * dx + dz * dz);
                if(len < 0.0001F) {
                        dx = 1.0F;
                        dz = 0.0F;
                } else {
                        dx /= len;
                        dz /= len;
                }
                float rx = -dz * size;
                float rz = dx * size;
                /* The generic tesselator draws with back face culling on, so
                   the quad's winding must face the camera: bottom-left,
                   top-left, top-right, bottom-right gives a front normal
                   of (dx, 0, dz), the way the camera looks from. */
                float coords[12] = {
                        p->x - rx, p->y - size, p->z - rz,
                        p->x - rx, p->y + size, p->z - rz,
                        p->x + rx, p->y + size, p->z + rz,
                        p->x + rx, p->y - size, p->z + rz,
                };
                tesselator_addf_simple(tess, coords);
                particle_stats_vertices += 4;
                return false;
        }

        if(p->type == 255 && p->block && ctx->anim_tess) {
                // Animated block debris: camera-facing sprite playing the sprite
                // sheet, tinted with the block colour.  Sprite is drawn larger than
                // the cube it replaces because the frames have transparent padding.
                float half = size * 1.6F;

                float fx = camera_x - p->x, fy = camera_y - p->y, fz = camera_z - p->z;
                float flen = sqrtf(fx * fx + fy * fy + fz * fz);
                if(flen < 0.0001F)
                        return false;
                fx /= flen;
                fy /= flen;
                fz /= flen;

                // right = forward x worldUp(0,1,0) ; fallback when looking straight up/down
                float rx = -fz, ry = 0.0F, rz = fx;
                float rlen = sqrtf(rx * rx + rz * rz);
                if(rlen < 0.0001F) {
                        rx = 1.0F;
                        rz = 0.0F;
                } else {
                        rx /= rlen;
                        rz /= rlen;
                }
                // up = right x forward
                float ux = ry * fz - rz * fy;
                float uy = rz * fx - rx * fz;
                float uz = rx * fy - ry * fx;

                rx *= half; ry *= half; rz *= half;
                ux *= half; uy *= half; uz *= half;

                int frames = ctx->anim_cols * ctx->anim_rows;
                int frame = (int)((ctx->now - p->fade) * PARTICLE_ANIM_FPS + p->anim_phase);
                frame = ((frame % frames) + frames) % frames;
                float fw = 1.0F / ctx->anim_cols, fh = 1.0F / ctx->anim_rows;
                float u0 = (frame % ctx->anim_cols) * fw;
                float v0 = (frame / ctx->anim_cols) * fh; // v=0 is the top row of the PNG
                float u1 = u0 + fw, v1 = v0 + fh;

                float coords[12] = {
                        p->x - rx - ux, p->y - ry - uy, p->z - rz - uz, // bottom-left
                        p->x + rx - ux, p->y + ry - uy, p->z + rz - uz, // bottom-right
                        p->x + rx + ux, p->y + ry + uy, p->z + rz + uz, // top-right
                        p->x - rx + ux, p->y - ry + uy, p->z - rz + uz, // top-left
                };
                float uvs[8] = {u0, v1, u1, v1, u1, v0, u0, v0};

                tesselator_set_color(ctx->anim_tess,
                                     particle_lit_color((p->color & 0xFFFFFF) | 0xFF000000,
                                                        p->x, p->y, p->z));
                tesselator_addf_uv(ctx->anim_tess, coords, uvs);
                particle_stats_vertices += 4;
        } else if(p->type == 255) {
                // Block break / spade hit / gun hit particles - always full 3D (6 faces = 24 vertices)
                particle_stats_vertices += 24;
                tesselator_addf_cube_face(tess, CUBE_FACE_X_N, p->x - size, p->y - size, p->z - size, size * 2.0F);
                tesselator_addf_cube_face(tess, CUBE_FACE_X_P, p->x - size, p->y - size, p->z - size, size * 2.0F);
                tesselator_addf_cube_face(tess, CUBE_FACE_Y_N, p->x - size, p->y - size, p->z - size, size * 2.0F);
                tesselator_addf_cube_face(tess, CUBE_FACE_Y_P, p->x - size, p->y - size, p->z - size, size * 2.0F);
                tesselator_addf_cube_face(tess, CUBE_FACE_Z_N, p->x - size, p->y - size, p->z - size, size * 2.0F);
                tesselator_addf_cube_face(tess, CUBE_FACE_Z_P, p->x - size, p->y - size, p->z - size, size * 2.0F);
        } else if(p->type == 254) {
                // Snow (254) - 2D unless 3D setting enabled
                if(settings.rain_snow_3d) {
                        particle_stats_vertices += 24;
                        tesselator_addf_cube_face(tess, CUBE_FACE_X_N, p->x - size, p->y - size, p->z - size, size * 2.0F);
                        tesselator_addf_cube_face(tess, CUBE_FACE_X_P, p->x - size, p->y - size, p->z - size, size * 2.0F);
                        tesselator_addf_cube_face(tess, CUBE_FACE_Y_N, p->x - size, p->y - size, p->z - size, size * 2.0F);
                        tesselator_addf_cube_face(tess, CUBE_FACE_Y_P, p->x - size, p->y - size, p->z - size, size * 2.0F);
                        tesselator_addf_cube_face(tess, CUBE_FACE_Z_N, p->x - size, p->y - size, p->z - size, size * 2.0F);
                        tesselator_addf_cube_face(tess, CUBE_FACE_Z_P, p->x - size, p->y - size, p->z - size, size * 2.0F);
                } else {
                        particle_stats_vertices += 8;
                        tesselator_addf_cube_face(tess, CUBE_FACE_X_N, p->x - size, p->y - size, p->z - size, size * 2.0F);
                        tesselator_addf_cube_face(tess, CUBE_FACE_X_P, p->x - size, p->y - size, p->z - size, size * 2.0F);
                }
        } else {
                struct kv6_t* casing = weapon_casing(p->type);

                if(casing) {
                        particle_stats_vertices += casing->voxel_count * 24;
                        matrix_push(matrix_model);
                        matrix_identity(matrix_model);
                        matrix_translate(matrix_model, p->x, p->y, p->z);
                        matrix_pointAt(matrix_model, p->ox, p->oy * max(1.0F - (ctx->now - p->fade) / 0.5F, 0.0F), p->oz);
                        matrix_rotate(matrix_model, 90.0F, 0.0F, 1.0F, 0.0F);
                        matrix_upload();
                        kv6_render(casing, TEAM_SPECTATOR);
                        matrix_pop(matrix_model);
                }
        }

        return false;
}

/* Texture enable/environment are fixed-function state. Programmable Core and
   GLES2 paths select texturing from the tesselator's UV stream instead. */
static void particle_fixed_texture_state(bool enabled) {
#if !defined(OPENGL_CORE)
#ifdef OPENGL_ES
        if(gles_version >= 2)
                return;
#endif
        if(enabled) {
                glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
                glEnable(GL_TEXTURE_2D);
        } else {
                glDisable(GL_TEXTURE_2D);
        }
#else
        (void)enabled;
#endif
}

void particle_render() {
        GLboolean particle_cull_was_on = glIsEnabled(GL_CULL_FACE);
        GLboolean particle_blend_was_on = glIsEnabled(GL_BLEND);
        tesselator_clear(&particle_tesselator);
        tesselator_clear(&anim_tesselator);
        for(int i = 0; i < 3; i++)
                tesselator_clear(&rain_tesselator[i]);
        particle_stats_vertices = 0;

        struct particle_render_ctx ctx = {
                .tess = &particle_tesselator,
                .anim_tess = (settings.particle_animations && texture_particle_anim.texture_id) ? &anim_tesselator : NULL,
                .rain_tess = {&rain_tesselator[0], &rain_tesselator[1], &rain_tesselator[2]},
                .now = window_time(),
                .rd_sq = (float)settings.render_distance * (float)settings.render_distance,
        };
        if(ctx.anim_tess)
                particle_anim_layout(&ctx.anim_cols, &ctx.anim_rows);
        entitysys_iterate(&particles, &ctx, particle_render_single);

        matrix_upload();

        // Draw regular (untextured) particles
        tesselator_draw(&particle_tesselator, 1);

        /* Animated block debris sprites. Alpha cutoff is implemented by the
           default shader on Core/GLES2 and by fixed-function alpha test on
           compatibility paths. Transparent frame padding therefore never
           writes depth, while the visible sprite can keep normal depth writes
           and needs no CPU sorting. */
        if(anim_tesselator.quad_count > 0) {
                glActiveTexture(GL_TEXTURE0);
                particle_fixed_texture_state(true);
                glEnable(GL_BLEND);
                glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                glx_set_alpha_test(true, 0.5F);
                glDisable(GL_CULL_FACE);
                glBindTexture(GL_TEXTURE_2D, texture_particle_anim.texture_id);
                tesselator_draw(&anim_tesselator, 1);
                glBindTexture(GL_TEXTURE_2D, 0);
                glEnable(GL_CULL_FACE);
                glx_set_alpha_test(false, 0.0F);
                glDisable(GL_BLEND);
                particle_fixed_texture_state(false);
        }

        // Draw textured rain particles only when rain is actually present.  The
        // old path toggled texture/blend/cull state and rebound textures every
        // frame even with weather disabled, adding needless driver work to the
        // normal gameplay loop.
        int rain_quads = rain_tesselator[0].quad_count + rain_tesselator[1].quad_count + rain_tesselator[2].quad_count;
        if(rain_quads > 0) {
                // Mineclonia uses 3 raindrop textures. Enable GL_TEXTURE_2D +
                // GL_MODULATE so the raindrop PNG alpha is sampled correctly.
                glActiveTexture(GL_TEXTURE0);
                particle_fixed_texture_state(true);
                glEnable(GL_BLEND);
                glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                glDisable(GL_CULL_FACE); // rain billboards must be visible from any angle

                static const struct texture* rain_textures[3] = {&texture_rain1, &texture_rain2, &texture_rain3};
                for(int i = 0; i < 3; i++) {
                        if(rain_tesselator[i].quad_count > 0) {
                                glBindTexture(GL_TEXTURE_2D, rain_textures[i]->texture_id);
                                tesselator_draw(&rain_tesselator[i], 1);
                        }
                }

                glBindTexture(GL_TEXTURE_2D, 0);
                glDisable(GL_BLEND);
                particle_fixed_texture_state(false);
                if(particle_cull_was_on) glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE);
                if(particle_blend_was_on) glEnable(GL_BLEND); else glDisable(GL_BLEND);
        }
}

void particle_create_casing(struct Player* p) {
        entitysys_add(&particles,
                                  &(struct Particle) {
                                          .size = 0.1F,
                                          .x = p->gun_pos.x,
                                          .y = p->gun_pos.y,
                                          .z = p->gun_pos.z,
                                          .ox = p->orientation.x,
                                          .oy = p->orientation.y,
                                          .oz = p->orientation.z,
                                          .vx = p->casing_dir.x * 3.5F,
                                          .vy = p->casing_dir.y * 3.5F,
                                          .vz = p->casing_dir.z * 3.5F,
                                          .fade = window_time(),
                                          .type = p->weapon,
                                          .color = 0x00FFFF,
                                  });
        particle_stats_total_created++;
}

void particle_create(unsigned int color, float x, float y, float z, float velocity, float velocity_y, int amount,
                                         float min_size, float max_size) {
        for(int k = 0; k < amount; k++) {
                float vx = (((float)rand() / (float)RAND_MAX) * 2.0F - 1.0F);
                float vy = (((float)rand() / (float)RAND_MAX) * 2.0F - 1.0F);
                float vz = (((float)rand() / (float)RAND_MAX) * 2.0F - 1.0F);
                float len = len3D(vx, vy, vz);
                if(len < 0.0001F) {
                        vx = 0.0F;
                        vy = 1.0F;
                        vz = 0.0F;
                        len = 1.0F;
                }

                vx = (vx / len) * velocity;
                vy = (vy / len) * velocity * velocity_y;
                vz = (vz / len) * velocity;

                entitysys_add(&particles,
                                          &(struct Particle) {
                                                  .size = ((float)rand() / (float)RAND_MAX) * (max_size - min_size) + min_size,
                                                  .x = x,
                                                  .y = y,
                                                  .z = z,
                                                  .vx = vx,
                                                  .vy = vy,
                                                  .vz = vz,
                                                  .fade = window_time(),
                                                  .color = color,
                                                  .type = 255,
                                          });
                particle_stats_total_created++;
        }
}

void particle_create_block(unsigned int color, float x, float y, float z, float velocity, float velocity_y, int amount,
                                                   float min_size, float max_size) {
        for(int k = 0; k < amount; k++) {
                float vx = (((float)rand() / (float)RAND_MAX) * 2.0F - 1.0F);
                float vy = (((float)rand() / (float)RAND_MAX) * 2.0F - 1.0F);
                float vz = (((float)rand() / (float)RAND_MAX) * 2.0F - 1.0F);
                float len = len3D(vx, vy, vz);
                if(len < 0.0001F) {
                        vx = 0.0F;
                        vy = 1.0F;
                        vz = 0.0F;
                        len = 1.0F;
                }

                vx = (vx / len) * velocity;
                vy = (vy / len) * velocity * velocity_y;
                vz = (vz / len) * velocity;

                entitysys_add(&particles,
                                          &(struct Particle) {
                                                  .size = ((float)rand() / (float)RAND_MAX) * (max_size - min_size) + min_size,
                                                  .x = x,
                                                  .y = y,
                                                  .z = z,
                                                  .vx = vx,
                                                  .vy = vy,
                                                  .vz = vz,
                                                  .fade = window_time(),
                                                  .color = color,
                                                  .type = 255,
                                                  .block = 1,
                                                  .anim_phase = (float)(rand() % 64),
                                          });
                particle_stats_total_created++;
        }
}

// One still crumb (type 251): the trail's knots sit on their point
// and wait - no rise, no drift, no fade; the trail's own redraw is
// what takes them (particle_clear_crumbs).
void particle_create_crumb(unsigned int color, float x, float y, float z, float size) {
        entitysys_add(&particles,
                                  &(struct Particle) {
                                          .size = size,
                                          .x = x,
                                          .y = y,
                                          .z = z,
                                          .vx = 0.0F,
                                          .vy = 0.0F,
                                          .vz = 0.0F,
                                          .fade = window_time(),
                                          .color = color,
                                          .type = 251,
                                  });
        particle_stats_total_created++;
}

// The muzzle flash (type 250): a fast wink at the muzzle, there and
// gone in two tenths - the shot's show without a bed of smoke.
void particle_create_flash(unsigned int color, float x, float y, float z, float size, int amount) {
        for(int k = 0; k < amount; k++) {
                entitysys_add(&particles,
                                          &(struct Particle) {
                                                  .size = size,
                                                  .x = x,
                                                  .y = y,
                                                  .z = z,
                                                  .vx = 0.0F,
                                                  .vy = 0.0F,
                                                  .vz = 0.0F,
                                                  .fade = window_time(),
                                                  .color = color,
                                                  .type = 250,
                                          });
                particle_stats_total_created++;
        }
}

static bool particle_crumb_is(void* obj, void* user) {
        (void)user;
        return ((struct Particle*)obj)->type == 251;
}

// Drop every trail crumb at once: a way that changed redraws its own
// line right after, and one that was withdrawn takes its marks with it.
void particle_clear_crumbs(void) {
        entitysys_iterate(&particles, NULL, particle_crumb_is);
}

// Extension smoke puffs (type 252): amount puffs seeded anywhere in a
// ball of the given radius, near still, rising slowly. Colour is the
// smoke packet's own.
void particle_create_smoke(unsigned int color, float x, float y, float z, float radius, int amount) {
        if(radius < 0.1F)
                radius = 0.1F;
        for(int k = 0; k < amount; k++) {
                float a = ((float)rand() / (float)RAND_MAX) * 6.2831853F;
                float u = ((float)rand() / (float)RAND_MAX) * 2.0F - 1.0F;
                float r = ((float)rand() / (float)RAND_MAX) * radius;
                float s = sqrtf(1.0F - u * u);
                float dx = cosf(a) * s * r;
                float dy = u * r;
                float dz = sinf(a) * s * r;
                entitysys_add(&particles,
                                          &(struct Particle) {
                                                  .size = radius * (0.4F + 0.4F * ((float)rand() / (float)RAND_MAX)),
                                                  .x = x + dx,
                                                  .y = y + dy,
                                                  .z = z + dz,
                                                  .vx = dx * 0.05F,
                                                  .vy = 0.1F + 0.2F * ((float)rand() / (float)RAND_MAX),
                                                  .vz = dz * 0.05F,
                                                  .fade = window_time(),
                                                  .color = color,
                                                  .type = 252,
                                          });
                particle_stats_total_created++;
        }
}

// The rocket's wake (type 249): a wisp of the round's own white,
// seeded where it flew and thinned in eight tenths - no rise, no
// bed of smoke, only the drift of its own seed. The scarf the road
// keeps for a breath, the way the flash keeps none.
void particle_create_wisp(unsigned int color, float x, float y, float z, float radius, int amount) {
        if(radius < 0.1F)
                radius = 0.1F;
        for(int k = 0; k < amount; k++) {
                float a = ((float)rand() / (float)RAND_MAX) * 6.2831853F;
                float u = ((float)rand() / (float)RAND_MAX) * 2.0F - 1.0F;
                float r = ((float)rand() / (float)RAND_MAX) * radius;
                float s = sqrtf(1.0F - u * u);
                float dx = cosf(a) * s * r;
                float dy = u * r;
                float dz = sinf(a) * s * r;
                entitysys_add(&particles,
                                          &(struct Particle) {
                                                  .size = radius * (0.4F + 0.4F * ((float)rand() / (float)RAND_MAX)),
                                                  .x = x + dx,
                                                  .y = y + dy,
                                                  .z = z + dz,
                                                  .vx = dx * 0.05F,
                                                  .vy = dy * 0.05F,
                                                  .vz = dz * 0.05F,
                                                  .fade = window_time(),
                                                  .color = color,
                                                  .type = 249,
                                          });
                particle_stats_total_created++;
        }
}

static void particle_create_puddles(double now);

void particle_create_rain(void) {
        static double rain_last_time = -1.0;
        double rain_now = window_time();
        float rain_dt = rain_last_time < 0.0 ? 0.016F : (float)(rain_now - rain_last_time);
        rain_last_time = rain_now;
        if(!(rain_dt >= 0.0F) || rain_dt > 0.25F) rain_dt = 0.016F;
        rain_timer += rain_dt;
        if(rain_timer < 0.05F) {
                return;
        }
        rain_timer = 0.0F;

        float player_x, player_y, player_z;

        if(camera_mode == CAMERAMODE_SPECTATOR) {
                player_x = camera_x;
                player_y = camera_y;
                player_z = camera_z;
        } else {
                if(local_player_id >= PLAYERS_MAX) return;
                struct Player* local = &players[local_player_id];
                if(!local || !local->connected) {
                        return;
                }
                player_x = local->pos.x;
                player_y = local->pos.y;
                player_z = local->pos.z;
        }

        // Mineclonia rain spawns in a +-15 box around the player
        // (rain.lua: minpos=(-15,20,-15), maxpos=(15,25,15)).
        // Clamp to the render distance so rain never spawns beyond what the player can see.
        float spawn_area = 15.0F;
        if(settings.render_distance < spawn_area)
                spawn_area = settings.render_distance;
        float spawn_height_min = player_y + 20.0F; // Mineclonia: +20 to +25 above player
        float spawn_height_max = player_y + 25.0F;

        // Mineclonia runs 2 particlespawners at 500 particles/s each = 1000 particles/s total
        // (rain.lua: amount=500, time=0, two textures). At a 0.05s tick that is 50 particles per tick.
        int particles_per_tick = 50;

        for(int i = 0; i < particles_per_tick; i++) {
                float offset_x = (((float)rand() / (float)RAND_MAX) * 2.0F - 1.0F) * spawn_area;
                float offset_z = (((float)rand() / (float)RAND_MAX) * 2.0F - 1.0F) * spawn_area;

                float spawn_x = player_x + offset_x;
                float spawn_z = player_z + offset_z;

                if(spawn_x < 0 || spawn_x >= map_size_x || spawn_z < 0 || spawn_z >= map_size_z) {
                        continue;
                }

                float rain_y = spawn_height_min + ((float)rand() / (float)RAND_MAX) * (spawn_height_max - spawn_height_min);
                float life = 1.0F + ((float)rand() / (float)RAND_MAX) * 3.0F; // Mineclonia: 1-4 seconds (minexptime=1, maxexptime=4)

                // Mineclonia rain particles use the texture's own alpha (no color tint, full alpha;
                // psdef has no `color`). Cycle through the 3 raindrop textures (raindrop_1/2/3)
                // to match Mineclonia's client-side rain
                // (mcl_serverplayer/effects.lua default_precipitation_spawners.default.textures).
                int tex_id = rand() % 3;

                entitysys_add(&particles,
                                          &(struct Particle) {
                                                  .size = 0.2F + ((float)rand() / (float)RAND_MAX) * 0.15F,
                                                  .x = spawn_x,
                                                  .y = rain_y,
                                                  .z = spawn_z,
                                                  .vx = 0.0F,
                                                  .vy = -15.0F - ((float)rand() / (float)RAND_MAX) * 5.0F, // Mineclonia: minvel=-15, maxvel=-20
                                                  .vz = 0.0F,
                                                  .fade = window_time(),
                                                  .ground_y = map_height_at((int)spawn_x, (int)spawn_z) + 0.5F,
                                                  .color = rgba(0xFF, 0xFF, 0xFF, 0xFF), // full alpha, matches Mineclonia default
                                                  .type = 253,
                                                  .lifetime = life,
                                                  .texture_id = tex_id,
                                          });
                particle_stats_total_created++;
        }
        particle_create_puddles(rain_now);
}

static void particle_create_puddles(double now) {
        puddle_timer += 0.05F;
        if(puddle_timer < 0.22F)
                return;
        puddle_timer = 0.0F;
        if(!settings.rain)
                return;
        float player_x, player_z;
        if(camera_mode == CAMERAMODE_SPECTATOR) {
                player_x = camera_x;
                player_z = camera_z;
        } else {
                if(local_player_id >= PLAYERS_MAX) return;
                struct Player* local = &players[local_player_id];
                if(!local || !local->connected) return;
                player_x = local->pos.x;
                player_z = local->pos.z;
        }
        int live = 0;
        for(size_t k = 0; k < particles.count; k++) {
                struct Particle* q = (struct Particle*)particles.buffer + k;
                if(q->type == 246 && q->lifetime > 0.0F)
                        live++;
        }
        if(live >= PARTICLE_PUDDLE_MAX)
                return;
        float area = settings.render_distance;
        if(area > 38.0F) area = 38.0F;
        if(area < 8.0F) area = 8.0F;
        float ox = (((float)rand() / (float)RAND_MAX) * 2.0F - 1.0F) * area;
        float oz = (((float)rand() / (float)RAND_MAX) * 2.0F - 1.0F) * area;
        float cx = player_x + ox, cz = player_z + oz;
        if(cx < 2.0F || cx >= map_size_x - 2.0F || cz < 2.0F || cz >= map_size_z - 2.0F)
                return;
        if(map_isair((int)cx, (int)WATER_LEVEL, (int)cz))
                return;
        int center_h = map_height_at((int)cx, (int)cz);
        if(center_h < 0 || center_h >= map_size_y - 1)
                return;
        if(!map_isair((int)cx, center_h + 1, (int)cz))
                return;
        float cluster_scale = 1.0F + ((float)rand() / (float)RAND_MAX) * 4.0F;
        float radius = (0.35F + ((float)rand() / (float)RAND_MAX) * 0.75F) * cluster_scale;
        float aspect_x = 0.55F + ((float)rand() / (float)RAND_MAX) * 0.45F;
        float aspect_z = 0.55F + ((float)rand() / (float)RAND_MAX) * 0.45F;
        float rotation = ((float)rand() / (float)RAND_MAX) * 6.2831853F;
        float cos_rot = cosf(rotation), sin_rot = sinf(rotation);
        int parts = 5 + (rand() % 5);
        parts = (int)((float)parts * cluster_scale * (0.8F + ((float)rand() / (float)RAND_MAX) * 0.4F));
        if(parts < 3) parts = 3;
        float life = 7.0F + ((float)rand() / (float)RAND_MAX) * 9.0F;
        for(int i = 0; i < parts && live < PARTICLE_PUDDLE_MAX; i++) {
                float ang = ((float)rand() / (float)RAND_MAX) * 6.2831853F;
                float rr = sqrtf((float)rand() / (float)RAND_MAX) * radius;
                float ex = cosf(ang) * rr * aspect_x;
                float ez = sinf(ang) * rr * aspect_z;
                float x = cx + ex * cos_rot - ez * sin_rot;
                float z = cz + ex * sin_rot + ez * cos_rot;
                if(x < 1.0F || x >= map_size_x - 1.0F || z < 1.0F || z >= map_size_z - 1.0F)
                        continue;
                if(map_isair((int)x, (int)WATER_LEVEL, (int)z))
                        continue;
                int h = map_height_at((int)x, (int)z);
                if(h < 0 || h >= map_size_y - 1)
                        continue;
                if(!map_isair((int)x, h + 1, (int)z))
                        continue;
                float size = 0.055F + ((float)rand() / (float)RAND_MAX) * 0.075F;
                entitysys_add(&particles,
                        &(struct Particle) {
                                .x = x,
                                .y = (float)h + 1.02F + ((float)rand() / (float)RAND_MAX) * 0.04F,
                                .z = z,
                                .size = size,
                                .fade = now,
                                .lifetime = life * (0.85F + ((float)rand() / (float)RAND_MAX) * 0.25F),
                                .color = rgba(24, 52, 100, 204),
                                .type = 246,
                        });
                live++;
                particle_stats_total_created++;
        }
}

void particle_create_snow(void) {
        static double snow_last_time = -1.0;
        double snow_now = window_time();
        float snow_dt = snow_last_time < 0.0 ? 0.016F : (float)(snow_now - snow_last_time);
        snow_last_time = snow_now;
        if(!(snow_dt >= 0.0F) || snow_dt > 0.25F) snow_dt = 0.016F;
        snow_timer += snow_dt;
        if(snow_timer < 0.05F) {
                return;
        }
        snow_timer = 0.0F;

        float player_x, player_y, player_z;

        if(camera_mode == CAMERAMODE_SPECTATOR) {
                player_x = camera_x;
                player_y = camera_y;
                player_z = camera_z;
        } else {
                if(local_player_id >= PLAYERS_MAX) return;
                struct Player* local = &players[local_player_id];
                if(!local || !local->connected) {
                        return;
                }
                player_x = local->pos.x;
                player_y = local->pos.y;
                player_z = local->pos.z;
        }

        float snow_height = player_y + 40.0F; // Spawn twice as high (same as rain)
        float render_dist = settings.render_distance; // was sqrtf(x*x) — pointless

        int particles_per_frame = 225; // Increased by 50% (was 150)

        /* A landed flake is parked for the full 16 s fade, so 225 flakes every
           50 ms grows the pool without bound (~50k live at 60 fps). Cap the
           population: scan for what is already alive and top up to the cap
           instead of adding unconditionally. The scan breaks at the cap, so it
           costs at most one pass over the live pool. */
        int snow_live = 0;
        for(size_t k = 0; k < particles.count; k++) {
                struct Particle* q = (struct Particle*)particles.buffer + k;
                if(q->type == 254) {
                        snow_live++;
                        if(snow_live >= PARTICLE_SNOW_MAX)
                                return;
                }
        }

        for(int i = 0; i < particles_per_frame; i++) {
                if(snow_live >= PARTICLE_SNOW_MAX)
                        break;
                float offset_x = (((float)rand() / (float)RAND_MAX) * 2.0F - 1.0F) * render_dist;
                float offset_z = (((float)rand() / (float)RAND_MAX) * 2.0F - 1.0F) * render_dist;

                float spawn_x = player_x + offset_x;
                float spawn_z = player_z + offset_z;

                if(spawn_x < 0 || spawn_x >= map_size_x || spawn_z < 0 || spawn_z >= map_size_z) {
                        continue;
                }

                entitysys_add(&particles,
                                          &(struct Particle) {
                                                  .size = 0.15F + ((float)rand() / (float)RAND_MAX) * 0.1F,
                                                  .x = spawn_x,
                                                  .y = snow_height,
                                                  .z = spawn_z,
                                                  .vx = 0.0F,
                                                  .vy = -3.0F - ((float)rand() / (float)RAND_MAX) * 3.0F, // Tripled speed for snow
                                                  .vz = 0.0F,
                                                  .fade = window_time(),
                                                  .ground_y = map_height_at((int)spawn_x, (int)spawn_z) + 1.0F, // one rwlock at spawn vs per-frame
                                                  .color = rgba(0xFF, 0xFF, 0xFF, 0xFF), // White color for snow
                                                  .type = 254, // Special type for snow (different fade time)
                                          });
                snow_live++;
                particle_stats_total_created++;
        }
}
