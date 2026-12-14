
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

#include "window.h"
#include "particle.h"
#include "matrix.h"
#include "model.h"
#include "sound.h"
#include "grenade.h"
#include "map.h"
#include "entitysystem.h"
#include "player.h"
#include "config.h"
#include "bloodmarks.h"
#include "damagenumbers.h"
#include "camera.h"
#include "cameracontroller.h"
#include "lighting.h"
#include "smoke_ext.h"

struct entity_system grenades;

/* The acid's and the fury's own faces: the spitter's spitball and the
   boss's thrown head, loaded once from the mode's tree at the scale
   the player parts wear. A face the folder does not ship falls back
   to the stock grenade's own shape. The rocket rides its road at a
   quarter of that: the round is a smaller word in flight, three
   quarters off the scale the parts wear. */
static struct kv6_t grenade_acid_model, grenade_head_model,
                   grenade_rocket_model;
static bool grenade_models_tried = false;

/* The spit's own splash: the set's impact sample, loaded once. A
   file the folder does not ship stays an empty buffer, and an empty
   buffer never plays: a missing sample is silence, never a crash. */
static struct Sound_wav grenade_acid_sound;
static bool grenade_sounds_tried = false;

static struct kv6_t* grenade_face(const struct Grenade* g) {
	if(!grenade_models_tried) {
		grenade_models_tried = true;
		kv6_reload(&grenade_acid_model, "TowerDefense/kv6/Player/ZombieSpitter/Grenade.kv6", 0.1F);
		kv6_reload(&grenade_head_model, "TowerDefense/kv6/Boss/Head.kv6", 0.1F);
		kv6_reload(&grenade_rocket_model,
		           "TowerDefense/kv6/WeaponMods/GrenadeRPG/Rocket.kv6",
		           0.025F);
	}
	if(g->head && grenade_head_model.voxels)
		return &grenade_head_model;
	if(g->rocket && grenade_rocket_model.voxels)
		return &grenade_rocket_model;
	if(g->acid && grenade_acid_model.voxels)
		return &grenade_acid_model;
	return &model_grenade;
}

void grenade_deinit(void) {
	entitysys_destroy(&grenades);
}

void grenade_init() {
	entitysys_create(&grenades, sizeof(struct Grenade), 32);
}

void grenade_add(struct Grenade* g) {
	g->created = window_time();
	g->prev_pos = g->pos; /* no interpolation history for a fresh grenade */

	entitysys_add(&grenades, g);
}

static int grenade_clipworld(int x, int y, int z) {
	if(x < 0)
		x += map_size_x;
	if(y < 0)
		y += map_size_z;
	if(x >= map_size_x)
		x -= map_size_x;
	if(y >= map_size_z)
		y -= map_size_z;

	int sz;

	if(z < 0)
		return 0;
	sz = (int)z;
	if(sz == map_size_y - 1)
		sz = map_size_y - 2;
	else if(sz >= map_size_y - 1)
		return 1;
	else if(sz < 0)
		return 0;
	return !map_isair((int)x, (map_size_y - 1) - sz, (int)y);
}

/* The ball's own hide in the round's way, read on the wire's own
   word: the first skin the step crosses, the same bet the server's
   booking took at the release. The centres stand in wire blocks,
   the same axes the move below works in once its swizzle is done. */
static int grenade_rocket_ball_met(const struct Position* from,
                                   const struct Position* to) {
	const int count = smoke_ext_boss_count();
	const float dx = to->x - from->x, dy = to->y - from->y,
	            dz = to->z - from->z;
	const float len2 = dx * dx + dy * dy + dz * dz;
	int k;
	for(k = 0; k < count; ++k) {
		const struct smoke_boss* b = smoke_ext_boss_get(k);
		const float ox = b->x - from->x, oy = b->y - from->y,
		            oz = b->z - from->z;
		const float oc2 = ox * ox + oy * oy + oz * oz;
		float proj, miss2, disc;
		if(oc2 <= 7.84F) /* 2.8F squared: the ball's own hide */
			return 1;
		if(len2 < 1e-12F)
			continue;
		proj = ox * dx + oy * dy + oz * dz;
		if(proj <= 0.0F)
			continue; /* the centre behind the step's start */
		miss2 = oc2 - proj * proj / len2;
		disc = 7.84F - miss2;
		if(disc < 0.0F)
			continue; /* the step passes it by */
		if((proj - sqrtf(disc * len2)) / len2 <= 1.0F)
			return 1;
	}
	return 0;
}

