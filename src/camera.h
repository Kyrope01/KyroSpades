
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

#ifndef CAMERA_H
#define CAMERA_H

enum camera_mode {
	CAMERAMODE_SELECTION,
	CAMERAMODE_FPS,
	CAMERAMODE_SPECTATOR,
	CAMERAMODE_BODYVIEW,
	CAMERAMODE_DEATH,
};

#define CAMERA_DEFAULT_FOV 70.0F
#define CAMERA_MAX_FOV 130.0F

extern enum camera_mode camera_mode;

extern float frustum[6][4];
extern float camera_rot_x, camera_rot_y;
extern float camera_crosshair_rot_x, camera_crosshair_rot_y;
extern float camera_muzzle_rot_x, camera_muzzle_rot_y;
extern float camera_x, camera_y, camera_z;
extern float camera_vx, camera_vy, camera_vz;
extern float camera_size;
extern float camera_height;
extern float camera_eye_height;
extern float camera_movement_x, camera_movement_y, camera_movement_z;
extern float camera_speed;

struct Camera_HitType {
	char type;
	float x, y, z, distance;
	int xb, yb, zb;
	unsigned char player_id, player_section;
};

#define CAMERA_HITTYPE_NONE 0
#define CAMERA_HITTYPE_BLOCK 1
#define CAMERA_HITTYPE_PLAYER 2

/* Longest ray that can still reach something the engine actually draws.
   Players and terrain are culled by horizontal distance (render_distance + 2)
   and the map is map_size_y tall, so a shot at the top of the map from the
   ground spans the diagonal of that cylinder. A shorter fixed cap misses
   targets that are clearly visible when shooting at an angle. */
float camera_hit_range(void);

void camera_hit_fromplayer(struct Camera_HitType* hit, int player_id, float range);
void camera_hit(struct Camera_HitType* hit, int exclude_player, float x, float y, float z, float ray_x, float ray_y,
				float ray_z, float range);
/* Terrain-only hit; distance and range are in world units even for a
   non-unit direction. Does not consult or collide with players. */
void camera_hit_terrain(struct Camera_HitType* hit, float x, float y, float z, float ray_x,
                        float ray_y, float ray_z, float range);
void camera_hit_mask(struct Camera_HitType* hit, int exclude_player, float x, float y, float z, float ray_x,
					 float ray_y, float ray_z, float range);

float camera_fov_scaled(float dt);
/* FOV for the viewmodel, from the current camera_fov_scaled() update. Matches
   the world FOV, including the ADS zoom, so the hands zoom with the sights. */
float camera_viewmodel_fov(void);

/* ADS (aim down sights) transition, 0 = hip, 1 = fully aimed, already
   smoothstepped.  Animates both into and out of ADS over 150 ms when the
   "ADS zoom animation" setting is on; snaps otherwise.  Updated once per
   frame by camera_ads_update(). */
extern float camera_ads_progress;       // camera zoom (not while sprinting)
extern float camera_ads_scope_progress; // scope overlay image
void camera_ads_update(float dt);
void camera_ExtractFrustum(void);
unsigned char camera_PointInFrustum(float x, float y, float z);
int camera_CubeInFrustum(float x, float y, float z, float size, float size_y);
int* camera_terrain_pick(unsigned char mode);
int* camera_terrain_pickEx(unsigned char mode, float x, float y, float z, float ray_x, float ray_y, float ray_z);
/* Block-only hit limited to `range` world units: no player hitboxes, no walk
   past the range. For callers that only need "is a wall in the way" (the audio
   occlusion and room probes); returns 1 on a block hit within range. */
int camera_block_hit(struct Camera_HitType* hit, float x, float y, float z, float ray_x, float ray_y, float ray_z,
                     float range);
/* Same as camera_terrain_pick but the ray originates from the local player's
   physics eye (not the rendered camera, which carries view-only bob/lag/dip
   offsets).  Use this for anything gameplay-relevant: block placement, drag,
   color picking, distance readouts. */
int* camera_terrain_pick_local(unsigned char mode);
void camera_local_eye(float* x, float* y, float* z);
/* OpenSpades-style "head inside a block": renders black inside-out cubes for
   solid voxels the camera point is inside of (or within a hair of), so the
   view goes black instead of showing fog or seeing through geometry. */
void camera_inside_block_render(void);
void camera_vector_from_angles(float yaw, float pitch, float* x, float* y, float* z);
void camera_freeaim_reset(void);
void camera_freeaim_update_muzzle(float dt);
/* Weapon recoil: in free aim the kick moves the crosshair (the aim), not the
   view, and stays inside the free-aim deadzone. */
void camera_freeaim_recoil(float yaw_delta, float pitch_delta);
void camera_look_delta(float yaw_delta, float pitch_delta);
void camera_overflow_adjust(void);
void camera_apply(void);
void camera_update(float dt);

#endif
