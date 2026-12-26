/*
	Copyright (c) 2026 KyroSpades contributors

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

/* Particle muzzle flash + muzzle smoke.

   Every shot spawns a short-lived burst of soft additive particles at the
   barrel tip: fire puffs that spread and expand, a fast white core, warm
   halo puffs and stretched flame tongues. Their shape, spread, speed,
   size and lifetime vary per shot. The existing
   drifting muzzle smoke is built separately with normal alpha blending.

   All particles are analytic (position/scale/colour from age), so no update
   tick is needed. Depth testing stays enabled and the muzzle model occludes
   the effect naturally. No external assets or shaders are used. */

#include <math.h>
#include <string.h>

#include "common.h"
#include "config.h"
#include "demo.h"
#include "matrix.h"
#include "model.h"
#include "muzzleflash.h"
#include "tesselator.h"
#include "texture.h"
#include "weapon.h"
#include "window.h"

#define FLASH_GLOW_SIZE 64
#define MUZZLE_PARTICLE_MAX 1200

struct flash_profile {
	float duration;
	float smoke_duration;
	float core;
	float long_arm;
	float spread;
	float fire_life;
	int fire_puffs;
	int core_puffs;
	int halo_puffs;
	int smoke_puffs;
	float smoke_size;
	unsigned int core_color;
	unsigned int hot_color;
	unsigned int mid_color;
	unsigned int edge_color;
	unsigned int smoke_color;
};

static const struct flash_profile profiles[3] = {
	/* Rifle: sharp carbine crack, a little smoke and a warm halo. */
	{
		.duration = 0.095F, .smoke_duration = 0.52F, .core = 0.17F,
		.long_arm = 0.64F, .spread = 0.24F, .fire_life = 0.105F,
		.fire_puffs = 22, .core_puffs = 4, .halo_puffs = 3,
		.smoke_puffs = 4, .smoke_size = 0.27F,
		.core_color = rgba(255, 255, 245, 255),
		.hot_color = rgba(255, 229, 154, 255),
		.mid_color = rgba(255, 155, 48, 230),
		.edge_color = rgba(255, 72, 8, 0),
		.smoke_color = rgba(166, 158, 144, 155),
	},
	/* SMG: compact fast white-gold pop with short side jets and thin smoke. */
	{
		.duration = 0.072F, .smoke_duration = 0.34F, .core = 0.13F,
		.long_arm = 0.45F, .spread = 0.17F, .fire_life = 0.078F,
		.fire_puffs = 15, .core_puffs = 3, .halo_puffs = 2,
		.smoke_puffs = 2, .smoke_size = 0.17F,
		.core_color = rgba(255, 255, 250, 255),
		.hot_color = rgba(255, 238, 180, 255),
		.mid_color = rgba(255, 172, 64, 220),
		.edge_color = rgba(255, 84, 14, 0),
		.smoke_color = rgba(178, 172, 162, 125),
	},
	/* Shotgun: wide, slow, heavy orange-white blast with a thick smoke cloud. */
	{
		.duration = 0.155F, .smoke_duration = 0.85F, .core = 0.29F,
		.long_arm = 0.96F, .spread = 0.36F, .fire_life = 0.165F,
		.fire_puffs = 34, .core_puffs = 6, .halo_puffs = 4,
		.smoke_puffs = 8, .smoke_size = 0.44F,
		.core_color = rgba(255, 253, 238, 255),
		.hot_color = rgba(255, 227, 140, 255),
		.mid_color = rgba(255, 142, 36, 232),
		.edge_color = rgba(255, 56, 4, 0),
		.smoke_color = rgba(150, 142, 130, 180),
	},
};

/* Grenade explosion: a much larger, slower, hotter version of the muzzle
   burst, always paired with a thick smoke cloud. */
static const struct flash_profile explosion_profile = {
	.duration = 0.30F, .smoke_duration = 1.9F, .core = 1.25F,
	.long_arm = 1.5F, .spread = 0.55F, .fire_life = 0.34F,
	.fire_puffs = 64, .core_puffs = 14, .halo_puffs = 10,
	.smoke_puffs = 18, .smoke_size = 1.45F,
	.core_color = rgba(255, 255, 240, 255),
	.hot_color = rgba(255, 226, 140, 255),
	.mid_color = rgba(255, 146, 38, 235),
	.edge_color = rgba(255, 58, 6, 0),
	.smoke_color = rgba(150, 142, 130, 185),
};

#define EXPLOSION_OWNER (-2)
#define EXPLOSION_SMOKE_MAX 16

struct explosion_smoke {
	double birth;
	float x, y, z;
	unsigned int seed;
};
static struct explosion_smoke explosion_smokes[EXPLOSION_SMOKE_MAX];
static int explosion_smoke_cursor;

enum { PART_FIRE, PART_CORE, PART_HALO };

struct muzzle_particle {
	int owner;
	int kind;
	double birth;
	float life;
	float ox, oy, oz;
	float vx, vy, vz;
	float size0, size1;
	float drag, gravity, stretch;
	float alpha;
	unsigned int c0, c1;
};

static struct muzzle_particle particles[MUZZLE_PARTICLE_MAX];
static int particle_cursor;
static double last_spawn_shot[PLAYERS_MAX];
static int last_spawn_weapon[PLAYERS_MAX];