/* The RPG's own flight, the client's own read of the same word the
   server booked: a straight cruise a block a tick with a light bow
   to the pull, no bounce, the first solid cell entered the place
   it goes off - the move undone, the burst left to the fuse - and
   the ball's hide read before the map, the same order the booking
   reads it. */
static int grenade_rocket_move(struct Grenade* g, float dt) {
	struct Position fpos;
	float tmp;
	int met = 0;
	tmp = g->pos.z;
	g->pos.z = 63.0F - g->pos.y;
	g->pos.y = tmp;
	tmp = g->velocity.z;
	g->velocity.z = -g->velocity.y;
	g->velocity.y = tmp;
	fpos = g->pos;
	g->velocity.z += (GRENADE_ROCKET_GRAVITY / 32.0F) * dt;
	g->pos.x += g->velocity.x * dt * 32.0F;
	g->pos.y += g->velocity.y * dt * 32.0F;
	g->pos.z += g->velocity.z * dt * 32.0F;
	if(grenade_rocket_ball_met(&fpos, &g->pos)) {
		g->pos = fpos;
		met = 1;
	} else if(grenade_clipworld((int)floorf(g->pos.x),
	                            (int)floorf(g->pos.y),
	                            (int)floorf(g->pos.z))) {
		g->pos = fpos;
		met = 1;
	}
	tmp = g->pos.y;
	g->pos.y = 63.0F - g->pos.z;
	g->pos.z = tmp;
	tmp = g->velocity.y;
	g->velocity.y = -g->velocity.z;
	g->velocity.z = tmp;
	return met;
}

static int grenade_move(struct Grenade* g, float dt) {
	if(g->rocket)
		return grenade_rocket_move(g, dt);
	float tmp;
	tmp = g->pos.z;
	g->pos.z = 63.0F - g->pos.y;
	g->pos.y = tmp;
	tmp = g->velocity.z;
	g->velocity.z = -g->velocity.y;
	g->velocity.y = tmp;

	struct Position fpos = g->pos; // old position

	// do velocity & gravity (friction is negligible)
	float f = dt * 32.0F;
	g->velocity.z += dt;
	g->pos.x += g->velocity.x * f;
	g->pos.y += g->velocity.y * f;
	g->pos.z += g->velocity.z * f;
	// do rotation
	// FIX ME: Loses orientation after 45 degree bounce off wall
	// if(g->v.x > 0.1f || g->v.x < -0.1f || g->v.y > 0.1f || g->v.y < -0.1f)
	// {
	// f *= -0.5;
	// }
	// make it bounce (accurate)
	int ret = 0;

	int lpx = floor(g->pos.x);
	int lpy = floor(g->pos.y);
	int lpz = floor(g->pos.z);

	if(grenade_clipworld(lpx, lpy, lpz)) { // hit a wall

		ret = 1;
		if(fabs(g->velocity.x) > 0.1F || fabs(g->velocity.y) > 0.1F || fabs(g->velocity.z) > 0.1F)
			ret = 2; // play sound

		int lp2x = floor(fpos.x);
		int lp2y = floor(fpos.y);
		int lp2z = floor(fpos.z);
		if(lpz != lp2z && ((lpx == lp2x && lpy == lp2y) || !grenade_clipworld(lpx, lpy, lp2z)))
			g->velocity.z *= -1;
		else if(lpx != lp2x && ((lpy == lp2y && lpz == lp2z) || !grenade_clipworld(lp2x, lpy, lpz)))
			g->velocity.x *= -1;
		else if(lpy != lp2y && ((lpx == lp2x && lpz == lp2z) || !grenade_clipworld(lpx, lp2y, lpz)))
			g->velocity.y *= -1;
		g->pos = fpos; // set back to old position
		g->velocity.x *= 0.36F;
		g->velocity.y *= 0.36F;
		g->velocity.z *= 0.36F;
	}

	tmp = g->pos.y;
	g->pos.y = 63.0F - g->pos.z;
	g->pos.z = tmp;
	tmp = g->velocity.y;
	g->velocity.y = -g->velocity.z;
	g->velocity.z = tmp;

	return ret;
}

static int grenade_inwater(struct Grenade* g) {
	return g->pos.y < 1.0F;
}

