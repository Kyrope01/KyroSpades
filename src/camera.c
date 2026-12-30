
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

#include <math.h>
#include <string.h>
#include <float.h>

#include "common.h"
#include "cameracontroller.h"
#include "player.h"
#include "map.h"
#include "matrix.h"
#include "camera.h"
#include "config.h"
#include "window.h"
#include "tesselator.h"
#include "glx.h"

enum camera_mode camera_mode = CAMERAMODE_SPECTATOR;

float frustum[6][4];
float camera_rot_x = 2.04F, camera_rot_y = 1.79F;
float camera_crosshair_rot_x = 2.04F, camera_crosshair_rot_y = 1.79F;
float camera_muzzle_rot_x = 2.04F, camera_muzzle_rot_y = 1.79F;
float camera_x = 256.0F, camera_y = 60.0F, camera_z = 256.0F;
float camera_vx, camera_vy, camera_vz;
float camera_size = 0.8F;
float camera_height = 0.8F;
float camera_eye_height = 0.0F;
float camera_movement_x = 0.0F, camera_movement_y = 0.0F, camera_movement_z = 0.0F;
float camera_speed = 32.0F;

#define CAMERA_ADS_ANIM_TIME 0.15F

float camera_ads_progress = 0.0F;
float camera_ads_scope_progress = 0.0F;

static float camera_smoothstep(float x) {
	x = fmaxf(0.0F, fminf(1.0F, x));
	return x * x * (3.0F - 2.0F * x);
}

/* Moves a linear 0..1 value towards 1 while `active` and back to 0 after
   release.  While active it only starts rising once rmb_start is reached,
   which keeps the existing "ADS delayed after item switch/reload" behaviour
   (rmb_start is pushed into the future there).  Because it continues from its
   current value, re-aiming halfway through the zoom-out never jumps. */
static float camera_ads_step(float value, int active, float rmb_start, float dt) {
	if(!settings.ads_zoom_animation)
		return active ? 1.0F : 0.0F;
	if(active) {
		if(window_time() >= rmb_start)
			value += dt / CAMERA_ADS_ANIM_TIME;
	} else {
		value -= dt / CAMERA_ADS_ANIM_TIME;
	}
	return fmaxf(0.0F, fminf(1.0F, value));
}

void camera_ads_update(float dt) {
	static float cam_linear = 0.0F;
	static float scope_linear = 0.0F;

	int render_fpv = (camera_mode == CAMERAMODE_FPS)
		|| ((camera_mode == CAMERAMODE_BODYVIEW || camera_mode == CAMERAMODE_SPECTATOR)
			&& cameracontroller_bodyview_mode);
	int local_id = (camera_mode == CAMERAMODE_FPS) ? local_player_id : cameracontroller_bodyview_player;

	/* No gun, dead, not first person, or invalid player: drop ADS instantly
	   (nothing to animate out of, e.g. switching to the spade). */
	if(!render_fpv || local_id < 0 || local_id >= PLAYERS_MAX || !players[local_id].alive
	   || players[local_id].held_item != TOOL_GUN || !isfinite(dt) || dt < 0.0F) {
		cam_linear = scope_linear = 0.0F;
		camera_ads_progress = camera_ads_scope_progress = 0.0F;
		return;
	}

	struct Player* p = &players[local_id];
	int rmb = p->input.buttons.rmb;
	int cam_active = rmb && (!p->input.keys.sprint || p->input.keys.crouch);

	cam_linear = camera_ads_step(cam_linear, cam_active, p->input.buttons.rmb_start, dt);
	scope_linear = camera_ads_step(scope_linear, cam_active, p->input.buttons.rmb_start, dt);

	camera_ads_progress = camera_smoothstep(cam_linear);
	camera_ads_scope_progress = camera_smoothstep(scope_linear);
}

static float viewmodel_fov;

float camera_viewmodel_fov(void) {
	return viewmodel_fov;
}