static struct tesselator cube_tess;   /* untextured additive voxel cubes */
static struct tesselator smoke_tess;  /* textured smoke puffs */
static int tess_ready;
static struct texture flash_glow;
static int flash_glow_ready;
static unsigned char flash_glow_pixels[FLASH_GLOW_SIZE * FLASH_GLOW_SIZE * 4];

static float clampf(float v, float lo, float hi) {
	return v < lo ? lo : (v > hi ? hi : v);
}

static unsigned int flash_hash(unsigned int x) {
	x ^= x >> 16;
	x *= 0x7FEB352Du;
	x ^= x >> 15;
	x *= 0x846CA68Bu;
	return x ^ (x >> 16);
}

static float flash_rand(unsigned int* state) {
	*state = flash_hash(*state + 1u);
	return (float)(*state & 0xFFFFu) / 65535.0F;
}

/* Find the barrel tip from the actual rendered model so stock, store and skin
   guns all flash at their own muzzle. */
static int model_muzzle_local(const struct kv6_t* m, float* out_x, float* out_y, float* out_z) {
	if(!m || !m->voxels || m->voxel_count <= 0)
		return 0;
	int max_y = -1;
	for(int i = 0; i < m->voxel_count; i++) {
		if(m->voxels[i].y > max_y)
			max_y = m->voxels[i].y;
	}
	if(max_y < 0)
		return 0;
	float sx = 0.0F, sz = 0.0F;
	int n = 0;
	for(int i = 0; i < m->voxel_count; i++) {
		if(m->voxels[i].y == max_y) {
			sx += (float)m->voxels[i].x;
			sz += (float)m->voxels[i].z;
			n++;
		}
	}
	if(n <= 0)
		return 0;
	sx /= (float)n;
	sz /= (float)n;
	float lx = (sx + 0.5F - m->xpiv) * m->scale;
	float ly = (sz + 0.5F - m->zpiv) * m->scale;
	float lz = ((float)max_y + 1.0F - m->ypiv) * m->scale;
	if(m->flip_yaw) {
		float cx = (m->xsiz * 0.5F - m->xpiv) * m->scale;
		float cz = (m->ysiz * 0.5F - m->ypiv) * m->scale;
		lx = 2.0F * cx - lx;
		lz = 2.0F * cz - lz;
	}
	*out_x = lx;
	*out_y = ly;
	*out_z = lz;
	return 1;
}

static void ensure_glow_texture(void) {
	if(flash_glow_ready)
		return;
	for(int y = 0; y < FLASH_GLOW_SIZE; y++) {
		for(int x = 0; x < FLASH_GLOW_SIZE; x++) {
			float dx = ((float)x + 0.5F) / (float)FLASH_GLOW_SIZE * 2.0F - 1.0F;
			float dy = ((float)y + 0.5F) / (float)FLASH_GLOW_SIZE * 2.0F - 1.0F;
			float r2 = dx * dx + dy * dy;
			float a = r2 >= 1.0F ? 0.0F : expf(-r2 * 5.5F) * (1.0F - r2) * (1.0F - r2);
			unsigned int av = (unsigned int)clampf(a * 255.0F + 0.5F, 0.0F, 255.0F);
			int o = (y * FLASH_GLOW_SIZE + x) * 4;
			flash_glow_pixels[o + 0] = 255;
			flash_glow_pixels[o + 1] = 255;
			flash_glow_pixels[o + 2] = 255;
			flash_glow_pixels[o + 3] = (unsigned char)av;
		}
	}
	texture_create_buffer(&flash_glow, FLASH_GLOW_SIZE, FLASH_GLOW_SIZE, flash_glow_pixels, 1);
	texture_filter(&flash_glow, TEXTURE_FILTER_LINEAR);
	texture_filter(&flash_glow, TEXTURE_WRAP_CLAMP);
	flash_glow_ready = flash_glow.texture_id != 0;
}

static unsigned int fade_color(unsigned int color, float alpha) {
	unsigned int a = (color >> 24) & 0xFFu;
	a = (unsigned int)clampf((float)a * alpha + 0.5F, 0.0F, 255.0F);
	return (color & 0x00FFFFFFu) | (a << 24);
}

static unsigned int blend_rgb(unsigned int a, unsigned int b, float t) {
	int r0 = a & 0xFF, g0 = (a >> 8) & 0xFF, b0 = (a >> 16) & 0xFF;
	int r1 = b & 0xFF, g1 = (b >> 8) & 0xFF, b1 = (b >> 16) & 0xFF;
	int r = (int)(r0 + (r1 - r0) * t + 0.5F);
	int g = (int)(g0 + (g1 - g0) * t + 0.5F);
	int bl = (int)(b0 + (b1 - b0) * t + 0.5F);
	return (unsigned int)(r & 0xFF) | ((unsigned int)(g & 0xFF) << 8)
		| ((unsigned int)(bl & 0xFF) << 16) | 0xFF000000u;
}

static unsigned int shade_color(unsigned int color, float shade, float alpha) {
	int r = (int)((float)(color & 0xFF) * shade);
	int g = (int)((float)((color >> 8) & 0xFF) * shade);
	int b = (int)((float)((color >> 16) & 0xFF) * shade);
	r = r > 255 ? 255 : r;
	g = g > 255 ? 255 : g;
	b = b > 255 ? 255 : b;
	unsigned int a = (unsigned int)clampf(alpha * 255.0F + 0.5F, 0.0F, 255.0F);
	return (unsigned int)(r & 0xFF) | ((unsigned int)(g & 0xFF) << 8)
		| ((unsigned int)(b & 0xFF) << 16) | (a << 24);
}

