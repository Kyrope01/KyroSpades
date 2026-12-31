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

/* A fast, dense, wind-driven snow storm (client-side, off by default).

   It is the ordinary snow weather turned up: flakes fall ~5x faster, the
   wind drives most of them into steep diagonal streaks and a few nearly
   horizontal, and turbulence changes their direction constantly. There are
   no vortexes; this is meant to read like a real-world blizzard. Small
   camera-facing billboards keep the large particle count cheap. */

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
#include "snowstorm.h"
#include "lighting.h"

#define SNOWSTORM_MAX 10000
#define SNOW_VORTEX_MAX 4
#define SNOW_VORTEX_MOTE_MAX 1400

struct snow_vortex {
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

struct snow_vortex_mote {
	int active;
	int vortex;
	float angle;
	float radius_frac;
	float age, life;
	float size;
	float x, y, z;
	float ground_y;
	float ground_timer;
	int cell_x, cell_z;
	unsigned int color;
};

struct snow_mote {
	float x, y, z;
	float vx, vy, vz;
	float age, life;
	float size;
	float alpha;
	float phase;
	float ground_y;
	float ground_timer;
	int cell_x, cell_z;
	int landed;
	unsigned int color;
};

static struct snow_mote snow[SNOWSTORM_MAX];
static struct snow_vortex snow_vortexes[SNOW_VORTEX_MAX];
static struct snow_vortex_mote snow_vortex_motes[SNOW_VORTEX_MOTE_MAX];
static struct tesselator snow_tess;
static int snow_tess_ready;
static uint32_t snow_rng = 0x85EBCA6Bu;
static float snow_emit_timer;
static float snow_vortex_spawn_timer;
static float snow_vortex_emit_timer;
static float gust_timer = 4.0F;
static float gust_left;
static float gust_duration;
static float gust_strength;
static float gust_angle;
static int snow_was_active;

static unsigned int snow_rand(void) {
	snow_rng ^= snow_rng << 13;
	snow_rng ^= snow_rng >> 17;
	snow_rng ^= snow_rng << 5;
	return snow_rng;
}

static float snow_randf(void) {
	return (float)(snow_rand() & 0xFFFFFFu) / 16777216.0F;
}

static float snow_rand_range(float lo, float hi) {
	return lo + (hi - lo) * snow_randf();
}

static float snow_clamp(float v, float lo, float hi) {
	return v < lo ? lo : (v > hi ? hi : v);
}

static unsigned int snow_fade(unsigned int color, float alpha) {
	unsigned int a = (unsigned int)(snow_clamp(alpha, 0.0F, 1.0F) * 255.0F + 0.5F);
	return (color & 0x00FFFFFFu) | (a << 24);
}

/* Snow is unlit geometry: each flake takes the light at its own position, so a
   night storm is not full daylight white and a flashlight beam lights the
   flakes inside it. */
static unsigned int snow_lit(unsigned int color, float x, float y, float z) {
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

static unsigned int snow_color(void) {
	static const unsigned int colors[4] = {
		rgb(255, 255, 255), rgb(240, 246, 255),
		rgb(226, 237, 252), rgb(249, 251, 255),
	};
	return colors[snow_rand() % 4];
}

static int snow_in_bounds(float x, float z) {
	return x >= 0.0F && x < (float)map_size_x && z >= 0.0F && z < (float)map_size_z;
}

static float snow_wind_angle(void) {
	double t = window_time();
	return (float)(sin(t * 0.14) * 1.05 + sin(t * 0.041 + 0.8) * 0.65);
}

static float snow_wind_strength(void) {
	double t = window_time();
	float base = 10.0F + (float)(sin(t * 0.23) * 4.0 + sin(t * 0.51) * 2.0);
	if(gust_left > 0.0F && gust_duration > 0.0F) {
		float u = 1.0F - gust_left / gust_duration;
		float envelope = sinf((float)M_PI * u);
		envelope = envelope < 0.0F ? 0.0F : powf(envelope, 0.65F);
		base += gust_strength * envelope;
	}
	return base;
}

static void snow_gust_vector(float* gx, float* gz, float* amount) {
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

static void snow_ground_update(struct snow_mote* q, float dt) {
	int cx = (int)q->x, cz = (int)q->z;
	q->ground_timer -= dt;
	if(cx != q->cell_x || cz != q->cell_z || q->ground_timer <= 0.0F) {
		q->cell_x = cx;
		q->cell_z = cz;
		q->ground_timer = snow_rand_range(0.28F, 0.60F);
		if(snow_in_bounds(q->x, q->z))
			q->ground_y = (float)map_height_at(cx, cz) + 1.0F;
		else
			q->ground_y = 1.0F;
	}
}

static void spawn_snow(float px, float pz) {
	/* Spawn all the way to fog distance, but bias the distribution strongly
	   toward the player so the blizzard still looks dense up close. */
	float area = settings.render_distance;
	if(area < 8.0F)
		area = 8.0F;
	float ang = snow_randf() * 6.2831853F;
	float dist = 2.0F + powf(snow_randf(), 1.55F) * (area - 2.0F);
	float x = px + cosf(ang) * dist;
	float z = pz + sinf(ang) * dist;
	if(!snow_in_bounds(x, z))
		return;
	int h = map_height_at((int)x, (int)z);
	float surface = (float)h + 1.0F;
	float y = surface + 1.5F + snow_randf() * 27.0F;
	if(y < 1.0F)
		y = 1.0F;

	for(int i = 0; i < SNOWSTORM_MAX; i++) {
		struct snow_mote* q = &snow[i];
		if(q->age < q->life)
			continue;
		float wang = snow_wind_angle() + snow_rand_range(-0.45F, 0.45F);
		float wstr = snow_wind_strength() * snow_rand_range(0.55F, 1.05F);
		float sideways = snow_rand_range(-5.0F, 5.0F);
		q->x = x;
		q->y = y;
		q->z = z;
		q->vx = cosf(wang) * wstr + sideways;
		q->vz = sinf(wang) * wstr + snow_rand_range(-5.0F, 5.0F);
		/* Ordinary snow falls at ~3-6 blocks/s; this storm is about five
		   times faster, with a share of near-horizontal flakes. */
		if(snow_randf() < 0.16F)
			q->vy = snow_rand_range(1.8F, 5.0F);  /* almost horizontal */
		else
			q->vy = snow_rand_range(14.0F, 30.0F); /* steep, fast fall */
		q->age = 0.0F;
		q->life = snow_rand_range(1.5F, 3.6F);
		q->size = snow_rand_range(0.032F, 0.13F);
		q->alpha = 1.0F;
		q->phase = snow_randf() * 6.2831853F;
		q->ground_y = surface;
		q->ground_timer = 0.0F;
		q->cell_x = (int)x;
		q->cell_z = (int)z;
		q->landed = 0;
		q->color = snow_color();
		return;
	}
}

static void spawn_snow_vortex(float px, float pz) {
	int active = 0;
	for(int i = 0; i < SNOW_VORTEX_MAX; i++)
		active += snow_vortexes[i].active;
	int desired = 1 + (int)(settings.render_distance / 55.0F);
	if(desired > SNOW_VORTEX_MAX)
		desired = SNOW_VORTEX_MAX;
	if(active >= desired)
		return;
	float max_area = settings.render_distance;
	if(max_area > 30.0F)
		max_area = 30.0F;
	if(max_area < 8.0F)
		max_area = 8.0F;
	for(int attempt = 0; attempt < 12; attempt++) {
		float ang = snow_randf() * 6.2831853F;
		float dist = 5.0F + snow_randf() * max_area;
		float x = px + cosf(ang) * dist;
		float z = pz + sinf(ang) * dist;
		if(!snow_in_bounds(x, z) || x < 2.0F || z < 2.0F
		   || x > (float)map_size_x - 2.0F || z > (float)map_size_z - 2.0F)
			continue;
		int h = map_height_at((int)x, (int)z);
		if(!map_isair((int)x, h + 2, (int)z) || !map_isair((int)x, h + 5, (int)z))
			continue;
		for(int i = 0; i < SNOW_VORTEX_MAX; i++) {
			struct snow_vortex* v = &snow_vortexes[i];
			if(v->active)
				continue;
			int referenced = 0;
			for(int j = 0; j < SNOW_VORTEX_MOTE_MAX; j++) {
				if(snow_vortex_motes[j].active && snow_vortex_motes[j].vortex == i) {
					referenced = 1;
					break;
				}
			}
			if(referenced)
				continue;
			float wang = snow_wind_angle();
			float wstr = snow_wind_strength();
			v->active = 1;
			v->x = x;
			v->z = z;
			v->base_y = (float)h + 1.0F;
			v->base_radius = snow_rand_range(0.85F, 1.75F);
			v->height = snow_rand_range(4.0F, 8.5F);
			v->age = 0.0F;
			v->life = snow_rand_range(4.0F, 10.0F);
			v->spin = snow_rand_range(1.4F, 3.0F) * (snow_rand() & 1 ? 1.0F : -1.0F);
			v->phase = snow_randf() * 6.2831853F;
			v->drift_x = cosf(wang) * wstr * snow_rand_range(0.04F, 0.09F);
			v->drift_z = sinf(wang) * wstr * snow_rand_range(0.04F, 0.09F);
			return;
		}
		return;
	}
}

static void spawn_snow_vortex_mote(void) {
	int active_vortexes[SNOW_VORTEX_MAX];
	int count = 0;
	for(int i = 0; i < SNOW_VORTEX_MAX; i++)
		if(snow_vortexes[i].active)
			active_vortexes[count++] = i;
	if(count == 0)
		return;
	int vi = active_vortexes[snow_rand() % (unsigned)count];
	for(int i = 0; i < SNOW_VORTEX_MOTE_MAX; i++) {
		struct snow_vortex_mote* q = &snow_vortex_motes[i];
		if(q->active && q->age < q->life)
			continue;
		q->active = 1;
		q->vortex = vi;
		q->angle = snow_randf() * 6.2831853F;
		q->radius_frac = snow_rand_range(0.38F, 1.10F);
		q->age = 0.0F;
		q->life = snow_rand_range(1.0F, 2.4F);
		q->size = snow_rand_range(0.045F, 0.14F);
		q->ground_y = snow_vortexes[vi].base_y;
		q->ground_timer = 0.0F;
		q->cell_x = (int)snow_vortexes[vi].x;
		q->cell_z = (int)snow_vortexes[vi].z;
		q->color = snow_color();
		return;
	}
}

static void update_snow_vortex_mote_position(struct snow_vortex_mote* q,
                                             struct snow_vortex* v,
                                             double now, float dt) {
	float u = q->age / q->life;
	float t = (float)now;
	float phase = v->phase;
	float cx = v->x + sinf(t * 0.85F + u * 3.4F + phase) * (0.12F + 0.34F * u);
	float cz = v->z + cosf(t * 0.72F + u * 2.8F + phase * 1.3F) * (0.12F + 0.34F * u);
	float taper = powf(u, 0.62F);
	float wobble = 0.80F + 0.20F * sinf(u * 8.5F + phase + t * 1.9F);
	float radius = (v->base_radius * (0.12F + 1.04F * taper) + 0.07F) * wobble * q->radius_frac;
	float angle = q->angle + v->spin * q->age * (1.0F + 0.55F * (1.0F - u));
	float x = cx + cosf(angle) * radius;
	float z = cz + sinf(angle) * radius;
	float y = v->base_y + 0.04F + u * v->height
		+ sinf(angle * 2.0F + t * 2.1F + phase) * 0.10F;
	int cell_x = (int)x, cell_z = (int)z;
	q->ground_timer -= dt;
	if(cell_x != q->cell_x || cell_z != q->cell_z || q->ground_timer <= 0.0F) {
		q->cell_x = cell_x;
		q->cell_z = cell_z;
		q->ground_timer = snow_rand_range(0.30F, 0.60F);
		if(snow_in_bounds(x, z))
			q->ground_y = (float)map_height_at(cell_x, cell_z) + 1.0F;
	}
	if(y < q->ground_y + 0.03F)
		y = q->ground_y + 0.03F;
	q->x = x;
	q->y = y;
	q->z = z;
}

void snowstorm_update(float dt) {
	if(dt <= 0.0F)
		return;
	if(!settings.snow_storm) {
		/* Snow is not drawn when the storm is off; clear leftover flakes once
		   and skip the full-array simulation while disabled. */
		if(snow_was_active) {
			snowstorm_reset();
			snow_was_active = 0;
		}
		return;
	}
	snow_was_active = 1;
	if(!snow_tess_ready) {
		tesselator_create(&snow_tess, VERTEX_FLOAT, 0, 0);
		snow_tess_ready = 1;
		snow_rng ^= (uint32_t)(window_time() * 1000000.0) | 1u;
		gust_timer = snow_rand_range(3.0F, 8.0F);
		snow_vortex_spawn_timer = snow_rand_range(1.2F, 3.0F);
	}

	/* Gusts make the whole storm surge in a slightly different direction. */
	if(gust_left > 0.0F) {
		gust_left -= dt;
		if(gust_left < 0.0F)
			gust_left = 0.0F;
	} else {
		gust_timer -= dt;
		if(gust_timer <= 0.0F) {
			gust_duration = snow_rand_range(1.5F, 4.0F);
			gust_left = gust_duration;
			gust_strength = snow_rand_range(5.0F, 11.0F);
			gust_angle = snow_wind_angle() + snow_rand_range(-0.8F, 0.8F);
			gust_timer = snow_rand_range(6.0F, 14.0F);
		}
	}

	if(settings.snow_storm) {
		snow_emit_timer += dt;
		int emits = 0;
		while(snow_emit_timer >= 0.0005F && emits < 48) {
			snow_emit_timer -= 0.0005F;
			spawn_snow(camera_x, camera_z);
			emits++;
		}
		if(snow_emit_timer > 0.12F)
			snow_emit_timer = 0.12F;

		snow_vortex_spawn_timer -= dt;
		if(snow_vortex_spawn_timer <= 0.0F) {
			spawn_snow_vortex(camera_x, camera_z);
			snow_vortex_spawn_timer = snow_rand_range(2.4F, 5.2F);
		}
		snow_vortex_emit_timer += dt;
		int vemits = 0;
		while(snow_vortex_emit_timer >= 0.0045F && vemits < 24) {
			snow_vortex_emit_timer -= 0.0045F;
			spawn_snow_vortex_mote();
			vemits++;
		}
		if(snow_vortex_emit_timer > 0.12F)
			snow_vortex_emit_timer = 0.12F;
	}

	float gx, gz, ga;
	snow_gust_vector(&gx, &gz, &ga);
	double now = window_time();
	for(int i = 0; i < SNOWSTORM_MAX; i++) {
		struct snow_mote* q = &snow[i];
		if(q->age >= q->life)
			continue;
		q->age += dt;
		if(q->age >= q->life)
			continue;
		if(q->landed)
			continue;
		/* Rapid, chaotic direction changes: each flake gets its own
		   turbulence in three axes plus the global gust. */
		float t = (float)now + q->phase;
		q->vx += (sinf(t * 1.9F + q->y * 0.11F) * 5.5F + gx * 1.2F) * dt;
		q->vz += (cosf(t * 1.7F + q->x * 0.10F) * 5.5F + gz * 1.2F) * dt;
		q->vy += sinf(t * 1.1F + q->z * 0.07F) * 1.35F * dt;
		/* Keep horizontal speed in a plausible storm range. */
		float hs = sqrtf(q->vx * q->vx + q->vz * q->vz);
		float max_hs = 34.0F;
		if(hs > max_hs) {
			q->vx *= max_hs / hs;
			q->vz *= max_hs / hs;
		}
		q->x += q->vx * dt;
		q->y -= q->vy * dt;
		q->z += q->vz * dt;
		if(!snow_in_bounds(q->x, q->z) || q->y < 0.0F) {
			q->age = q->life;
			continue;
		}
		snow_ground_update(q, dt);
		if(q->y <= q->ground_y + 0.04F) {
			/* Collide with the ground/block top and stay there briefly so
			   flakes visibly pile up instead of vanishing on contact. */
			q->y = q->ground_y + 0.04F;
			q->vx = q->vy = q->vz = 0.0F;
			q->landed = 1;
			q->age = 0.0F;
			q->life = snow_rand_range(1.2F, 3.2F);
			q->alpha = 1.0F;
		}
	}

	for(int i = 0; i < SNOW_VORTEX_MAX; i++) {
		struct snow_vortex* v = &snow_vortexes[i];
		if(!v->active)
			continue;
		v->age += dt;
		if(v->age >= v->life || !snow_in_bounds(v->x, v->z)) {
			for(int j = 0; j < SNOW_VORTEX_MOTE_MAX; j++) {
				struct snow_vortex_mote* q = &snow_vortex_motes[j];
				if(q->active && q->vortex == i && q->age < q->life) {
					float rem = q->life - q->age;
					float cap = snow_rand_range(1.0F, 2.0F);
					if(rem > cap)
						q->life = q->age + cap;
				}
			}
			v->active = 0;
			continue;
		}
		float wang = snow_wind_angle();
		float wstr = snow_wind_strength();
		float base_drift_x = cosf(wang) * wstr * 0.055F;
		float base_drift_z = sinf(wang) * wstr * 0.055F;
		float vgx, vgz, vga;
		snow_gust_vector(&vgx, &vgz, &vga);
		base_drift_x += vgx * 0.045F;
		base_drift_z += vgz * 0.045F;
		v->drift_x += (base_drift_x - v->drift_x) * fminf(dt * 0.45F, 1.0F);
		v->drift_z += (base_drift_z - v->drift_z) * fminf(dt * 0.45F, 1.0F);
		v->x += v->drift_x * dt;
		v->z += v->drift_z * dt;
		if(!snow_in_bounds(v->x, v->z)) {
			v->active = 0;
			continue;
		}
		v->base_y = (float)map_height_at((int)v->x, (int)v->z) + 1.0F;
	}

	for(int i = 0; i < SNOW_VORTEX_MOTE_MAX; i++) {
		struct snow_vortex_mote* q = &snow_vortex_motes[i];
		if(!q->active)
			continue;
		if(q->vortex < 0 || q->vortex >= SNOW_VORTEX_MAX) {
			q->active = 0;
			continue;
		}
		q->age += dt;
		if(q->age >= q->life) {
			q->active = 0;
			continue;
		}
		update_snow_vortex_mote_position(q, &snow_vortexes[q->vortex], now, dt);
	}
}

static void snow_add_cube(float x, float y, float z, float side,
                          unsigned int color, float alpha) {
	float bx = x - side * 0.5F, by = y - side * 0.5F, bz = z - side * 0.5F;
	static const float shade[6] = {0.74F, 0.88F, 0.64F, 1.0F, 0.78F, 0.93F};
	color = snow_lit(color, x, y, z);
	for(int f = 0; f < 6; f++) {
		unsigned int c = snow_fade(color, alpha);
		int r = (int)((float)((c >> 0) & 0xFF) * shade[f]);
		int g = (int)((float)((c >> 8) & 0xFF) * shade[f]);
		int b = (int)((float)((c >> 16) & 0xFF) * shade[f]);
		if(r > 255) r = 255;
		if(g > 255) g = 255;
		if(b > 255) b = 255;
		unsigned int shaded = (unsigned int)r | ((unsigned int)g << 8) | ((unsigned int)b << 16);
		tesselator_set_color(&snow_tess, snow_fade(shaded, alpha));
		tesselator_addf_cube_face(&snow_tess, (enum tesselator_cube_face)f, bx, by, bz, side);
	}
}

void snowstorm_render(void) {
	if(!snow_tess_ready || !settings.snow_storm)
		return;
	tesselator_clear(&snow_tess);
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

	int drawn = 0;
	for(int i = 0; i < SNOWSTORM_MAX; i++) {
		struct snow_mote* q = &snow[i];
		if(q->age >= q->life)
			continue;
		float dx = q->x - camera_x, dz = q->z - camera_z;
		if(dx * dx + dz * dz > max_dist_sq)
			continue;
		float alpha = 1.0F;
		/* Elongate fast-falling flakes a little along their screen motion
		   so the steep, windy trajectory reads in the billboard. */
		float sx = q->vx * right[0] + q->vy * right[1] + q->vz * right[2];
		float sy = q->vx * up[0] + q->vy * up[1] + q->vz * up[2];
		float sl = hypotf(sx, sy);
		float rsize = q->size * 0.5F;
		float ex = rsize, ey = rsize;
		if(!q->landed && sl > 0.001F) {
			float st = fminf(2.3F, 1.0F + sl * 0.060F);
			ex = rsize * st;
			ey = rsize / sqrtf(st);
		}
		if(settings.rain_snow_3d) {
			snow_add_cube(q->x, q->y, q->z, q->size * 1.15F, q->color, alpha);
		} else {
			/* Camera-facing billboard, cheap enough for the dense storm. */
			float rx = right[0] * ex, ry = right[1] * ex, rz = right[2] * ex;
			float ux = up[0] * ey, uy = up[1] * ey, uz = up[2] * ey;
			float coords[12] = {
				q->x - rx - ux, q->y - ry - uy, q->z - rz - uz,
				q->x - rx + ux, q->y - ry + uy, q->z - rz + uz,
				q->x + rx + ux, q->y + ry + uy, q->z + rz + uz,
				q->x + rx - ux, q->y + ry - uy, q->z + rz - uz,
			};
			tesselator_set_color(&snow_tess, snow_fade(snow_lit(q->color, q->x, q->y, q->z), alpha));
			tesselator_addf_simple(&snow_tess, coords);
		}
		drawn++;
	}

	for(int i = 0; i < SNOW_VORTEX_MOTE_MAX; i++) {
		struct snow_vortex_mote* q = &snow_vortex_motes[i];
		if(!q->active || q->age >= q->life)
			continue;
		float dx = q->x - camera_x, dz = q->z - camera_z;
		if(dx * dx + dz * dz > max_dist_sq)
			continue;
		float remain = q->life - q->age;
		float alpha = snow_clamp(fminf(1.0F, remain / 0.55F) * fminf(1.0F, q->age / 0.15F), 0.0F, 1.0F);
		if(alpha <= 0.01F)
			continue;
		if(settings.rain_snow_3d) {
			snow_add_cube(q->x, q->y, q->z, q->size * 1.15F, q->color, alpha);
		} else {
			float rsize = q->size * 0.5F;
			float rx = right[0] * rsize, ry = right[1] * rsize, rz = right[2] * rsize;
			float ux = up[0] * rsize, uy = up[1] * rsize, uz = up[2] * rsize;
			float coords[12] = {
				q->x - rx - ux, q->y - ry - uy, q->z - rz - uz,
				q->x - rx + ux, q->y - ry + uy, q->z - rz + uz,
				q->x + rx + ux, q->y + ry + uy, q->z + rz + uz,
				q->x + rx - ux, q->y + ry - uy, q->z + rz - uz,
			};
			tesselator_set_color(&snow_tess, snow_fade(snow_lit(q->color, q->x, q->y, q->z), alpha));
			tesselator_addf_simple(&snow_tess, coords);
		}
		drawn++;
	}

	/* Light cold haze while the storm is blowing. */
	int draw_haze = settings.snow_storm != 0;
	if(drawn == 0 && !draw_haze)
		return;

	GLboolean blend_was = glIsEnabled(GL_BLEND);
	GLboolean depth_was = glIsEnabled(GL_DEPTH_TEST);
	GLboolean cull_was = glIsEnabled(GL_CULL_FACE);
	GLboolean depth_mask_was = GL_TRUE;
	glGetBooleanv(GL_DEPTH_WRITEMASK, &depth_mask_was);
	GLint blend_src = GL_SRC_ALPHA, blend_dst = GL_ONE_MINUS_SRC_ALPHA;
	glGetIntegerv(GL_BLEND_SRC_ALPHA, &blend_src);
	glGetIntegerv(GL_BLEND_DST_ALPHA, &blend_dst);

	if(drawn > 0) {
		matrix_push(matrix_model);
		matrix_identity(matrix_model);
		matrix_upload();
		glEnable(GL_BLEND);
		glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		glDepthMask(GL_FALSE);
		if(settings.rain_snow_3d)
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
		tesselator_draw(&snow_tess, 1);
		glBlendFunc((GLenum)blend_src, (GLenum)blend_dst);
		if(!blend_was)
			glDisable(GL_BLEND);
		glDepthMask(depth_mask_was);
		matrix_pop(matrix_model);
		matrix_upload();
	}

	if(draw_haze) {
		tesselator_clear(&snow_tess);
		float w = (float)settings.window_width;
		float h = (float)settings.window_height;
		float haze = 0.070F + 0.012F * (float)sin(window_time() * 0.31);
		unsigned int bottom = snow_fade(snow_lit(rgb(214, 224, 238), camera_x, camera_y, camera_z) & 0x00FFFFFFu, haze);
		unsigned int top = snow_fade(snow_lit(rgb(238, 244, 252), camera_x, camera_y, camera_z) & 0x00FFFFFFu, haze * 0.78F);
		unsigned int colors[4] = {bottom, bottom, top, top};
		float verts[12] = {
			0.0F, 0.0F, 0.0F,  w, 0.0F, 0.0F,
			w, h, 0.0F,  0.0F, h, 0.0F,
		};
		tesselator_addf(&snow_tess, verts, colors, NULL);
		matrix_push(matrix_projection);
		matrix_push(matrix_view);
		matrix_push(matrix_model);
		matrix_identity(matrix_projection);
		matrix_ortho(matrix_projection, 0.0F, w, 0.0F, h, -1.0F, 1.0F);
		matrix_identity(matrix_view);
		matrix_identity(matrix_model);
		matrix_upload_p();
		matrix_upload();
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
		tesselator_draw(&snow_tess, 1);
		glBlendFunc((GLenum)blend_src, (GLenum)blend_dst);
		if(!blend_was)
			glDisable(GL_BLEND);
		if(depth_was)
			glEnable(GL_DEPTH_TEST);
		if(cull_was)
			glEnable(GL_CULL_FACE);
		glDepthMask(depth_mask_was);
		matrix_pop(matrix_model);
		matrix_pop(matrix_view);
		matrix_pop(matrix_projection);
		matrix_upload_p();
		matrix_upload();
	}
}

void snowstorm_reset(void) {
	memset(snow, 0, sizeof(snow));
	memset(snow_vortexes, 0, sizeof(snow_vortexes));
	memset(snow_vortex_motes, 0, sizeof(snow_vortex_motes));
	snow_emit_timer = 0.0F;
	snow_vortex_emit_timer = 0.0F;
	snow_vortex_spawn_timer = 2.0F;
	gust_timer = 4.0F;
	gust_left = 0.0F;
	gust_duration = 0.0F;
	gust_strength = 0.0F;
	gust_angle = 0.0F;
	snow_was_active = 0;
}

void snowstorm_deinit(void) {
	snowstorm_reset();
	if(snow_tess_ready) {
		tesselator_free(&snow_tess);
		snow_tess_ready = 0;
	}
}
