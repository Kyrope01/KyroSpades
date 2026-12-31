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

/* Dust storm weather (client-side, off by default).

   A dense but cheap effect:
   - Many small sandy dust motes are camera-facing billboards (one quad
     each); only the few larger motes are drawn as cubes.
   - A low layer of dust hugs the terrain and creeps along the wind; the
     upper layer blows faster with stronger gusts.
   - Dust devils are warped, tapering funnels that drift across the ground,
     last 5-15 seconds and lift spiralling columns of dust.
   - Particles query the column height under them as they move so they sit
     on or rise over terrain instead of clipping through blocks.
   - A volumetric sandy haze tint is applied to the scene and fog while the
     storm is active.
   The fixed particle budget keeps the effect bounded on older machines. */

#include <math.h>
#include <stdint.h>
#include <string.h>

#include "common.h"
#include "camera.h"
#include "config.h"
#include "glx.h"
#include "map.h"
#include "matrix.h"
#include "player.h"
#include "tesselator.h"
#include "window.h"
#include "duststorm.h"
#include "lighting.h"

#define DUST_MOTE_MAX 5000
#define DUST_VORTEX_MAX 6
#define DUST_VORTEX_MOTE_MAX 2500
#define DUST_BILLBOARD_SIZE 0.105F

struct dust_mote {
	float x, y, z;
	float vx, vy, vz;
	float age, life;
	float size;
	float alpha;
	float ground_y;
	float ground_timer;
	int cell_x, cell_z;
	unsigned char low_layer;
	unsigned int color;
};

struct dust_vortex {
	int active;
	float x, z;
	float base_y;
	float base_radius;
	float height;
	float age, life;
	float spin;
	float phase;
	float drift_x, drift_z;
};

struct vortex_mote {
	int active;
	int vortex;
	int detached;
	float angle;
	float radius_frac;
	float age, life;
	float size;
	float alpha;
	float x, y, z;
	float vx, vy, vz;
	float ground_y;
	float ground_timer;
	int cell_x, cell_z;
	unsigned int color;
};

static struct dust_mote motes[DUST_MOTE_MAX];
static struct dust_vortex vortexes[DUST_VORTEX_MAX];
static struct vortex_mote vortex_motes[DUST_VORTEX_MOTE_MAX];

static struct tesselator dust_bill_tess;
static struct tesselator dust_cube_tess;
static int dust_tess_ready;
static uint32_t dust_rng = 0x9E3779B9u;
static float mote_emit_timer;
static float vortex_spawn_timer;
static float vortex_emit_timer;
/* Occasional strong wind gusts: a short boost of speed and extra wind-force
   direction that lifts and drives the dust much faster for a few seconds. */
static float gust_timer = 5.0F;       /* time until the next gust */
static float gust_left;               /* seconds remaining in the active gust */
static float gust_duration;           /* total duration of the active gust */
static float gust_strength;           /* peak strength of this gust */
static float gust_angle;              /* direction of this gust */
static int dust_was_active;           /* particles from the previous frame need clearing */

static unsigned int dust_rand(void) {
	dust_rng ^= dust_rng << 13;
	dust_rng ^= dust_rng >> 17;
	dust_rng ^= dust_rng << 5;
	return dust_rng;
}

static float dust_randf(void) {
	return (float)(dust_rand() & 0xFFFFFFu) / 16777216.0F;
}

static float dust_rand_range(float lo, float hi) {
	return lo + (hi - lo) * dust_randf();
}

static float dust_clamp(float v, float lo, float hi) {
	return v < lo ? lo : (v > hi ? hi : v);
}

static unsigned int dust_fade(unsigned int color, float alpha) {
	unsigned int a = (unsigned int)(dust_clamp(alpha, 0.0F, 1.0F) * 255.0F + 0.5F);
	return (color & 0x00FFFFFFu) | (a << 24);
}

/* Dust is unlit geometry: the mote takes the light at its own position, so a
   night storm is dark instead of daylight sand and a flashlight beam lights
   the dust it passes through. */