float camera_fov_scaled(float dt) {
	int render_fpv = (camera_mode == CAMERAMODE_FPS)
		|| ((camera_mode == CAMERAMODE_BODYVIEW || camera_mode == CAMERAMODE_SPECTATOR)
			&& cameracontroller_bodyview_mode);
	int local_id = (camera_mode == CAMERAMODE_FPS) ? local_player_id : cameracontroller_bodyview_player;

	// Validate local_id before any array access to prevent crashes
	if(local_id >= PLAYERS_MAX || local_id < 0) {
		local_id = -1;
	}

	// Calculate target FOV offset based on sprint and crouch state
	// Only apply FOV changes when in first-person view as the local player
	float target_fov_offset = 0.0F;
	if(!settings.disable_dynamic_fov && camera_mode == CAMERAMODE_FPS && local_id >= 0 && local_id < PLAYERS_MAX && players[local_id].alive) {
		if(players[local_id].input.keys.sprint) {
			target_fov_offset += 20.0F;
		}
		if(players[local_id].input.keys.crouch) {
			target_fov_offset -= 10.0F;
		}
	}

	// Smoothly interpolate current FOV offset towards target (zoom in/out effect)
	static float current_fov_offset = 0.0F;
	float blend = isfinite(dt) && dt > 0.0F ? -expm1f(-5.0F * dt) : 0.0F;
	current_fov_offset += (target_fov_offset - current_fov_offset) * blend;

	float normal_fov = settings.camera_fov + current_fov_offset;
	/* camera_ads_progress is > 0 while aiming AND while animating back out
	   after release, so the zoom-out is as smooth as the zoom-in. */
	float fov = normal_fov;
	if(render_fpv && local_id >= 0 && local_id < PLAYERS_MAX
	   && players[local_id].held_item == TOOL_GUN && players[local_id].alive
	   && camera_ads_progress > 0.0F) {
		float ads_fov = CAMERA_DEFAULT_FOV;
		switch(players[local_id].weapon) {
			case WEAPON_RIFLE: ads_fov = settings.rifle_ads_fov; break;
			case WEAPON_SMG: ads_fov = settings.smg_ads_fov; break;
			case WEAPON_SHOTGUN: ads_fov = settings.shotgun_ads_fov; break;
			default: ads_fov = CAMERA_DEFAULT_FOV; break;
		}
		/* Preserve the existing 2x optical-zoom intent, converting the
		   resulting angle from radians back to degrees. */
		float target_ads_fov = 2.0F * atanf(tanf(ads_fov * PI / 360.0F) / 2.0F) * (180.0F / PI);

		/* Same 150 ms smoothstep as the scope PNG (see camera_ads_update), in
		   both directions.  Progress is 1 when the animation setting is off. */
		fov = normal_fov + (target_ads_fov - normal_fov) * camera_ads_progress;
	}
	/* The viewmodel uses the same zoomed frustum as the world: with iron
	   sights off, the hands and weapon otherwise stayed at the unzoomed FOV
	   while the world narrowed, which reads as the arms not aiming at all. */
	viewmodel_fov = fov;
	return fov;
}

void camera_vector_from_angles(float yaw, float pitch, float* x, float* y, float* z) {
	*x = sinf(yaw) * sinf(pitch);
	*y = cosf(pitch);
	*z = cosf(yaw) * sinf(pitch);
}

static float camera_angle_delta(float a, float b) {
	float d = a - b;
	while(d > PI) d -= DOUBLEPI;
	while(d < -PI) d += DOUBLEPI;
	return d;
}

static float camera_clamp_angle_around(float center, float value, float range) {
	float d = camera_angle_delta(value, center);
	if(d > range) d = range;
	if(d < -range) d = -range;
	return center + d;
}

void camera_freeaim_reset(void) {
	camera_crosshair_rot_x = camera_muzzle_rot_x = camera_rot_x;
	camera_crosshair_rot_y = camera_muzzle_rot_y = camera_rot_y;
}

/* ADS holds the crosshair dead-centre so shots stay precise: free aim is
   suspended while aiming down sights. */
static int camera_freeaim_ads_active(void) {
	if(camera_mode != CAMERAMODE_FPS || local_player_id < 0 || local_player_id >= PLAYERS_MAX)
		return 0;
	struct Player* p = &players[local_player_id];
	return p->alive && p->held_item == TOOL_GUN && p->input.buttons.rmb
		&& (!p->input.keys.sprint || p->input.keys.crouch);
}

void camera_freeaim_update_muzzle(float dt) {
	if(!settings.free_aim || camera_mode != CAMERAMODE_FPS || camera_freeaim_ads_active()) {
		camera_freeaim_reset();
		return;
	}

	/* TigerSpades-style free aim: the visible crosshair moves immediately,
	   while the actual muzzle/shot direction eases into it quickly. */
	const float tau = 0.039F;
	float a = dt / (tau + dt);
	if(a < 0.0F) a = 0.0F;
	if(a > 1.0F) a = 1.0F;
	camera_muzzle_rot_x += camera_angle_delta(camera_crosshair_rot_x, camera_muzzle_rot_x) * a;
	camera_muzzle_rot_y += (camera_crosshair_rot_y - camera_muzzle_rot_y) * a;

	/* Optional: the character slowly turns its view toward the crosshair so the
	   offset closes on its own instead of staying parked off-centre. Off by
	   default; the slider scales the turn rate (1 = base slow speed). */
	if(settings.free_aim_follow && settings.free_aim_follow_speed > 0.01F) {
		const float look_tau = 0.70F / settings.free_aim_follow_speed;
		float la = isfinite(dt) && dt > 0.0F ? -expm1f(-dt / look_tau) : 0.0F;
		camera_rot_x += camera_angle_delta(camera_crosshair_rot_x, camera_rot_x) * la;
		camera_rot_y += (camera_crosshair_rot_y - camera_rot_y) * la;
		camera_overflow_adjust();
	}
}

/* Weapon recoil kick. Without free aim it moves the view, as it always has.
   With free aim the crosshair is the aim point, so the kick goes there and
   the camera stays where the player is looking; the crosshair is held inside
   its deadzone exactly like a mouse movement, so a burst pins the aim at the
   top of the deadzone instead of dragging the whole view up. ADS suspends
   free aim and reseats the crosshair on the camera, so it keeps the old view
   kick. */