bool grenade_render_single(void* obj, void* user) {
	struct Grenade* g = (struct Grenade*)obj;

	/* partial-tick interpolation: render between previous and current tick */
	float alpha = settings.render_interpolation ? physics_tick_alpha : 1.0F;
	float rx = g->prev_pos.x + (g->pos.x - g->prev_pos.x) * alpha;
	float ry = g->prev_pos.y + (g->pos.y - g->prev_pos.y) * alpha;
	float rz = g->prev_pos.z + (g->pos.z - g->prev_pos.z) * alpha;

	// TODO: position grenade on ground properly
	struct kv6_t* face = grenade_face(g);
	matrix_push(matrix_model);
	matrix_translate(matrix_model, rx,
					 ry + (face->zpiv + face->zsiz * 2) * face->scale, rz);
	/* the round keeps its own nose to the wind: no spin on the
	   rocket, only its own face turned to the road it flies - the
	   same turn any player's front rides on his own gaze - while
	   the grenade's tumble stays the grenade's alone */
	if(!g->rocket) {
		if(fabs(g->velocity.x) > 0.05F || fabs(g->velocity.y) > 0.05F
		   || fabs(g->velocity.z) > 0.05F) {
			/* The tumble axis is the horizontal travel direction turned on its
			   side, so the round rolls as it flies. It collapses to zero when
			   the round has no horizontal motion at all - a straight-up throw,
			   or the moment a wall bounce leaves it vertical - and cglm turns a
			   zero axis into a uniform scale by cos(angle): the grenade then
			   shrank to nothing and mirrored inside out twice a second instead
			   of tumbling. Any horizontal axis tumbles a vertical round the
			   same way, so use a fixed one there. */
			float ax = -g->velocity.z;
			float ay = 0.0F;
			float az = g->velocity.x;
			if(fabsf(ax) < 0.0001F && fabsf(az) < 0.0001F) {
				ax = 1.0F;
				ay = 0.0F;
				az = 0.0F;
			}
			matrix_rotate(matrix_model, -window_time() * 720.0F, ax, ay, az);
		}
	} else {
		float vl = sqrtf(g->velocity.x * g->velocity.x
		                 + g->velocity.y * g->velocity.y
		                 + g->velocity.z * g->velocity.z);
		float ox, oy, oz;
		if(vl > 0.0001F) {
			ox = g->velocity.x / vl;
			oy = g->velocity.y / vl;
			oz = g->velocity.z / vl;
		} else {
			ox = 1.0F;
			oy = 0.0F;
			oz = 0.0F;
		}
		matrix_pointAt(matrix_model, ox, oy, oz);
		matrix_rotate(matrix_model, 90.0F, 0.0F, 1.0F, 0.0F);
		/* the community round's warhead stands on the model's -Z:
		   the kv6 loader trades the file's y for the render's
		   z, so the nose xrs reads on its own -Y rides -Z here -
		   the stand alone flew the tail ahead, the one eighty
		   half turn shows the nose first down the road it flies */
		matrix_rotate(matrix_model, 180.0F, 0.0F, 1.0F, 0.0F);
	}
	matrix_upload();

	kv6_calclight(rx, ry, rz);

	kv6_render(face, g->team);
	matrix_pop(matrix_model);
	return false;
}

void grenade_render() {
	entitysys_iterate(&grenades, NULL, grenade_render_single);
}