static void add_cube(struct tesselator* tess, float px, float py, float pz,
                     float side, unsigned int color, float alpha) {
	float x = px - side * 0.5F;
	float y = py - side * 0.5F;
	float z = pz - side * 0.5F;
	static const float shade[6] = {0.62F, 0.80F, 0.45F, 1.0F, 0.68F, 0.90F};
	for(int f = 0; f < 6; f++) {
		tesselator_set_color(tess, shade_color(color, shade[f], alpha));
		tesselator_addf_cube_face(tess, (enum tesselator_cube_face)f, x, y, z, side);
	}
}

static void billboard_point(const float* center, const float* right, const float* up,
                            float x, float y, float* out) {
	out[0] = center[0] + right[0] * x + up[0] * y;
	out[1] = center[1] + right[1] * x + up[1] * y;
	out[2] = center[2] + right[2] * x + up[2] * y;
}

/* One textured soft billboard (radial glow/smoke/particle). */
static void add_soft_quad_to(struct tesselator* tess, const float* center,
                             const float* right, const float* up,
                             float ox, float oy, float half_w, float half_h,
                             float rotation, unsigned int color, float alpha) {
	float cs = cosf(rotation), sn = sinf(rotation);
	float corners[4][2] = {
		{-half_w, -half_h}, {-half_w, half_h}, {half_w, half_h}, {half_w, -half_h},
	};
	float coords[12];
	float uvs[8] = {0.0F, 0.0F, 0.0F, 1.0F, 1.0F, 1.0F, 1.0F, 0.0F};
	for(int i = 0; i < 4; i++) {
		float x = corners[i][0], y = corners[i][1];
		float rx = x * cs - y * sn;
		float ry = x * sn + y * cs;
		billboard_point(center, right, up, ox + rx, oy + ry, &coords[i * 3]);
	}
	tesselator_set_color(tess, fade_color(color, alpha));
	tesselator_addf_uv(tess, coords, uvs);
}

static struct muzzle_particle* next_particle(void) {
	struct muzzle_particle* p = &particles[particle_cursor];
	particle_cursor = (particle_cursor + 1) % MUZZLE_PARTICLE_MAX;
	memset(p, 0, sizeof(*p));
	return p;
}