void camera_freeaim_recoil(float yaw_delta, float pitch_delta) {
	if(!settings.free_aim || camera_mode != CAMERAMODE_FPS || camera_freeaim_ads_active()) {
		camera_rot_x += yaw_delta;
		camera_rot_y -= pitch_delta;
		camera_overflow_adjust();
		return;
	}
	float h = settings.free_aim_deadzone_h * PI / 180.0F;
	float v = settings.free_aim_deadzone_v * PI / 180.0F;
	if(h < 0.0F) h = 0.0F;
	if(v < 0.0F) v = 0.0F;

	/* An axis with no deadzone leaves the crosshair no room to move, so that
	   axis keeps the plain view kick rather than losing the recoil. */
	if(h > 0.0F) camera_crosshair_rot_x += yaw_delta;
	else camera_rot_x += yaw_delta;
	if(v > 0.0F) camera_crosshair_rot_y -= pitch_delta;
	else camera_rot_y -= pitch_delta;
	camera_overflow_adjust();

	camera_crosshair_rot_x = camera_clamp_angle_around(camera_rot_x, camera_crosshair_rot_x, h);
	camera_crosshair_rot_y = fmaxf(camera_rot_y - v, fminf(camera_rot_y + v, camera_crosshair_rot_y));
	camera_overflow_adjust();
}

void camera_look_delta(float yaw_delta, float pitch_delta) {
	if(settings.free_aim && camera_mode == CAMERAMODE_FPS && !camera_freeaim_ads_active()) {
		camera_crosshair_rot_x -= yaw_delta;
		camera_crosshair_rot_y += pitch_delta;

		float h = settings.free_aim_deadzone_h * PI / 180.0F;
		float v = settings.free_aim_deadzone_v * PI / 180.0F;
		if(h < 0.0F) h = 0.0F;
		if(v < 0.0F) v = 0.0F;

		if(fabsf(camera_angle_delta(camera_crosshair_rot_x, camera_rot_x)) >= h)
			camera_rot_x -= yaw_delta;
		if(fabsf(camera_crosshair_rot_y - camera_rot_y) >= v
		   || (pitch_delta > 0.0F && camera_crosshair_rot_y >= PI - EPSILON)
		   || (pitch_delta < 0.0F && camera_crosshair_rot_y <= EPSILON))
			camera_rot_y += pitch_delta;

		camera_overflow_adjust();
		camera_crosshair_rot_x = camera_clamp_angle_around(camera_rot_x, camera_crosshair_rot_x, h);
		camera_crosshair_rot_y = fmaxf(camera_rot_y - v, fminf(camera_rot_y + v, camera_crosshair_rot_y));
		camera_overflow_adjust();
		return;
	}

	if(camera_mode == CAMERAMODE_SPECTATOR) {
		/* Spectator look goes through the inertia pipeline: deltas are
		   pooled here and cameracontroller_spectator() eases the angular
		   velocity toward them, so the view swings in and glides to a stop
		   like the movement inertia. Sign convention mirrors the direct
		   apply below. */
		cameracontroller_spectator_rotate(-yaw_delta, pitch_delta);
		return;
	}

	camera_rot_x -= yaw_delta;
	camera_rot_y += pitch_delta;
	camera_overflow_adjust();
	camera_freeaim_reset();
}

void camera_overflow_adjust() {
	/* Pitch is measured from up: 0 looks up, PI looks down. Clamp just
	   inside both poles in every mode.
	   Spectator used to allow pitch past the pole ("FPV-style free
	   rotation"): the auto-upright view flip at the pole made screen up
	   and screen right swap sides, so mouse-Y and A/D inverted while the
	   view itself stayed upright. Over-the-pole spectator angles are
	   instead reached with camera roll (drone-style flip), which keeps
	   the input mapping consistent in every orientation. */
	if(camera_rot_y < EPSILON) camera_rot_y = EPSILON;
	if(camera_rot_y > PI - EPSILON) camera_rot_y = PI - EPSILON;
	if(camera_crosshair_rot_y < EPSILON) camera_crosshair_rot_y = EPSILON;
	if(camera_crosshair_rot_y > PI - EPSILON) camera_crosshair_rot_y = PI - EPSILON;
	if(camera_muzzle_rot_y < EPSILON) camera_muzzle_rot_y = EPSILON;
	if(camera_muzzle_rot_y > PI - EPSILON) camera_muzzle_rot_y = PI - EPSILON;

	while(camera_rot_x > DOUBLEPI) camera_rot_x -= DOUBLEPI;
	while(camera_rot_x < 0.0F) camera_rot_x += DOUBLEPI;
	while(camera_crosshair_rot_x > DOUBLEPI) camera_crosshair_rot_x -= DOUBLEPI;
	while(camera_crosshair_rot_x < 0.0F) camera_crosshair_rot_x += DOUBLEPI;
	while(camera_muzzle_rot_x > DOUBLEPI) camera_muzzle_rot_x -= DOUBLEPI;
	while(camera_muzzle_rot_x < 0.0F) camera_muzzle_rot_x += DOUBLEPI;
}