static unsigned int dust_lit(unsigned int color, float x, float y, float z) {
	float light = lighting_particle_light(x, y, z);
	if(!(light > 0.0F)) light = 0.0F;
	if(light > 1.5F) light = 1.5F;
	int r = (int)((float)((color >> 0) & 0xFF) * light);
	int g = (int)((float)((color >> 8) & 0xFF) * light);
	int b = (int)((float)((color >> 16) & 0xFF) * light);
	if(r > 255) r = 255;
	if(g > 255) g = 255;
	if(b > 255) b = 255;
	return (color & 0xFF000000u) | ((unsigned int)b << 16) | ((unsigned int)g << 8)
		| (unsigned int)r;
}

/* Colours are packed low-byte-red, matching the renderer's vertex colours.
   The palette spans pale sand, warm dust, dry earth and a little grey grit. */
static unsigned int dust_palette_color(void) {
	static const unsigned int colors[8] = {
		rgb(224, 192, 138), rgb(201, 164, 107), rgb(177, 139, 88), rgb(216, 178, 122),
		rgb(156, 121, 77), rgb(212, 181, 138), rgb(168, 137, 96), rgb(194, 165, 116),
	};
	return colors[dust_rand() % 8];
}

static void dust_origin(float* x, float* y, float* z) {
	*x = camera_x;
	*y = camera_y;
	*z = camera_z;
}

static int dust_in_bounds(float x, float z) {
	return x >= 0.0F && x < (float)map_size_x && z >= 0.0F && z < (float)map_size_z;
}

static float dust_wind_angle(void) {
	double t = window_time();
	return (float)(sin(t * 0.13) * 0.95 + sin(t * 0.037 + 1.7) * 0.55);
}

static float dust_wind_strength(void) {
	double t = window_time();
	float base = 2.6F + (float)(sin(t * 0.21) * 1.1 + sin(t * 0.47) * 0.55);
	if(gust_left > 0.0F && gust_duration > 0.0F) {
		float u = 1.0F - gust_left / gust_duration;
		float envelope = sinf((float)M_PI * u);
		envelope = envelope < 0.0F ? 0.0F : powf(envelope, 0.65F);
		base += gust_strength * envelope;
	}
	return base;
}

static void dust_gust_vector(float* gx, float* gz, float* amount) {
	if(gust_left <= 0.0F || gust_duration <= 0.0F) {
		*gx = 0.0F;
		*gz = 0.0F;
		*amount = 0.0F;
		return;
	}
	float u = 1.0F - gust_left / gust_duration;
	float envelope = sinf((float)M_PI * u);
	envelope = envelope < 0.0F ? 0.0F : powf(envelope, 0.65F);
	*gx = cosf(gust_angle) * gust_strength * envelope;
	*gz = sinf(gust_angle) * gust_strength * envelope;
	*amount = envelope;
}

/* Sample the ground under one mote occasionally. This keeps the per-frame
   terrain queries bounded while still stopping particles clipping through
   terrain as they blow across it. */
static void mote_ground_update(struct dust_mote* q, float dt) {
	int cx = (int)q->x, cz = (int)q->z;
	q->ground_timer -= dt;
	if(cx != q->cell_x || cz != q->cell_z || q->ground_timer <= 0.0F) {
		q->cell_x = cx;
		q->cell_z = cz;
		q->ground_timer = dust_rand_range(0.28F, 0.62F);
		if(dust_in_bounds(q->x, q->z))
			q->ground_y = (float)map_height_at(cx, cz) + 1.0F;
		else
			q->ground_y = 1.0F;
	}
}

