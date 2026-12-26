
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

#ifndef CAMERACONTROLLER_H
#define CAMERACONTROLLER_H

extern int cameracontroller_bodyview_mode;
extern int cameracontroller_bodyview_player;
extern float cameracontroller_bodyview_zoom;
extern float cameracontroller_gunlag_y; // last_cy minus rendered camera base (viewmodel anchor)

void cameracontroller_reset_spectator_velocity(void);
/* Pool one-shot spectator look deltas for the inertia pipeline (mouse look
   in spectator mode goes through this instead of rotating instantly). */
void cameracontroller_spectator_rotate(float rot_x_delta, float rot_y_delta);

// Get current spectator camera roll angle
float cameracontroller_get_roll(void);

void cameracontroller_death_init(int player, float x, float y, float z);
/* Immediately spectate the player who killed the local player. */
void cameracontroller_spectate_killer(int killer_id);

void cameracontroller_fps(float dt);
void cameracontroller_spectator(float dt);
void cameracontroller_bodyview(float dt);
void cameracontroller_selection(float dt);
void cameracontroller_death(float dt);

void cameracontroller_add_shake(float intensity);
void cameracontroller_add_damage_shake(float intensity);
void cameracontroller_land_dip(float strength);
void cameracontroller_fps_render(void);
void cameracontroller_spectator_render(void);
void cameracontroller_bodyview_render(void);
void cameracontroller_selection_render(void);
void cameracontroller_death_render(void);

#endif