void camera_apply() {
	switch(camera_mode) {
		case CAMERAMODE_FPS: cameracontroller_fps_render(); break;
		case CAMERAMODE_BODYVIEW: cameracontroller_bodyview_render(); break;
		case CAMERAMODE_SPECTATOR: cameracontroller_spectator_render(); break;
		case CAMERAMODE_SELECTION: cameracontroller_selection_render(); break;
		case CAMERAMODE_DEATH: cameracontroller_death_render(); break;
	}
}

void camera_update(float dt) {
	switch(camera_mode) {
		case CAMERAMODE_FPS: cameracontroller_fps(dt); break;
		case CAMERAMODE_BODYVIEW: cameracontroller_bodyview(dt); break;
		case CAMERAMODE_SPECTATOR: cameracontroller_spectator(dt); break;
		case CAMERAMODE_SELECTION: cameracontroller_selection(dt); break;
		case CAMERAMODE_DEATH: cameracontroller_death(dt); break;
	}
}

// Reset spectator camera velocity (call when entering spectator mode)
void cameracontroller_reset_spectator_velocity() {
	extern void cameracontroller_reset_spectator_velocity_impl();
	cameracontroller_reset_spectator_velocity_impl();
}

float camera_hit_range(void) {
	float rd = settings.render_distance + 2.0F;
	return sqrtf(rd * rd + (float)map_size_y * (float)map_size_y);
}

void camera_hit_fromplayer(struct Camera_HitType* hit, int player_id, float range) {
	if(player_id < 0 || player_id >= PLAYERS_MAX) {
		memset(hit, 0, sizeof(*hit));
		hit->distance = FLT_MAX;
		return;
	}
	if(player_id != local_player_id) {
		camera_hit(hit, player_id, players[player_id].physics.eye.x,
				   players[player_id].physics.eye.y + player_height(&players[player_id]),
				   players[player_id].physics.eye.z, players[player_id].orientation.x, players[player_id].orientation.y,
				   players[player_id].orientation.z, range);
	} else {
		float rx, ry, rz;
		if(settings.free_aim)
			camera_vector_from_angles(camera_crosshair_rot_x, camera_crosshair_rot_y, &rx, &ry, &rz);
		else
			camera_vector_from_angles(camera_rot_x, camera_rot_y, &rx, &ry, &rz);
		camera_hit(hit, player_id, players[player_id].physics.eye.x,
				   players[player_id].physics.eye.y + player_height(&players[player_id]),
				   players[player_id].physics.eye.z, rx, ry, rz, range);
	}
}

void camera_hit(struct Camera_HitType* hit, int exclude_player, float x, float y, float z, float ray_x, float ray_y,
				float ray_z, float range) {
	camera_hit_mask(hit, exclude_player, x, y, z, ray_x, ray_y, ray_z, range);
}

static int* camera_terrain_pick_range(unsigned char mode, float x, float y, float z,
                                      float ray_x, float ray_y, float ray_z, float maxdist);

void camera_hit_terrain(struct Camera_HitType* hit, float x, float y, float z, float ray_x,
					 float ray_y, float ray_z, float range) {
	Ray dir = (Ray) {
		.origin.coords = {x, y, z},
		.direction.coords = {ray_x, ray_y, ray_z},
	};

	memset(hit, 0, sizeof(*hit));
	hit->distance = FLT_MAX;
	if(!isfinite(range) || range < 0.0F)
		return;

	int* pos = camera_terrain_pick_range(1, x, y, z, ray_x, ray_y, ray_z, range);
	if(pos != NULL) {
		AABB block = (AABB) {
			.min = {pos[0], pos[1], pos[2]},
			.max = {pos[0] + 1, pos[1] + 1, pos[2] + 1},
		};

		float d;
		if(aabb_intersection_ray(&block, &dir, &d) && d <= range) {
			hit->type = CAMERA_HITTYPE_BLOCK;
			hit->distance = d;
			hit->x = pos[0];
			hit->y = pos[1];
			hit->z = pos[2];
			hit->xb = pos[3];
			hit->yb = pos[4];
			hit->zb = pos[5];
		}
	}

}

/* Compatibility entry point for range-limited block-only probes. */
int camera_block_hit(struct Camera_HitType* hit, float x, float y, float z, float ray_x, float ray_y, float ray_z,
                     float range) {
	if(!isfinite(range) || range <= 0.0F) {
		memset(hit, 0, sizeof(*hit));
		hit->distance = FLT_MAX;
		return 0;
	}
	camera_hit_terrain(hit, x, y, z, ray_x, ray_y, ray_z, range);
	return hit->type == CAMERA_HITTYPE_BLOCK;
}