static void spawn_mote(float px, float py, float pz) {
	/* Spawn all the way to fog distance, biased heavily toward the player
	   so nearby dust stays thick while distance still fills the view. */
	float area = settings.render_distance;
	if(area < 8.0F)
		area = 8.0F;
	float ang = dust_randf() * 6.2831853F;
	float dist = 1.5F + powf(dust_randf(), 1.55F) * (area - 1.5F);
	float x = px + cosf(ang) * dist;
	float z = pz + sinf(ang) * dist;
	if(!dust_in_bounds(x, z))
		return;

	int h = map_height_at((int)x, (int)z);
	float surface = (float)h + 1.0F;
	int low = dust_randf() < 0.46F;
	float y;
	if(low)
		y = surface + 0.05F + dust_randf() * dust_randf() * 1.25F;
	else
		y = surface + 0.25F + dust_randf() * dust_randf() * 13.0F;
	if(y < 1.0F)
		y = 1.0F;

	for(int i = 0; i < DUST_MOTE_MAX; i++) {
		struct dust_mote* q = &motes[i];
		if(q->age < q->life)
			continue;
		float wang = dust_wind_angle();
		float wstr = dust_wind_strength();
		q->x = x;
		q->y = y;
		q->z = z;
		if(low) {
			/* Ground dust creeps along the wind, with a little sideways
			   drift and turbulence, staying close to the terrain. */
			float sp = wstr * dust_rand_range(0.18F, 0.52F);
			q->vx = cosf(wang) * sp + dust_rand_range(-0.35F, 0.35F);
			q->vy = dust_rand_range(-0.03F, 0.10F);
			q->vz = sinf(wang) * sp + dust_rand_range(-0.35F, 0.35F);
			q->life = dust_rand_range(2.6F, 6.2F);
			q->size = dust_rand_range(0.035F, 0.095F);
			q->alpha = 0.7F;
			q->low_layer = 1;
		} else {
			/* Airborne dust is faster, larger and more gusty. */
			float sp = wstr * dust_rand_range(0.85F, 1.55F);
			q->vx = cosf(wang) * sp + dust_rand_range(-2.1F, 2.1F);
			q->vy = dust_rand_range(-0.30F, 1.20F);
			q->vz = sinf(wang) * sp + dust_rand_range(-2.1F, 2.1F);
			q->life = dust_rand_range(1.4F, 4.2F);
			q->size = dust_rand_range(0.032F, 0.145F);
			q->alpha = 0.7F;
			q->low_layer = 0;
		}
		q->age = 0.0F;
		q->ground_y = surface;
		q->ground_timer = 0.0F;
		q->cell_x = (int)x;
		q->cell_z = (int)z;
		q->color = dust_palette_color();
		return;
	}
}

static void spawn_vortex(float px, float pz) {
	int active = 0;
	for(int i = 0; i < DUST_VORTEX_MAX; i++)
		active += vortexes[i].active;
	int desired = 1 + (int)(settings.render_distance / 40.0F);
	if(desired < 1)
		desired = 1;
	if(desired > DUST_VORTEX_MAX)
		desired = DUST_VORTEX_MAX;
	if(active >= desired)
		return;

	float area = settings.render_distance;
	if(area < 8.0F)
		area = 8.0F;
	for(int attempt = 0; attempt < 14; attempt++) {
		float ang = dust_randf() * 6.2831853F;
		float dist = 7.0F + sqrtf(dust_randf()) * area;
		float x = px + cosf(ang) * dist;
		float z = pz + sinf(ang) * dist;
		if(!dust_in_bounds(x, z) || x < 2.0F || z < 2.0F
		   || x > (float)map_size_x - 2.0F || z > (float)map_size_z - 2.0F)
			continue;
		int h = map_height_at((int)x, (int)z);
		if(!map_isair((int)x, h + 2, (int)z) || !map_isair((int)x, h + 5, (int)z))
			continue;
		for(int i = 0; i < DUST_VORTEX_MAX; i++) {
			struct dust_vortex* v = &vortexes[i];
			if(v->active)
				continue;
			int referenced = 0;
			for(int j = 0; j < DUST_VORTEX_MOTE_MAX; j++) {
				if(vortex_motes[j].active && vortex_motes[j].vortex == i) {
					referenced = 1;
					break;
				}
			}
			if(referenced)
				continue;
			float wang = dust_wind_angle();
			float wstr = dust_wind_strength();
			v->active = 1;
			v->x = x;
			v->z = z;
			v->base_y = (float)h + 1.0F;
			v->base_radius = dust_rand_range(0.95F, 2.15F);
			v->height = dust_rand_range(5.5F, 12.0F);
			v->age = 0.0F;
			v->life = dust_rand_range(5.0F, 15.0F);
			v->spin = dust_rand_range(1.25F, 2.85F) * (dust_rand() & 1 ? 1.0F : -1.0F);
			v->phase = dust_randf() * 6.2831853F;
			v->drift_x = cosf(wang) * wstr * dust_rand_range(0.045F, 0.095F);
			v->drift_z = sinf(wang) * wstr * dust_rand_range(0.045F, 0.095F);
			return;
		}
		return;
	}
}