static void spawn_burst(const struct flash_profile* prof, int weapon, int owner, double shot,
                        const float* center, const float* right, const float* up,
                        const float* dir, float fdx, float fdy) {
	unsigned int seed = flash_hash((unsigned int)(shot * 1000000.0)
		^ ((unsigned int)weapon * 0x9E3779B9u) ^ ((unsigned int)owner * 0x85EBCA6Bu));
	float bias_angle = 0.0F;
	float bias_len = hypotf(fdx, fdy);
	int biased_shot = bias_len > 0.22F;
	if(biased_shot)
		bias_angle = atan2f(fdy, fdx);
	/* Per-shot spread multiplier makes some bursts tight and others wild. */
	float spread_mul = 0.62F + flash_rand(&seed) * 0.95F;
	float size_mul = 0.78F + flash_rand(&seed) * 0.62F;
	float forward_amount = biased_shot ? 0.75F : 0.22F;
	float max_life = prof->smoke_duration * 0.92F;

	/* Halo puffs: large, faint, slow warm glows behind the fire. */
	for(int i = 0; i < prof->halo_puffs; i++) {
		struct muzzle_particle* q = next_particle();
		q->owner = owner; q->kind = PART_HALO; q->birth = shot;
		float a = flash_rand(&seed) * 6.2831853F;
		float sp = (0.4F + flash_rand(&seed) * 1.1F) * prof->core;
		q->ox = center[0]; q->oy = center[1]; q->oz = center[2];
		q->vx = (right[0] * cosf(a) + up[0] * sinf(a)) * sp + dir[0] * sp * 0.3F;
		q->vy = (right[1] * cosf(a) + up[1] * sinf(a)) * sp + dir[1] * sp * 0.3F;
		q->vz = (right[2] * cosf(a) + up[2] * sinf(a)) * sp + dir[2] * sp * 0.3F;
		q->size0 = prof->core * (0.55F + flash_rand(&seed) * 0.35F) * size_mul;
		q->size1 = prof->core * (1.65F + flash_rand(&seed) * 0.85F) * size_mul;
		q->drag = 8.0F + flash_rand(&seed) * 4.0F;
		q->stretch = 1.0F;
		q->life = fminf(max_life, prof->duration * (1.4F + flash_rand(&seed) * 0.8F));
		q->alpha = 0.16F + flash_rand(&seed) * 0.16F;
		q->c0 = prof->mid_color; q->c1 = prof->edge_color;
	}

	/* Fire puffs: the main body of the burst. Many small soft flame shapes
	   spread outward, stretch along their motion and expand as they cool. */
	int fire_count = prof->fire_puffs + (int)(flash_rand(&seed) * 9.0F) - 4;
	if(fire_count < 5)
		fire_count = 5;
	for(int i = 0; i < fire_count; i++) {
		struct muzzle_particle* q = next_particle();
		q->owner = owner; q->kind = PART_FIRE; q->birth = shot;
		float angle;
		if(biased_shot && flash_rand(&seed) < 0.60F)
			angle = bias_angle + (flash_rand(&seed) - 0.5F) * 2.6F;
		else
			angle = flash_rand(&seed) * 6.2831853F;
		float speed = (3.2F + flash_rand(&seed) * 9.0F)
			* (0.55F + prof->long_arm * 0.80F) * (0.72F + flash_rand(&seed) * 0.55F);
		float ca = cosf(angle), sa = sinf(angle);
		float fwd = (flash_rand(&seed) - 0.25F) * speed * forward_amount;
		q->ox = center[0]; q->oy = center[1]; q->oz = center[2];
		q->vx = (right[0] * ca + up[0] * sa) * speed + dir[0] * fwd;
		q->vy = (right[1] * ca + up[1] * sa) * speed + dir[1] * fwd;
		q->vz = (right[2] * ca + up[2] * sa) * speed + dir[2] * fwd;
		q->drag = 9.0F + flash_rand(&seed) * 10.0F;
		q->gravity = 0.0F;
		q->size0 = prof->core * (0.075F + flash_rand(&seed) * 0.09F) * size_mul;
		q->size1 = prof->core * (0.55F + flash_rand(&seed) * 1.05F) * size_mul
			* (0.70F + spread_mul * 0.35F);
		q->stretch = 1.15F + flash_rand(&seed) * 2.35F;
		q->life = fminf(max_life, prof->fire_life * (0.55F + flash_rand(&seed) * 0.88F));
		q->alpha = 0.34F + flash_rand(&seed) * 0.34F;
		if(flash_rand(&seed) < 0.36F) {
			q->c0 = prof->core_color; q->c1 = prof->hot_color;
		} else if(flash_rand(&seed) < 0.58F) {
			q->c0 = prof->hot_color; q->c1 = prof->mid_color;
		} else {
			q->c0 = prof->mid_color; q->c1 = prof->edge_color;
		}
	}

	/* Core flashes: very short, hot white-yellow puffs right at the muzzle. */
	int core_count = prof->core_puffs + (int)(flash_rand(&seed) * 3.0F) - 1;
	if(core_count < 1)
		core_count = 1;
	for(int i = 0; i < core_count; i++) {
		struct muzzle_particle* q = next_particle();
		q->owner = owner; q->kind = PART_CORE; q->birth = shot;
		float a = flash_rand(&seed) * 6.2831853F;
		float r = prof->core * 0.12F * flash_rand(&seed);
		float ox = cosf(a) * r, oy = sinf(a) * r;
		float sp = prof->core * (0.5F + flash_rand(&seed) * 1.6F);
		q->ox = center[0] + right[0] * ox + up[0] * oy;
		q->oy = center[1] + right[1] * ox + up[1] * oy;
		q->oz = center[2] + right[2] * ox + up[2] * oy;
		q->vx = (right[0] * cosf(a) + up[0] * sinf(a)) * sp + dir[0] * sp * 0.25F;
		q->vy = (right[1] * cosf(a) + up[1] * sinf(a)) * sp + dir[1] * sp * 0.25F;
		q->vz = (right[2] * cosf(a) + up[2] * sinf(a)) * sp + dir[2] * sp * 0.25F;
		q->drag = 14.0F;
		q->gravity = 0.0F;
		q->size0 = prof->core * (0.28F + flash_rand(&seed) * 0.22F) * size_mul;
		q->size1 = prof->core * (0.85F + flash_rand(&seed) * 0.60F) * size_mul;
		q->stretch = 1.0F + flash_rand(&seed) * 0.35F;
		q->life = fminf(max_life, prof->duration * (0.42F + flash_rand(&seed) * 0.35F));
		q->alpha = 0.78F + flash_rand(&seed) * 0.22F;
		q->c0 = prof->core_color; q->c1 = prof->hot_color;
	}

}

static int render_particles(int owner, double now) {
	int drew = 0;
	for(int i = 0; i < MUZZLE_PARTICLE_MAX; i++) {
		struct muzzle_particle* q = &particles[i];
		if(q->owner != owner || q->life <= 0.0F)
			continue;
		float age = (float)(now - q->birth);
		if(age < 0.0F || age >= q->life)
			continue;
		float u = age / q->life;
		float inv = 1.0F - u;
		float f = (1.0F - expf(-q->drag * age)) / q->drag;
		float px = q->ox + q->vx * f;
		float py = q->oy + q->vy * f - 0.5F * q->gravity * age * age;
		float pz = q->oz + q->vz * f;
		float ease = 1.0F - inv * inv;
		float size = q->size0 + (q->size1 - q->size0) * ease;
		if(size <= 0.002F)
			continue;
		float alpha;
		if(q->kind == PART_CORE)
			alpha = q->alpha * inv * inv * inv;
		else
			alpha = q->alpha * inv * inv;
		if(alpha <= 0.003F)
			continue;
		float ct = clampf(u * 1.15F, 0.0F, 1.0F);
		unsigned int col = blend_rgb(q->c0, q->c1, ct);
		/* q->stretch used to lengthen billboards; for cubes turn it into a
		   mild extra size so tongues still reach farther than round puffs. */
		float side = size * 1.35F * (0.85F + q->stretch * 0.12F);
		add_cube(&cube_tess, px, py, pz, side, col, alpha);
		drew++;
	}
	return drew;
}