void camera_hit_mask(struct Camera_HitType* hit, int exclude_player, float x, float y, float z, float ray_x,
                     float ray_y, float ray_z, float range) {
	camera_hit_terrain(hit, x, y, z, ray_x, ray_y, ray_z, range);
	if(!isfinite(range) || range < 0.0F) return;
	Ray dir = (Ray) {
		.origin.coords = {x, y, z},
		.direction.coords = {ray_x, ray_y, ray_z},
	};

	for(int i = 0; i < PLAYERS_MAX; i++) {
		/* The player's origin can lie outside range while a hitbox is inside.
		   Don't reject based on origin distance. */
		if(players[i].connected && players[i].alive && exclude_player != i) {
			struct player_intersection intersects = {0};
			player_collision(players + i, &dir, &intersects);

			float d;
			int type = player_intersection_choose(&intersects, &d);
			if(player_intersection_exists(&intersects) && d <= range && d < hit->distance) {
				hit->type = CAMERA_HITTYPE_PLAYER;
				hit->distance = d;
				hit->x = players[i].pos.x;
				hit->y = players[i].pos.y;
				hit->z = players[i].pos.z;
				hit->player_id = i;
				hit->player_section = type;
			}
		}
	}
}

int* camera_terrain_pick(unsigned char mode) {
	float rx, ry, rz;
	if(settings.free_aim && camera_mode == CAMERAMODE_FPS)
		camera_vector_from_angles(camera_crosshair_rot_x, camera_crosshair_rot_y, &rx, &ry, &rz);
	else
		camera_vector_from_angles(camera_rot_x, camera_rot_y, &rx, &ry, &rz);
	return camera_terrain_pickEx(mode, camera_x, camera_y, camera_z, rx, ry, rz);
}

/* Exact voxel traversal (Amanatides & Woo, "A Fast Voxel Traversal Algorithm
   for Ray Tracing").  Replaces the old BetterSpades DDA, which used an
   error-term heuristic that skipped cells on some rays, mis-identified the
   "previous" (placement) cell, and misbehaved on axis-aligned directions.

   mode 0: returns the last AIR cell before the first solid cell -- the
           position a placed block would occupy.  Returns NULL when the ray
           starts inside solid (there is no air cell to place into) or when
           it leaves the map.
   mode 1: returns the first solid cell (ret[0..2]) plus the air cell before
           it (ret[3..5]).  NULL when the ray leaves the map.
*/
static int* camera_terrain_pick_range(unsigned char mode, float gx0, float gy0, float gz0,
                                      float ray_x, float ray_y, float ray_z, float maxdist) {
	static int ret[6];

	float len = sqrtf(ray_x * ray_x + ray_y * ray_y + ray_z * ray_z);
	if(!isfinite(gx0) || !isfinite(gy0) || !isfinite(gz0) || !isfinite(len)
	   || !isfinite(maxdist) || maxdist < 0.0F || len < 1e-6F)
		return NULL;

	/* Normalize the direction; the old code travelled 128 * |dir| units,
	   which is 128 units along the normalized direction. */
	float dx = ray_x / len;
	float dy = ray_y / len;
	float dz = ray_z / len;

	/* Rays can legitimately start outside the map: a player standing on
	   Babel's heaven platform, or on the top block at the build ceiling,
	   has their eye above map_size_y. Rejecting the start outright made
	   every shot and block pick from there fail ("no damage from heaven",
	   "can't place the top block"). Clip the origin to the map's bounding
	   box and continue along the ray instead. */
	{
		float origin[3] = {gx0, gy0, gz0};
		float dir[3] = {dx, dy, dz};
		float enter = 0.0F;
		float leave = INFINITY;
		for(int i = 0; i < 3; i++) {
			float lo = 0.0F;
			float hi = (i == 0) ? (float)map_size_x : (i == 1 ? (float)map_size_y : (float)map_size_z);
			if(fabsf(dir[i]) < 1e-9F) {
				if(origin[i] < lo || origin[i] >= hi)
					return NULL;
				continue;
			}
			float inv = 1.0F / dir[i];
			float ta = (lo - origin[i]) * inv;
			float tb = (hi - origin[i]) * inv;
			if(ta > tb) {
				float tmp = ta;
				ta = tb;
				tb = tmp;
			}
			if(ta > enter) enter = ta;
			if(tb < leave) leave = tb;
		}
		if(enter > leave || enter > maxdist)
			return NULL;
		if(enter > 0.0F) {
			gx0 = origin[0] + dir[0] * enter;
			gy0 = origin[1] + dir[1] * enter;
			gz0 = origin[2] + dir[2] * enter;
			maxdist -= enter;
			/* Nudge just inside so the entry cell cannot round back onto
			   the outside boundary. */
			gx0 += dir[0] * 1e-4F;
			gy0 += dir[1] * 1e-4F;
			gz0 += dir[2] * 1e-4F;
		}
	}

	int gx = (int)floorf(gx0);
	int gy = (int)floorf(gy0);
	int gz = (int)floorf(gz0);
	/* The clip above can leave the origin exactly ON a map face: when the ray
	   starts on the boundary, enter is 0 and the nudge never runs, and when it
	   enters through a face the slab math can cancel to exactly hi. floorf
	   then rounds that face to map_size, which the loop rejects as outside the
	   map and the shot misses every target -- visible but never damageable.
	   The ray is entering through that face, so start in the cell next to it. */
	if(gx < 0) gx = 0;
	if(gx >= map_size_x) gx = map_size_x - 1;
	if(gy < 0) gy = 0;
	if(gy >= map_size_y) gy = map_size_y - 1;
	if(gz < 0) gz = 0;
	if(gz >= map_size_z) gz = map_size_z - 1;
	int gx_pre = gx, gy_pre = gy, gz_pre = gz;

	float stepx = (dx > 0.0F) ? 1.0F : (dx < 0.0F ? -1.0F : 0.0F);
	float stepy = (dy > 0.0F) ? 1.0F : (dy < 0.0F ? -1.0F : 0.0F);
	float stepz = (dz > 0.0F) ? 1.0F : (dz < 0.0F ? -1.0F : 0.0F);

	/* tMax: distance along the ray until the next voxel boundary per axis.
	   Zero components get +inf so they never win the comparison. */
	float tmaxx = (stepx > 0.0F) ? ((gx + 1 - gx0) / dx) : (stepx < 0.0F ? ((gx - gx0) / dx) : INFINITY);
	float tmaxy = (stepy > 0.0F) ? ((gy + 1 - gy0) / dy) : (stepy < 0.0F ? ((gy - gy0) / dy) : INFINITY);
	float tmaxz = (stepz > 0.0F) ? ((gz + 1 - gz0) / dz) : (stepz < 0.0F ? ((gz - gz0) / dz) : INFINITY);

	float dtx = (dx != 0.0F) ? fabsf(1.0F / dx) : INFINITY;
	float dty = (dy != 0.0F) ? fabsf(1.0F / dy) : INFINITY;
	float dtz = (dz != 0.0F) ? fabsf(1.0F / dz) : INFINITY;

	float t = 0.0F;

	while(t <= maxdist) {
		if(gx < 0 || gx >= map_size_x || gy < 0 || gy >= map_size_y || gz < 0 || gz >= map_size_z)
			return NULL;

		if(mode == 0) {
			if(!map_isair(gx, gy, gz)) {
				/* Starting inside solid: there is no air cell to place into. */
				if(gx_pre == gx && gy_pre == gy && gz_pre == gz)
					return NULL;
				ret[0] = gx_pre;
				ret[1] = gy_pre;
				ret[2] = gz_pre;
				ret[3] = ret[4] = ret[5] = 0;
				return ret;
			}
		} else if(!map_isair(gx, gy, gz)) {
			ret[0] = gx;
			ret[1] = gy;
			ret[2] = gz;
			ret[3] = gx_pre;
			ret[4] = gy_pre;
			ret[5] = gz_pre;
			return ret;
		}

		gx_pre = gx;
		gy_pre = gy;
		gz_pre = gz;

		if(tmaxx < tmaxy && tmaxx < tmaxz) {
			gx += (int)stepx;
			t = tmaxx;
			tmaxx += dtx;
		} else if(tmaxy < tmaxz) {
			gy += (int)stepy;
			t = tmaxy;
			tmaxy += dty;
		} else {
			gz += (int)stepz;
			t = tmaxz;
			tmaxz += dtz;
		}
	}

	return NULL;
}