static void spawn_vortex_mote(void) {
	int active_vortexes[DUST_VORTEX_MAX];
	int count = 0;
	for(int i = 0; i < DUST_VORTEX_MAX; i++)
		if(vortexes[i].active)
			active_vortexes[count++] = i;
	if(count == 0)
		return;
	int vi = active_vortexes[dust_rand() % (unsigned)count];
	for(int i = 0; i < DUST_VORTEX_MOTE_MAX; i++) {
		struct vortex_mote* q = &vortex_motes[i];
		if(q->active && q->age < q->life)
			continue;
		q->active = 1;
		q->vortex = vi;
		q->detached = 0;
		q->vx = q->vy = q->vz = 0.0F;
		q->angle = dust_randf() * 6.2831853F;
		q->radius_frac = dust_rand_range(0.40F, 1.12F);
		q->age = 0.0F;
		q->life = dust_rand_range(1.2F, 2.7F);
		q->size = dust_rand_range(0.045F, 0.16F);
		q->alpha = 0.7F;
		q->color = dust_palette_color();
		q->ground_y = vortexes[vi].base_y;
		q->ground_timer = 0.0F;
		q->cell_x = (int)vortexes[vi].x;
		q->cell_z = (int)vortexes[vi].z;
		return;
	}
}

static void update_mote_collision(struct dust_mote* q, float dt) {
	mote_ground_update(q, dt);
	float floor = q->ground_y + q->size * 0.5F + 0.02F;
	if(q->y < q->ground_y - 0.5F) {
		/* The column rose well above the mote: it would be inside terrain.
		   Retire it instead of letting it clip through. */
		q->age = q->life;
		return;
	}
	if(q->y < floor) {
		q->y = floor;
		if(q->vy < 0.0F)
			q->vy = 0.08F;
	}
}

static void update_vortex_mote_position(struct vortex_mote* q, struct dust_vortex* v,
                                        double now, float dt) {
	float u = q->age / q->life;
	float t = (float)now;
	float phase = v->phase;
	/* Warped funnel: a narrow, tapering tail at the ground opening into a
	   broad dust funnel at the top. The whole column meanders and its wall
	   wobbles as it rises. */
	float cx = v->x + sinf(t * 0.85F + u * 3.4F + phase) * (0.15F + 0.42F * u);
	float cz = v->z + cosf(t * 0.72F + u * 2.8F + phase * 1.3F) * (0.15F + 0.42F * u);
	float taper = powf(u, 0.62F);
	float wobble = 0.80F + 0.20F * sinf(u * 8.5F + phase + t * 1.9F);
	float radius = (v->base_radius * (0.12F + 1.04F * taper) + 0.08F) * wobble * q->radius_frac;
	float angle = q->angle + v->spin * q->age * (1.0F + 0.55F * (1.0F - u));
	float x = cx + cosf(angle) * radius;
	float z = cz + sinf(angle) * radius;
	float y = v->base_y + 0.04F + u * v->height
		+ sinf(angle * 2.0F + t * 2.1F + phase) * 0.12F;

	int cell_x = (int)x, cell_z = (int)z;
	q->ground_timer -= dt;
	if(cell_x != q->cell_x || cell_z != q->cell_z || q->ground_timer <= 0.0F) {
		q->cell_x = cell_x;
		q->cell_z = cell_z;
		q->ground_timer = dust_rand_range(0.30F, 0.60F);
		if(dust_in_bounds(x, z))
			q->ground_y = (float)map_height_at(cell_x, cell_z) + 1.0F;
	}
	float floor = q->ground_y + 0.03F;
	if(y < floor)
		y = floor;
	q->x = x;
	q->y = y;
	q->z = z;
}