static void ensure_tesselators(void) {
	if(!tess_ready) {
		tesselator_create(&cube_tess, VERTEX_FLOAT, 0, 0);
		tesselator_create(&smoke_tess, VERTEX_FLOAT, 0, 1);
		tess_ready = 1;
	}
}

void muzzleflash_explosion(float x, float y, float z) {
	const struct flash_profile* prof = &explosion_profile;
	double now = window_time();
	unsigned int seed = flash_hash((unsigned int)(now * 1000000.0)
		^ (unsigned int)((int)(x * 131.0F) * 73856093)
		^ (unsigned int)((int)(z * 131.0F) * 19349663));
	float center[3] = {x, y, z};

	/* Halo: large warm glow puffs. */
	for(int i = 0; i < prof->halo_puffs; i++) {
		struct muzzle_particle* q = next_particle();
		q->owner = EXPLOSION_OWNER; q->kind = PART_HALO; q->birth = now;
		float theta = flash_rand(&seed) * 6.2831853F;
		float cz = flash_rand(&seed) * 2.0F - 1.0F;
		float sz = sqrtf(fmaxf(0.0F, 1.0F - cz * cz));
		float dx = cosf(theta) * sz, dy = cz, dz = sinf(theta) * sz;
		float sp = prof->core * (0.45F + flash_rand(&seed) * 1.1F);
		q->ox = x; q->oy = y; q->oz = z;
		q->vx = dx * sp * 2.0F; q->vy = dy * sp * 2.0F; q->vz = dz * sp * 2.0F;
		q->size0 = prof->core * (0.70F + flash_rand(&seed) * 0.45F);
		q->size1 = prof->core * (2.0F + flash_rand(&seed) * 1.1F);
		q->drag = 3.5F + flash_rand(&seed) * 2.5F;
		q->stretch = 1.0F;
		q->life = prof->duration * (1.3F + flash_rand(&seed) * 0.8F);
		q->alpha = 0.16F + flash_rand(&seed) * 0.16F;
		q->c0 = prof->mid_color; q->c1 = prof->edge_color;
	}

	/* Fire body: spheres of soft flame cubes. */
	int fire_count = prof->fire_puffs + (int)(flash_rand(&seed) * 16.0F) - 7;
	if(fire_count < 20) fire_count = 20;
	for(int i = 0; i < fire_count; i++) {
		struct muzzle_particle* q = next_particle();
		q->owner = EXPLOSION_OWNER; q->kind = PART_FIRE; q->birth = now;
		float theta = flash_rand(&seed) * 6.2831853F;
		float cz = flash_rand(&seed) * 2.0F - 1.0F;
		float sz = sqrtf(fmaxf(0.0F, 1.0F - cz * cz));
		float dx = cosf(theta) * sz, dy = cz, dz = sinf(theta) * sz;
		float speed = (2.4F + flash_rand(&seed) * 7.5F)
			* (0.65F + prof->long_arm * 0.75F);
		q->ox = x + dx * prof->core * 0.12F;
		q->oy = y + dy * prof->core * 0.12F;
		q->oz = z + dz * prof->core * 0.12F;
		q->vx = dx * speed * 2.0F;
		q->vy = dy * speed * 2.0F + 0.9F;
		q->vz = dz * speed * 2.0F;
		q->drag = 4.2F + flash_rand(&seed) * 5.0F;
		q->gravity = 0.0F;
		q->size0 = prof->core * (0.09F + flash_rand(&seed) * 0.10F);
		q->size1 = prof->core * (0.65F + flash_rand(&seed) * 1.15F);
		q->stretch = 1.15F + flash_rand(&seed) * 2.0F;
		q->life = fminf(prof->smoke_duration * 0.92F,
		                prof->fire_life * (0.50F + flash_rand(&seed) * 0.90F));
		q->alpha = 0.34F + flash_rand(&seed) * 0.34F;
		float pick = flash_rand(&seed);
		if(pick < 0.36F) { q->c0 = prof->core_color; q->c1 = prof->hot_color; }
		else if(pick < 0.58F) { q->c0 = prof->hot_color; q->c1 = prof->mid_color; }
		else { q->c0 = prof->mid_color; q->c1 = prof->edge_color; }
	}

	/* Hot core flashes right at the blast centre. */
	for(int i = 0; i < prof->core_puffs; i++) {
		struct muzzle_particle* q = next_particle();
		q->owner = EXPLOSION_OWNER; q->kind = PART_CORE; q->birth = now;
		float theta = flash_rand(&seed) * 6.2831853F;
		float cz = flash_rand(&seed) * 2.0F - 1.0F;
		float sz = sqrtf(fmaxf(0.0F, 1.0F - cz * cz));
		float dx = cosf(theta) * sz, dy = cz, dz = sinf(theta) * sz;
		float sp = prof->core * (0.5F + flash_rand(&seed) * 1.4F);
		q->ox = x + dx * prof->core * 0.15F;
		q->oy = y + dy * prof->core * 0.15F;
		q->oz = z + dz * prof->core * 0.15F;
		q->vx = dx * sp * 2.0F; q->vy = dy * sp * 2.0F; q->vz = dz * sp * 2.0F;
		q->drag = 8.0F;
		q->gravity = 0.0F;
		q->size0 = prof->core * (0.28F + flash_rand(&seed) * 0.24F);
		q->size1 = prof->core * (0.90F + flash_rand(&seed) * 0.65F);
		q->stretch = 1.0F + flash_rand(&seed) * 0.4F;
		q->life = prof->duration * (0.40F + flash_rand(&seed) * 0.35F);
		q->alpha = 0.78F + flash_rand(&seed) * 0.22F;
		q->c0 = prof->core_color; q->c1 = prof->hot_color;
	}

	/* Remember this blast for the smoke pass. */
	struct explosion_smoke* es = &explosion_smokes[explosion_smoke_cursor];
	explosion_smoke_cursor = (explosion_smoke_cursor + 1) % EXPLOSION_SMOKE_MAX;
	es->birth = now;
	es->x = x; es->y = y; es->z = z;
	es->seed = seed ^ 0x51ED270Bu;
}