int* camera_terrain_pickEx(unsigned char mode, float x, float y, float z, float ray_x, float ray_y, float ray_z) {
	return camera_terrain_pick_range(mode, x, y, z, ray_x, ray_y, ray_z, camera_hit_range());
}

void camera_local_eye(float* x, float* y, float* z) {
	*x = players[local_player_id].physics.eye.x;
	*y = players[local_player_id].physics.eye.y + player_height(&players[local_player_id]);
	*z = players[local_player_id].physics.eye.z;
}

int* camera_terrain_pick_local(unsigned char mode) {
	float rx, ry, rz;
	if(settings.free_aim && camera_mode == CAMERAMODE_FPS)
		camera_vector_from_angles(camera_crosshair_rot_x, camera_crosshair_rot_y, &rx, &ry, &rz);
	else
		camera_vector_from_angles(camera_rot_x, camera_rot_y, &rx, &ry, &rz);

	float ox, oy, oz;
	camera_local_eye(&ox, &oy, &oz);
	/* Build picks use the protocol eye transformed to the map-up cell grid.
	   Other local picks retain the visual/gameplay eye height. */
	if(mode == 0)
		oy = players[local_player_id].physics.eye.y + 1.0F;
	return camera_terrain_pickEx(mode, ox, oy, oz, rx, ry, rz);
}

static struct tesselator camera_inside_tess;