void duststorm_update(float dt) {
	if(dt <= 0.0F)
		return;
	if(!settings.dust_storm) {
		/* Nothing is drawn when the storm is off; drop leftover particles
		   once and skip the full-array simulation while disabled. */
		if(dust_was_active) {
			duststorm_reset();
			dust_was_active = 0;
		}
		return;
	}
	dust_was_active = 1;
	if(!dust_tess_ready) {
		tesselator_create(&dust_bill_tess, VERTEX_FLOAT, 0, 0);
		tesselator_create(&dust_cube_tess, VERTEX_FLOAT, 0, 0);
		dust_tess_ready = 1;
		dust_rng ^= (uint32_t)(window_time() * 1000000.0) | 1u;
		vortex_spawn_timer = dust_rand_range(0.75F, 2.0F);
	}

	float px, py, pz;
	dust_origin(&px, &py, &pz);
	int spawning = settings.dust_storm != 0;

	/* Random gusts: every 7-17 seconds a 1.4-4.2 second burst of stronger
	   wind hits the whole storm. */
	if(gust_left > 0.0F) {
		gust_left -= dt;
		if(gust_left < 0.0F)
			gust_left = 0.0F;
	} else {
		gust_timer -= dt;
		if(gust_timer <= 0.0F) {
			gust_duration = dust_rand_range(1.4F, 4.2F);
			gust_left = gust_duration;
			gust_strength = dust_rand_range(1.8F, 3.2F);
			gust_angle = dust_wind_angle() + dust_rand_range(-0.75F, 0.75F);
			gust_timer = dust_rand_range(7.0F, 17.0F);
			log_debug("Dust storm: a strong gust rises (%.1fs)", (double)gust_duration);
		}
	}

	if(spawning) {
		mote_emit_timer += dt;
		/* Dense dust: ~260 new motes per second, capped per update so a
		   long frame does not dump a huge burst at once. */
		int emits = 0;
		while(mote_emit_timer >= 0.0011F && emits < 40) {
			mote_emit_timer -= 0.0011F;
			spawn_mote(px, py, pz);
			emits++;
		}
		if(mote_emit_timer > 0.2F)
			mote_emit_timer = 0.2F;

		vortex_spawn_timer -= dt;
		if(vortex_spawn_timer <= 0.0F) {
			spawn_vortex(px, pz);
			vortex_spawn_timer = dust_rand_range(2.0F, 4.5F);
		}
		vortex_emit_timer += dt;
		int vemits = 0;
		while(vortex_emit_timer >= 0.0022F && vemits < 28) {
			vortex_emit_timer -= 0.0022F;
			spawn_vortex_mote();
			vemits++;
		}
		if(vortex_emit_timer > 0.15F)
			vortex_emit_timer = 0.15F;
	}

	double now = window_time();
	for(int i = 0; i < DUST_MOTE_MAX; i++) {
		struct dust_mote* q = &motes[i];
		if(q->age >= q->life)
			continue;
		q->age += dt;
		if(q->age >= q->life)
			continue;
		float swirl = sinf(q->z * 0.21F + (float)now * 0.85F);
		float swirl2 = cosf(q->x * 0.19F + (float)now * 0.70F);
		float accel = q->low_layer ? 0.45F : 1.55F;
		q->vx += swirl * accel * dt;
		q->vz += swirl2 * accel * dt;
		q->vy += (sinf(q->x * 0.17F + q->z * 0.13F + (float)now) * 0.45F - 0.06F) * dt;
		q->x += q->vx * dt;
		q->y += q->vy * dt;
		q->z += q->vz * dt;
		float gust_x, gust_z, gust_amount;
		dust_gust_vector(&gust_x, &gust_z, &gust_amount);
		if(gust_amount > 0.0F) {
			float push = q->low_layer ? 0.55F : 1.75F;
			q->x += gust_x * push * dt;
			q->z += gust_z * push * dt;
			q->y += gust_amount * (q->low_layer ? 0.18F : 0.42F) * dt;
		}
		if(!dust_in_bounds(q->x, q->z)) {
			q->age = q->life;
			continue;
		}
		if(q->y < 0.0F) {
			q->age = q->life;
			continue;
		}
		update_mote_collision(q, dt);
	}

	for(int i = 0; i < DUST_VORTEX_MAX; i++) {
		struct dust_vortex* v = &vortexes[i];
		if(!v->active)
			continue;
		v->age += dt;
		if(v->age >= v->life || !dust_in_bounds(v->x, v->z)) {
			/* Give surviving funnel particles a short lingering fade while
			   they keep spiralling instead of popping out of existence. */
			for(int j = 0; j < DUST_VORTEX_MOTE_MAX; j++) {
				struct vortex_mote* q = &vortex_motes[j];
				if(q->active && q->vortex == i && q->age < q->life) {
					float rem = q->life - q->age;
					float cap = dust_rand_range(1.2F, 2.2F);
					if(rem > cap)
						q->life = q->age + cap;
				}
			}
			v->active = 0;
			continue;
		}
		float wang = dust_wind_angle();
		float wstr = dust_wind_strength();
		float base_drift_x = cosf(wang) * wstr * 0.065F;
		float base_drift_z = sinf(wang) * wstr * 0.065F;
		float gx, gz, ga;
		dust_gust_vector(&gx, &gz, &ga);
		base_drift_x += gx * 0.050F;
		base_drift_z += gz * 0.050F;
		v->drift_x += (base_drift_x - v->drift_x) * fminf(dt * 0.45F, 1.0F);
		v->drift_z += (base_drift_z - v->drift_z) * fminf(dt * 0.45F, 1.0F);
		v->x += v->drift_x * dt;
		v->z += v->drift_z * dt;
		if(!dust_in_bounds(v->x, v->z)) {
			v->active = 0;
			continue;
		}
		v->base_y = (float)map_height_at((int)v->x, (int)v->z) + 1.0F;
	}

	for(int i = 0; i < DUST_VORTEX_MOTE_MAX; i++) {
		struct vortex_mote* q = &vortex_motes[i];
		if(!q->active)
			continue;
		if(q->vortex < 0 || q->vortex >= DUST_VORTEX_MAX) {
			q->active = 0;
			continue;
		}
		q->age += dt;
		if(q->age >= q->life) {
			q->active = 0;
			continue;
		}
		update_vortex_mote_position(q, &vortexes[q->vortex], now, dt);
	}
}