static void draw_world_particles(int drew_particles, int draw_smoke) {
	if(drew_particles == 0 && !draw_smoke)
		return;
	GLboolean blend_was = glIsEnabled(GL_BLEND);
	GLboolean cull_was = glIsEnabled(GL_CULL_FACE);
	GLboolean depth_was = glIsEnabled(GL_DEPTH_TEST);
	GLboolean depth_mask_was = GL_TRUE;
	glGetBooleanv(GL_DEPTH_WRITEMASK, &depth_mask_was);
	GLint blend_src = GL_SRC_ALPHA, blend_dst = GL_ONE_MINUS_SRC_ALPHA;
	GLint blend_src_a = GL_SRC_ALPHA, blend_dst_a = GL_ONE_MINUS_SRC_ALPHA;
	glGetIntegerv(GL_BLEND_SRC_RGB, &blend_src);
	glGetIntegerv(GL_BLEND_DST_RGB, &blend_dst);
	glGetIntegerv(GL_BLEND_SRC_ALPHA, &blend_src_a);
	glGetIntegerv(GL_BLEND_DST_ALPHA, &blend_dst_a);

#ifdef GLX_PROGRAMMABLE
	GLint previous_program = (GLint)glx_current_program();
	glx_use_default_shader();
#endif
	matrix_push(matrix_model);
	matrix_identity(matrix_model);
	matrix_upload();
	glEnable(GL_BLEND);
	glEnable(GL_DEPTH_TEST);
	glDisable(GL_CULL_FACE);
	glDepthMask(GL_FALSE);

	if(drew_particles > 0) {
		glBlendFunc(GL_SRC_ALPHA, GL_ONE);
		glEnable(GL_CULL_FACE);
#ifndef OPENGL_CORE
#if !defined(OPENGL_ES)
		glDisable(GL_TEXTURE_2D);
#endif
#endif
#ifdef GLX_PROGRAMMABLE
		glx_set_team_color(1.0F, 1.0F, 1.0F);
#endif
		if(cube_tess.quad_count > 0)
			tesselator_draw(&cube_tess, 1);
		glDisable(GL_CULL_FACE);
	}

	if(draw_smoke && smoke_tess.quad_count > 0) {
		glDisable(GL_CULL_FACE);
		glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		glActiveTexture(GL_TEXTURE0);
		glBindTexture(GL_TEXTURE_2D, flash_glow.texture_id);
#if !defined(OPENGL_CORE) && !defined(OPENGL_ES)
		glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
		glEnable(GL_TEXTURE_2D);
#endif
#ifdef GLX_PROGRAMMABLE
		glx_set_team_color(1.0F, 1.0F, 1.0F);
#endif
		tesselator_draw(&smoke_tess, 1);
		glBindTexture(GL_TEXTURE_2D, 0);
#if !defined(OPENGL_CORE) && !defined(OPENGL_ES)
		glDisable(GL_TEXTURE_2D);
#endif
	}

	glBlendFuncSeparate((GLenum)blend_src, (GLenum)blend_dst, (GLenum)blend_src_a, (GLenum)blend_dst_a);
	if(!blend_was)
		glDisable(GL_BLEND);
	if(cull_was)
		glEnable(GL_CULL_FACE);
	if(!depth_was)
		glDisable(GL_DEPTH_TEST);
	glDepthMask(depth_mask_was);
	matrix_pop(matrix_model);
#ifdef GLX_PROGRAMMABLE
	if(previous_program)
		glx_use_program((GLuint)previous_program);
#endif
	matrix_upload();
}