void camera_inside_block_render(void) {
	/* Margin (world units) around the camera point.  A solid voxel whose
	   AABB, expanded by this margin, contains the camera gets blacked out.
	   The near plane is 0.1, so 0.12 covers "head poking into a block"
	   without blacking out walls you are merely standing against. */
	const float margin = 0.12F;
	int cx = (int)floorf(camera_x);
	int cy = (int)floorf(camera_y);
	int cz = (int)floorf(camera_z);

	if(!camera_inside_tess.vertices)
		tesselator_create(&camera_inside_tess, VERTEX_FLOAT, 0, 0);
	tesselator_clear(&camera_inside_tess);
	tesselator_set_color(&camera_inside_tess, rgba(0, 0, 0, 255));

	int any = 0;
	for(int dx = -1; dx <= 1; dx++) {
		for(int dy = -1; dy <= 1; dy++) {
			for(int dz = -1; dz <= 1; dz++) {
				int vx = cx + dx, vy = cy + dy, vz = cz + dz;
				if(vx < 0 || vx >= map_size_x || vy < 0 || vy >= map_size_y || vz < 0 || vz >= map_size_z)
					continue;
				if(camera_x < (float)vx - margin || camera_x > (float)(vx + 1) + margin)
					continue;
				if(camera_y < (float)vy - margin || camera_y > (float)(vy + 1) + margin)
					continue;
				if(camera_z < (float)vz - margin || camera_z > (float)(vz + 1) + margin)
					continue;
				if(map_isair(vx, vy, vz))
					continue;

				/* All six faces, culling disabled: seen from inside the
				   voxel the far faces blacken the view; geometry closer
				   than those faces stays visible (depth-tested below). */
				tesselator_addf_cube_face(&camera_inside_tess, CUBE_FACE_X_N, (float)vx, (float)vy, (float)vz, 1.0F);
				tesselator_addf_cube_face(&camera_inside_tess, CUBE_FACE_X_P, (float)vx, (float)vy, (float)vz, 1.0F);
				tesselator_addf_cube_face(&camera_inside_tess, CUBE_FACE_Y_N, (float)vx, (float)vy, (float)vz, 1.0F);
				tesselator_addf_cube_face(&camera_inside_tess, CUBE_FACE_Y_P, (float)vx, (float)vy, (float)vz, 1.0F);
				tesselator_addf_cube_face(&camera_inside_tess, CUBE_FACE_Z_N, (float)vx, (float)vy, (float)vz, 1.0F);
				tesselator_addf_cube_face(&camera_inside_tess, CUBE_FACE_Z_P, (float)vx, (float)vy, (float)vz, 1.0F);
				any = 1;
			}
		}
	}
	if(!any)
		return;

	GLboolean cull_was_on = glIsEnabled(GL_CULL_FACE);
	GLboolean blend_was_on = glIsEnabled(GL_BLEND);
	GLboolean depth_write_was_on;
	GLint depth_func;
	glGetBooleanv(GL_DEPTH_WRITEMASK, &depth_write_was_on);
	glGetIntegerv(GL_DEPTH_FUNC, &depth_func);
#ifndef OPENGL_CORE
	GLboolean texture_was_on = GL_FALSE;
#ifdef OPENGL_ES
	if(gles_version < 2)
#endif
		texture_was_on = glIsEnabled(GL_TEXTURE_2D);
#endif
#ifdef GLX_PROGRAMMABLE
	unsigned int previous_program = glx_current_program();
	if(glx_version)
		glx_use_default_shader();
#endif
	matrix_push(matrix_model);
	matrix_identity(matrix_model);
	matrix_upload();

	glDisable(GL_CULL_FACE);
	glDisable(GL_BLEND);
#ifndef OPENGL_CORE
#ifdef OPENGL_ES
	if(gles_version < 2)
#endif
		glDisable(GL_TEXTURE_2D);
#endif
	glDepthFunc(GL_LEQUAL);
	glDepthMask(GL_TRUE);

	tesselator_draw(&camera_inside_tess, 1);

	glDepthFunc((GLenum)depth_func);
	glDepthMask(depth_write_was_on);
	if(cull_was_on)
		glEnable(GL_CULL_FACE);
	if(blend_was_on)
		glEnable(GL_BLEND);
#ifndef OPENGL_CORE
	if(texture_was_on)
		glEnable(GL_TEXTURE_2D);
#endif
	matrix_pop(matrix_model);
	matrix_upload();
#ifdef GLX_PROGRAMMABLE
	if(glx_version)
		glx_use_program(previous_program);
#endif
}