static void add_dust_cube(struct tesselator* tess, float x, float y, float z,
                          float side, unsigned int color, float alpha) {
	float base_x = x - side * 0.5F;
	float base_y = y - side * 0.5F;
	float base_z = z - side * 0.5F;
	static const float shade[6] = {0.74F, 0.88F, 0.62F, 1.0F, 0.78F, 0.93F};
	color = dust_lit(color, x, y, z);
	for(int f = 0; f < 6; f++) {
		unsigned int c = dust_fade(color, alpha);
		int r = (int)((float)((c >> 0) & 0xFF) * shade[f]);
		int g = (int)((float)((c >> 8) & 0xFF) * shade[f]);
		int b = (int)((float)((c >> 16) & 0xFF) * shade[f]);
		if(r > 255) r = 255;
		if(g > 255) g = 255;
		if(b > 255) b = 255;
		unsigned int shaded = (unsigned int)r | ((unsigned int)g << 8) | ((unsigned int)b << 16);
		tesselator_set_color(tess, dust_fade(shaded, alpha));
		tesselator_addf_cube_face(tess, (enum tesselator_cube_face)f,
		                          base_x, base_y, base_z, side);
	}
}

static void add_dust_billboard(struct tesselator* tess, float x, float y, float z,
                               float size, unsigned int color, float alpha,
                               const float* right, const float* up) {
	float rx = right[0] * size, ry = right[1] * size, rz = right[2] * size;
	float ux = up[0] * size, uy = up[1] * size, uz = up[2] * size;
	float coords[12] = {
		x - rx - ux, y - ry - uy, z - rz - uz,
		x - rx + ux, y - ry + uy, z - rz + uz,
		x + rx + ux, y + ry + uy, z + rz + uz,
		x + rx - ux, y + ry - uy, z + rz - uz,
	};
	tesselator_set_color(tess, dust_fade(dust_lit(color, x, y, z), alpha));
	tesselator_addf_simple(tess, coords);
}

static void draw_dust_quads(struct tesselator* tess, int cubes) {
	if(tess->quad_count == 0)
		return;
	GLboolean cull_was = glIsEnabled(GL_CULL_FACE);
	if(cubes)
		glEnable(GL_CULL_FACE);
	else
		glDisable(GL_CULL_FACE);
#ifndef OPENGL_CORE
#if !defined(OPENGL_ES)
	glDisable(GL_TEXTURE_2D);
	glDisable(GL_LIGHTING);
#endif
#endif
#ifdef GLX_PROGRAMMABLE
	glx_set_team_color(1.0F, 1.0F, 1.0F);
#endif
	tesselator_draw(tess, 1);
	if(cull_was)
		glEnable(GL_CULL_FACE);
	else
		glDisable(GL_CULL_FACE);
}