void muzzleflash_explosion_render(void) {
	double now = window_time();
	ensure_tesselators();
	ensure_glow_texture();
	if(!flash_glow_ready)
		return;

	tesselator_clear(&cube_tess);
	int drew_particles = render_particles(EXPLOSION_OWNER, now);

	const struct flash_profile* prof = &explosion_profile;
	float right[3] = {matrix_view[0][0], matrix_view[1][0], matrix_view[2][0]};
	float up[3] = {matrix_view[0][1], matrix_view[1][1], matrix_view[2][1]};
	float rl = sqrtf(right[0] * right[0] + right[1] * right[1] + right[2] * right[2]);
	float ul = sqrtf(up[0] * up[0] + up[1] * up[1] + up[2] * up[2]);
	if(rl < 0.0001F || ul < 0.0001F)
		rl = ul = 1.0F;
	right[0] /= rl; right[1] /= rl; right[2] /= rl;
	up[0] /= ul; up[1] /= ul; up[2] /= ul;

	int draw_smoke = 0;
	tesselator_clear(&smoke_tess);
	for(int i = 0; i < EXPLOSION_SMOKE_MAX; i++) {
		struct explosion_smoke* es = &explosion_smokes[i];
		if(es->birth <= 0.0)
			continue;
		float age = (float)(now - es->birth);
		if(age < 0.0F || age >= prof->smoke_duration)
			continue;
		float us = age / prof->smoke_duration;
		float fade = (1.0F - us);
		fade *= fade;
		unsigned int sseed = es->seed;
		float center[3] = {es->x, es->y, es->z};
		for(int k = 0; k < prof->smoke_puffs; k++) {
			float a = flash_rand(&sseed) * 6.2831853F;
			float sp = prof->smoke_size * (0.8F + flash_rand(&sseed) * 1.9F);
			float travel = age * (0.6F + flash_rand(&sseed) * 0.5F);
			float ox = cosf(a) * sp * travel;
			float oy = sinf(a) * sp * travel * 0.5F + age * 0.55F;
			float size = prof->smoke_size * (0.75F + flash_rand(&sseed) * 1.25F)
				* (0.55F + us * 1.35F);
			float a_smoke = fade * (0.34F + flash_rand(&sseed) * 0.40F);
			add_soft_quad_to(&smoke_tess, center, right, up, ox, oy, size, size,
			                 flash_rand(&sseed) * 6.2831853F, prof->smoke_color, a_smoke);
		}
		draw_smoke = 1;
	}
	/* Explosion smoke billboards are camera-facing quads built with the
	   camera axes, but the smoke must stay in 3D; the helper offsets in the
	   billboard plane. The puff cloud still expands around the blast point. */
	draw_world_particles(drew_particles, draw_smoke && smoke_tess.quad_count > 0);
}