void camera_ExtractFrustum() {
	float clip[16];
	float t;

	mat4 mvp;
	matrix_load(mvp, matrix_model);
	matrix_multiply(mvp, matrix_view);
	matrix_multiply(mvp, matrix_projection);
	memcpy(clip, (float*)mvp, 16 * sizeof(float));

	/* Extract the numbers for the RIGHT plane */
	frustum[0][0] = clip[3] - clip[0];
	frustum[0][1] = clip[7] - clip[4];
	frustum[0][2] = clip[11] - clip[8];
	frustum[0][3] = clip[15] - clip[12];

	/* Normalize the result */
	t = sqrt(frustum[0][0] * frustum[0][0] + frustum[0][1] * frustum[0][1] + frustum[0][2] * frustum[0][2]);
	frustum[0][0] /= t;
	frustum[0][1] /= t;
	frustum[0][2] /= t;
	frustum[0][3] /= t;

	/* Extract the numbers for the LEFT plane */
	frustum[1][0] = clip[3] + clip[0];
	frustum[1][1] = clip[7] + clip[4];
	frustum[1][2] = clip[11] + clip[8];
	frustum[1][3] = clip[15] + clip[12];

	/* Normalize the result */
	t = sqrt(frustum[1][0] * frustum[1][0] + frustum[1][1] * frustum[1][1] + frustum[1][2] * frustum[1][2]);
	frustum[1][0] /= t;
	frustum[1][1] /= t;
	frustum[1][2] /= t;
	frustum[1][3] /= t;

	/* Extract the BOTTOM plane */
	frustum[2][0] = clip[3] + clip[1];
	frustum[2][1] = clip[7] + clip[5];
	frustum[2][2] = clip[11] + clip[9];
	frustum[2][3] = clip[15] + clip[13];

	/* Normalize the result */
	t = sqrt(frustum[2][0] * frustum[2][0] + frustum[2][1] * frustum[2][1] + frustum[2][2] * frustum[2][2]);
	frustum[2][0] /= t;
	frustum[2][1] /= t;
	frustum[2][2] /= t;
	frustum[2][3] /= t;

	/* Extract the TOP plane */
	frustum[3][0] = clip[3] - clip[1];
	frustum[3][1] = clip[7] - clip[5];
	frustum[3][2] = clip[11] - clip[9];
	frustum[3][3] = clip[15] - clip[13];

	/* Normalize the result */
	t = sqrt(frustum[3][0] * frustum[3][0] + frustum[3][1] * frustum[3][1] + frustum[3][2] * frustum[3][2]);
	frustum[3][0] /= t;
	frustum[3][1] /= t;
	frustum[3][2] /= t;
	frustum[3][3] /= t;

	/* Extract the FAR plane */
	frustum[4][0] = clip[3] - clip[2];
	frustum[4][1] = clip[7] - clip[6];
	frustum[4][2] = clip[11] - clip[10];
	frustum[4][3] = clip[15] - clip[14];

	/* Normalize the result */
	t = sqrt(frustum[4][0] * frustum[4][0] + frustum[4][1] * frustum[4][1] + frustum[4][2] * frustum[4][2]);
	frustum[4][0] /= t;
	frustum[4][1] /= t;
	frustum[4][2] /= t;
	frustum[4][3] /= t;

	/* Extract the NEAR plane */
	frustum[5][0] = clip[3] + clip[2];
	frustum[5][1] = clip[7] + clip[6];
	frustum[5][2] = clip[11] + clip[10];
	frustum[5][3] = clip[15] + clip[14];

	/* Normalize the result */
	t = sqrt(frustum[5][0] * frustum[5][0] + frustum[5][1] * frustum[5][1] + frustum[5][2] * frustum[5][2]);
	frustum[5][0] /= t;
	frustum[5][1] /= t;
	frustum[5][2] /= t;
	frustum[5][3] /= t;
}

unsigned char camera_PointInFrustum(float x, float y, float z) {
	int p;

	for(p = 0; p < 6; p++)
		if(frustum[p][0] * x + frustum[p][1] * y + frustum[p][2] * z + frustum[p][3] <= 0)
			return 0;

	return 1;
}

int camera_CubeInFrustum(float x, float y, float z, float size, float size_y) {
	int p;
	int c;
	int c2 = 0;

	/* The tested AABB is [x-size, x+size] x [y, y+size_y] x [z-size, z+size].
	   Chunks and water tiles pass their real bottom (y = 0), so the bottom
	   corners must use y itself. The old (y - size) extended the cube eight
	   blocks below the terrain and only avoided false culls while no geometry
	   existed underneath y = 0. */
	for(p = 0; p < 6; p++) {
		c = 0;
		if(frustum[p][0] * (x - size) + frustum[p][1] * (y) + frustum[p][2] * (z - size) + frustum[p][3] > 0)
			c++;
		if(frustum[p][0] * (x + size) + frustum[p][1] * (y) + frustum[p][2] * (z - size) + frustum[p][3] > 0)
			c++;
		if(frustum[p][0] * (x - size) + frustum[p][1] * (y + size_y) + frustum[p][2] * (z - size) + frustum[p][3] > 0)
			c++;
		if(frustum[p][0] * (x + size) + frustum[p][1] * (y + size_y) + frustum[p][2] * (z - size) + frustum[p][3] > 0)
			c++;
		if(frustum[p][0] * (x - size) + frustum[p][1] * (y) + frustum[p][2] * (z + size) + frustum[p][3] > 0)
			c++;
		if(frustum[p][0] * (x + size) + frustum[p][1] * (y) + frustum[p][2] * (z + size) + frustum[p][3] > 0)
			c++;
		if(frustum[p][0] * (x - size) + frustum[p][1] * (y + size_y) + frustum[p][2] * (z + size) + frustum[p][3] > 0)
			c++;
		if(frustum[p][0] * (x + size) + frustum[p][1] * (y + size_y) + frustum[p][2] * (z + size) + frustum[p][3] > 0)
			c++;
		if(c == 0)
			return 0;
		if(c == 8)
			c2++;
	}

	return (c2 == 6) ? 2 : 1;
}