void duststorm_render(void) {
	if(!dust_tess_ready || !settings.dust_storm)
		return;
	tesselator_clear(&dust_bill_tess);
	tesselator_clear(&dust_cube_tess);
	float max_dist = settings.render_distance;
	float max_dist_sq = max_dist * max_dist;

	float right[3] = {matrix_view[0][0], matrix_view[1][0], matrix_view[2][0]};
	float up[3] = {matrix_view[0][1], matrix_view[1][1], matrix_view[2][1]};
	float rl = sqrtf(right[0] * right[0] + right[1] * right[1] + right[2] * right[2]);
	float ul = sqrtf(up[0] * up[0] + up[1] * up[1] + up[2] * up[2]);
	if(rl < 0.0001F || ul < 0.0001F)
		return;
	right[0] /= rl; right[1] /= rl; right[2] /= rl;
	up[0] /= ul; up[1] /= ul; up[2] /= ul;

	for(int i = 0; i < DUST_MOTE_MAX; i++) {
		struct dust_mote* q = &motes[i];
		if(q->age >= q->life)
			continue;
		float dx = q->x - camera_x, dz = q->z - camera_z;
		if(dx * dx + dz * dz > max_dist_sq)
			continue;
		float alpha = 0.7F;
		if(settings.rain_snow_3d)
			add_dust_cube(&dust_cube_tess, q->x, q->y, q->z,
			              q->size * 1.15F, q->color, alpha);
		else
			add_dust_billboard(&dust_bill_tess, q->x, q->y, q->z,
			                   q->size * 0.5F, q->color, alpha, right, up);
	}

	for(int i = 0; i < DUST_VORTEX_MOTE_MAX; i++) {
		struct vortex_mote* q = &vortex_motes[i];
		if(!q->active || q->age >= q->life)
			continue;
		if(q->vortex < 0 || q->vortex >= DUST_VORTEX_MAX)
			continue;
		float dx = q->x - camera_x, dz = q->z - camera_z;
		if(dx * dx + dz * dz > max_dist_sq)
			continue;
		float remain = q->life - q->age;
		float fade_len = fmaxf(0.55F, q->life * 0.5F);
		float fade = fminf(1.0F, remain / fade_len) * fminf(1.0F, q->age / 0.18F);
		float alpha = 0.7F * fmaxf(0.0F, fminf(1.0F, fade));
		if(alpha <= 0.01F)
			continue;
		if(settings.rain_snow_3d)
			add_dust_cube(&dust_cube_tess, q->x, q->y, q->z,
			              q->size * 1.15F, q->color, alpha);
		else
			add_dust_billboard(&dust_bill_tess, q->x, q->y, q->z,
			                   q->size * 0.5F, q->color, alpha, right, up);
	}

	/* Volumetric dust haze pass: a subtle sandy veil over the world, varying
	   gently with wind and time. Draw it after the particles. */
	float haze_alpha = 0.105F + 0.020F * (float)sin(window_time() * 0.37)
		+ 0.010F * (float)sin(window_time() * 0.83 + 1.1);
	if(haze_alpha < 0.04F)
		haze_alpha = 0.04F;
	/* temporary orthographic overlay is built after the particle passes */

	if(dust_bill_tess.quad_count > 0 || dust_cube_tess.quad_count > 0) {
		GLboolean blend_was = glIsEnabled(GL_BLEND);
		GLboolean depth_mask_was = GL_TRUE;
		glGetBooleanv(GL_DEPTH_WRITEMASK, &depth_mask_was);
		GLint blend_src = GL_SRC_ALPHA, blend_dst = GL_ONE_MINUS_SRC_ALPHA;
		glGetIntegerv(GL_BLEND_SRC_ALPHA, &blend_src);
		glGetIntegerv(GL_BLEND_DST_ALPHA, &blend_dst);

		matrix_push(matrix_model);
		matrix_identity(matrix_model);
		matrix_upload();
		glEnable(GL_BLEND);
		glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		glDepthMask(GL_FALSE);
		draw_dust_quads(&dust_bill_tess, 0);
		draw_dust_quads(&dust_cube_tess, 1);
		glBlendFunc((GLenum)blend_src, (GLenum)blend_dst);
		if(!blend_was)
			glDisable(GL_BLEND);
		glDepthMask(depth_mask_was);
		matrix_pop(matrix_model);
		matrix_upload();
	}

	/* Screen-space dust veil; it makes the air itself feel dusty and is
	   always drawn while the storm is enabled even if particles were culled. */
	{
		tesselator_clear(&dust_bill_tess);
		float w = (float)settings.window_width;
		float h = (float)settings.window_height;
		unsigned int bottom = dust_fade(dust_lit(rgb(201, 166, 116), camera_x, camera_y, camera_z) & 0x00FFFFFFu, haze_alpha);
		unsigned int top = dust_fade(dust_lit(rgb(222, 196, 154), camera_x, camera_y, camera_z) & 0x00FFFFFFu, haze_alpha * 0.72F);
		unsigned int colors[4] = {bottom, bottom, top, top};
		/* tesselator_addf expects four vertices; the last two share the
		   gradient's upper colour. */
		float verts[12] = {
			0.0F, 0.0F, 0.0F,  w, 0.0F, 0.0F,
			w, h, 0.0F,  0.0F, h, 0.0F,
		};
		tesselator_addf(&dust_bill_tess, verts, colors, NULL);

		GLboolean blend_was = glIsEnabled(GL_BLEND);
		GLboolean depth_was = glIsEnabled(GL_DEPTH_TEST);
		GLboolean depth_mask_was = GL_TRUE;
		glGetBooleanv(GL_DEPTH_WRITEMASK, &depth_mask_was);
		GLint blend_src = GL_SRC_ALPHA, blend_dst = GL_ONE_MINUS_SRC_ALPHA;
		glGetIntegerv(GL_BLEND_SRC_ALPHA, &blend_src);
		glGetIntegerv(GL_BLEND_DST_ALPHA, &blend_dst);

		matrix_push(matrix_projection);
		matrix_push(matrix_view);
		matrix_push(matrix_model);
		matrix_identity(matrix_projection);
		matrix_ortho(matrix_projection, 0.0F, w, 0.0F, h, -1.0F, 1.0F);
		matrix_identity(matrix_view);
		matrix_identity(matrix_model);
		matrix_upload_p();
		matrix_upload();
		GLboolean cull_was = glIsEnabled(GL_CULL_FACE);
		glDisable(GL_DEPTH_TEST);
		glDisable(GL_CULL_FACE);
		glEnable(GL_BLEND);
		glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		glDepthMask(GL_FALSE);
#ifndef OPENGL_CORE
#if !defined(OPENGL_ES)
		glDisable(GL_TEXTURE_2D);
		glDisable(GL_LIGHTING);
#endif
#endif
#ifdef GLX_PROGRAMMABLE
		glx_set_team_color(1.0F, 1.0F, 1.0F);
#endif
		tesselator_draw(&dust_bill_tess, 1);
		glBlendFunc((GLenum)blend_src, (GLenum)blend_dst);
		if(!blend_was)
			glDisable(GL_BLEND);
		if(depth_was)
			glEnable(GL_DEPTH_TEST);
		if(cull_was)
			glEnable(GL_CULL_FACE);
		else
			glDisable(GL_CULL_FACE);
		glDepthMask(depth_mask_was);
		matrix_pop(matrix_model);
		matrix_pop(matrix_view);
		matrix_pop(matrix_projection);
		matrix_upload_p();
		matrix_upload();
	}
}

void duststorm_reset(void) {
	memset(motes, 0, sizeof(motes));
	memset(vortexes, 0, sizeof(vortexes));
	memset(vortex_motes, 0, sizeof(vortex_motes));
	mote_emit_timer = 0.0F;
	vortex_emit_timer = 0.0F;
	vortex_spawn_timer = 1.5F;
	gust_timer = 5.0F;
	gust_left = 0.0F;
	gust_duration = 0.0F;
	gust_strength = 0.0F;
	gust_angle = 0.0F;
	dust_was_active = 0;
}

void duststorm_deinit(void) {
	duststorm_reset();
	if(dust_tess_ready) {
		tesselator_free(&dust_bill_tess);
		tesselator_free(&dust_cube_tess);
		dust_tess_ready = 0;
	}
}