void muzzleflash_render(const struct Player* p, int id, const struct kv6_t* model) {
	if(!p || id < 0 || id >= PLAYERS_MAX || !p->alive || p->held_item != TOOL_GUN)
		return;
	if(p->weapon > WEAPON_SHOTGUN)
		return;
	if(!settings.muzzle_flash)
		return;
	const struct flash_profile* prof = &profiles[p->weapon];

	/* Local shots use the shot clock the HUD and weapon logic share; remote
	   shooters use the simulated shot timer updated for their firing. */
	double now, shot;
	if(id == local_player_id) {
		now = window_time();
		shot = weapon_last_shot;
	} else {
		now = game_time();
		shot = p->gun_shoot_timer;
	}
	float age = (float)(now - shot);
	if(age < 0.0F || age >= prof->smoke_duration)
		return;

	float muzzle[3] = {0.0F, 0.0F, 0.0F};
	if(!model_muzzle_local(model, &muzzle[0], &muzzle[1], &muzzle[2]))
		return;

	vec4 m = {muzzle[0], muzzle[1], muzzle[2], 1.0F};
	matrix_vector(matrix_model, m);
	float center[3] = {m[0], m[1], m[2]};

	vec4 fwd = {muzzle[0], muzzle[1], muzzle[2] + 1.0F, 1.0F};
	matrix_vector(matrix_model, fwd);
	float dir[3] = {fwd[0] - center[0], fwd[1] - center[1], fwd[2] - center[2]};
	float dl = sqrtf(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
	if(dl > 0.0001F) {
		dir[0] /= dl; dir[1] /= dl; dir[2] /= dl;
	}

	float right[3] = {matrix_view[0][0], matrix_view[1][0], matrix_view[2][0]};
	float up[3] = {matrix_view[0][1], matrix_view[1][1], matrix_view[2][1]};
	float rl = sqrtf(right[0] * right[0] + right[1] * right[1] + right[2] * right[2]);
	float ul = sqrtf(up[0] * up[0] + up[1] * up[1] + up[2] * up[2]);
	if(rl < 0.0001F || ul < 0.0001F)
		return;
	right[0] /= rl; right[1] /= rl; right[2] /= rl;
	up[0] /= ul; up[1] /= ul; up[2] /= ul;

	if(!tess_ready) {
		tesselator_create(&cube_tess, VERTEX_FLOAT, 0, 0);
		tesselator_create(&smoke_tess, VERTEX_FLOAT, 0, 1);
		tess_ready = 1;
	}
	ensure_glow_texture();
	if(!flash_glow_ready)
		return;

	/* Spawn one particle burst per new shot. */
	if(shot != last_spawn_shot[id] || p->weapon != last_spawn_weapon[id]) {
		float fdx = dir[0] * right[0] + dir[1] * right[1] + dir[2] * right[2];
		float fdy = dir[0] * up[0] + dir[1] * up[1] + dir[2] * up[2];
		spawn_burst(prof, p->weapon, id, shot, center, right, up, dir, fdx, fdy);
		last_spawn_shot[id] = shot;
		last_spawn_weapon[id] = p->weapon;
	}

	/* Additive voxel-cube particle pass. */
	tesselator_clear(&cube_tess);
	int drew_particles = render_particles(id, now);

	/* Build drifting muzzle smoke for the local player only: flashes are
	   cheap cube bursts, but smoke is a heavier alpha-blended cloud and is
	   kept off remote players to stay friendly to older machines. */
	int draw_smoke = age < prof->smoke_duration && id == local_player_id;
	if(draw_smoke) {
		tesselator_clear(&smoke_tess);
		float us = age / prof->smoke_duration;
		float smoke_fade = (1.0F - us);
		smoke_fade *= smoke_fade;
		float fwd_x = dir[0] * right[0] + dir[1] * right[1] + dir[2] * right[2];
		float fwd_y = dir[0] * up[0] + dir[1] * up[1] + dir[2] * up[2];
		float fwd_len = hypotf(fwd_x, fwd_y);
		if(fwd_len < 0.15F) {
			fwd_x = 0.0F;
			fwd_y = 0.35F;
		}
		unsigned int sseed = flash_hash((unsigned int)(shot * 1000000.0) ^ 0x51ED270Bu);
		for(int i = 0; i < prof->smoke_puffs; i++) {
			float a = flash_rand(&sseed) * 6.2831853F;
			float sp = prof->smoke_size * (0.8F + flash_rand(&sseed) * 1.8F);
			float travel = age * (0.55F + flash_rand(&sseed) * 0.45F);
			float ox = cosf(a) * sp * travel + fwd_x * travel * 0.85F;
			float oy = sinf(a) * sp * travel + fwd_y * travel * 0.85F + age * 0.22F;
			float size = prof->smoke_size * (0.65F + flash_rand(&sseed) * 1.15F) * (0.55F + us * 1.25F);
			unsigned int col = prof->smoke_color;
			float a_smoke = smoke_fade * (0.35F + flash_rand(&sseed) * 0.40F);
			add_soft_quad_to(&smoke_tess, center, right, up, ox, oy, size, size,
			                 flash_rand(&sseed) * 6.2831853F, col, a_smoke);
		}
	}

	if(drew_particles == 0 && !draw_smoke)
		return;

	/* Draw in world space. Keep depth test on so the gun model occludes the
	   flash/smoke correctly; do not write depth. */
	GLboolean blend_was = glIsEnabled(GL_BLEND);
	GLboolean cull_was = glIsEnabled(GL_CULL_FACE);
	GLboolean depth_was = glIsEnabled(GL_DEPTH_TEST);
	GLboolean depth_mask_was = GL_TRUE;
	glGetBooleanv(GL_DEPTH_WRITEMASK, &depth_mask_was);
	GLint blend_src = GL_SRC_ALPHA, blend_dst = GL_ONE_MINUS_SRC_ALPHA;
	GLint blend_src_a = GL_SRC_ALPHA, blend_dst_a = GL_ONE_MINUS_SRC_ALPHA;
	glGetIntegerv(GL_BLEND_SRC_RGB, &blend_src);
	glGetIntegerv(GL_BLEND_DST_RGB, &blend_dst);
	glGetIntegerv(GL_BLEND_SRC_ALPHA, &blend_src_a);
	glGetIntegerv(GL_BLEND_DST_ALPHA, &blend_dst_a);

	matrix_push(matrix_model);
	matrix_identity(matrix_model);
	matrix_upload();
	glEnable(GL_BLEND);
	glEnable(GL_DEPTH_TEST);
	glDisable(GL_CULL_FACE);
	glDepthMask(GL_FALSE);

	if(drew_particles > 0) {
		glBlendFunc(GL_SRC_ALPHA, GL_ONE);
		glEnable(GL_CULL_FACE);
#ifndef OPENGL_CORE
#if !defined(OPENGL_ES)
		glDisable(GL_TEXTURE_2D);
#endif
#endif
#ifdef GLX_PROGRAMMABLE
		glx_set_team_color(1.0F, 1.0F, 1.0F);
#endif
		if(cube_tess.quad_count > 0)
			tesselator_draw(&cube_tess, 1);
		glDisable(GL_CULL_FACE);
	}

	if(draw_smoke && smoke_tess.quad_count > 0) {
		glDisable(GL_CULL_FACE);
		glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		glActiveTexture(GL_TEXTURE0);
		glBindTexture(GL_TEXTURE_2D, flash_glow.texture_id);
#if !defined(OPENGL_CORE) && !defined(OPENGL_ES)
		glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
		glEnable(GL_TEXTURE_2D);
#endif
#ifdef GLX_PROGRAMMABLE
		glx_set_team_color(1.0F, 1.0F, 1.0F);
#endif
		tesselator_draw(&smoke_tess, 1);
		glBindTexture(GL_TEXTURE_2D, 0);
#if !defined(OPENGL_CORE) && !defined(OPENGL_ES)
		glDisable(GL_TEXTURE_2D);
#endif
	}

	glBlendFuncSeparate((GLenum)blend_src, (GLenum)blend_dst, (GLenum)blend_src_a, (GLenum)blend_dst_a);
	if(!blend_was)
		glDisable(GL_BLEND);
	if(cull_was)
		glEnable(GL_CULL_FACE);
	if(!depth_was)
		glDisable(GL_DEPTH_TEST);
	glDepthMask(depth_mask_was);
	matrix_pop(matrix_model);
	matrix_upload();
}

void muzzleflash_deinit(void) {
	if(tess_ready) {
		tesselator_free(&cube_tess);
		tesselator_free(&smoke_tess);
		tess_ready = 0;
	}
	if(flash_glow_ready) {
		/* flash_glow samples a static pixel buffer, so do not free it. */
		if(flash_glow.texture_id)
			glDeleteTextures(1, &flash_glow.texture_id);
		memset(&flash_glow, 0, sizeof(flash_glow));
		flash_glow_ready = 0;
	}
}