bool grenade_update_single(void* obj, void* user) {
	struct Grenade* g = (struct Grenade*)obj;
	float dt = *(float*)user;

	/* snapshot for the partial-tick render interpolation (runs once per
	   fixed 60 Hz physics tick) */
	g->prev_pos = g->pos;

	bool burst = window_time() - g->created > g->fuse_length;
	if(g->rocket) {
		/* the RPG's own round: no fuse burns on the way, the
		   landing is met in flight - the first solid cell or the
		   ball's own hide - and the fuse it keeps is only the
		   range's own span, the burst of air at the end of the
		   road when nothing stood in it */
		if(!burst)
			burst = grenade_rocket_move(g, dt) != 0;
		if(!burst)
			particle_create_wisp(0xFFFFFF, g->pos.x, g->pos.y,
			                      g->pos.z, 0.5F, 3);
	} else if(!burst && grenade_move(g, dt) == 2) {
		sound_create(SOUND_WORLD, &sound_grenade_bounce, g->pos.x,
		             g->pos.y, g->pos.z);
	}
	if(burst) {
		/* The acid lands as a pool, never a crater: no burst, no
		   flash - the wire paints the ground and its beds of vapour
		   on its own. The spit lands quiet, except the impact sound
		   its own pak provides: the sound of steel would imply
		   powder that is not there. */
		if(g->acid) {
			if(!grenade_sounds_tried) {
				grenade_sounds_tried = true;
				sound_load(&grenade_acid_sound, "TowerDefense/wav/AcidSpitImpact.wav", 8.0f, 96.0f);
			}
			sound_create(SOUND_WORLD, &grenade_acid_sound, g->pos.x, g->pos.y, g->pos.z);
			return true;
		}

		/* The fury's thrown head ends in the grenade's whole show,
		   plus a small plume of black smoke over it first - dark and
		   brief, emitted once at the burst and left to rise. The
		   burst below covers the rest, the way any grenade's does. */
		if(g->head)
			particle_create_smoke(0x0F0F0D, g->pos.x, g->pos.y + 0.5F, g->pos.z, 0.55F, 6);

		sound_create(SOUND_WORLD, grenade_inwater(g) ? &sound_explode_water : &sound_explode, g->pos.x, g->pos.y,
					 g->pos.z);

		/* impact thud on the local camera, scaled by proximity */
		if(settings.camera_shake && camera_mode == CAMERAMODE_FPS) {
			float dist = len3D(camera_x - g->pos.x, camera_y - g->pos.y, camera_z - g->pos.z);
			cameracontroller_add_shake(fminf(9.0F / (dist + 2.0F), 1.0F) * 0.7F);
		}
		bool exploded_in_water = grenade_inwater(g);
		/* the RPG own landing is the pared word: one orange bloom
		   where the grenade threw its sixty-four motes, smoke the
		   colour of fire standing in for the whole debris show -
		   the engine's own colours read blue-first, so the fire's
		   red rides the low byte and the orange is 0x0080FF */
		if(g->rocket)
			particle_create_smoke(0x0080FF, g->pos.x, g->pos.y + 0.5F,
			                      g->pos.z, 1.0F, 12);
		else
			particle_create(exploded_in_water ? map_get(g->pos.x, 0, g->pos.z) : 0x505050, g->pos.x, g->pos.y + 1.5F,
						g->pos.z, 20.0F, 1.5F, 64, 0.1F, 0.5F);
		/* A decaying point light survives after the grenade entity is removed,
		   so overlapping explosions can illuminate terrain simultaneously. */
		if(settings.dynamic_lights && settings.flash_lights)
			lighting_add_flash(g->pos.x, g->pos.y + 1.0F, g->pos.z,
						   1.0F, exploded_in_water ? 0.35F : 0.42F,
						   exploded_in_water ? 0.18F : 0.08F,
						   exploded_in_water ? 12.0F : 20.0F,
						   exploded_in_water ? 2.0F : 3.2F, 0.42F);

		/* Blood + damage numbers for anyone caught in the blast, client-side
		   estimate only (server remains authoritative for actual HP). Only
		   evaluated for the local player's own grenade so we don't spam
		   decals/numbers for every explosion happening across the map. */
		if((settings.blood_marks || settings.damage_numbers) && g->owner_id == local_player_id) {
			for(int i = 0; i < PLAYERS_MAX; i++) {
				if(i == g->owner_id || !players[i].connected || !players[i].alive
				   || players[i].team == TEAM_SPECTATOR)
					continue;
				if(players[i].team == players[g->owner_id].team)
					continue; /* no team-based grenade friendly-fire feedback */

				float dx = players[i].physics.eye.x - g->pos.x;
				float dy = players[i].physics.eye.y - g->pos.y;
				float dz = players[i].physics.eye.z - g->pos.z;
				float dist_sqr = dx * dx + dy * dy + dz * dz;

				/* Classic AoS grenade damage falloff: damage = min(4096 / distSqr, 100)
				   within a 16-block cube around the explosion. */
				if(fabsf(dx) >= 16.0F || fabsf(dy) >= 16.0F || fabsf(dz) >= 16.0F)
					continue;

				int dmg = (dist_sqr < 0.01F) ? 100 : (int)fminf(ceilf(4096.0F / dist_sqr), 100.0F);
				if(dmg <= 0)
					continue;

				if(settings.damage_numbers)
					damagenumbers_add(i, dmg, players[i].physics.eye.x, players[i].physics.eye.y,
					                   players[i].physics.eye.z);

				if(settings.blood_marks) {
					float len = len3D(dx, dy, dz);
					if(len > 0.001F)
						bloodmarks_spatter(players[i].physics.eye.x, players[i].physics.eye.y,
						                    players[i].physics.eye.z, (dx / len) * 6.0F, (dy / len) * 6.0F,
						                    (dz / len) * 6.0F, true);
				}
			}
		}

		return true;
	}

	return false;
}

void grenade_update(float dt) {
	entitysys_iterate(&grenades, &dt, grenade_update_single);
}
