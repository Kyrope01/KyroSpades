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

/* The player physics, as the game actually runs it - a faithful port of
   XRspades' physics (Sources/Training at xrs_td), itself a transcription of
   pyspades' world_c.cpp and voxlap's world.c. The Tower Defense server runs
   it for every player and every zombie, to know where a body is between its
   position reports and what a fall does to it.

   Coordinates: x and y across the map, z DOWNWARD, wire and vxl both. A
   falling player's z grows and vel.z > 0 descends. `pos` is what
   PositionData carries: head at pos.z - 1.35, feet at pos.z + 2.25,
   footprint 0.9 x 0.9, and every probe offset a multiple of 0.45.

   The map is read through the horde's columns (td_horde.h), one 64-bit
   word a column, bit z set where the voxel is solid.

   The numbers are not tuned, fitted or estimated: 0.36 for a jump, 0.24
   before a landing slows, 4096 to turn a velocity into hit points. A build
   that rounds any of them off moves differently from every other. */

#ifndef TD_PHYSICS_H
#define TD_PHYSICS_H

/* Landing softer than this costs nothing. Above it the body loses half its
   horizontal speed; above TD_P_FALL_DAMAGE_VELOCITY it loses health too. */
#define TD_P_FALL_SLOW 0.24f
#define TD_P_FALL_DAMAGE_VELOCITY 0.58f
#define TD_P_FALL_DAMAGE_SCALAR 4096.0f

/* The line where a body is in the water rather than on the ground. A height
   and not a map query: a body resting in open sea sits at 61.7496 and one
   standing on a sea floor at 60.6458, so the line falls exactly between
   swimming and paddling. */
#define TD_P_WADE_Z 61.0f

/* Straight up, once. Negative because z grows downward. */
#define TD_P_JUMP_VELOCITY (-0.36f)

/* Velocity is blocks per 1/32 second, the unit voxlap keeps it in. */
#define TD_P_VELOCITY_TO_BLOCKS 32.0f

/* Half the footprint, and the spacing of the body probes. */
#define TD_P_HALF_WIDTH 0.45f
#define TD_P_PROBE_STEP 0.9f

/* The pace this body is stepped at, a scale on its own speed. One for
   everybody unless the store has sold Light feet. */

typedef struct {
	int mf, mb, ml, mr;
	int jump, crouch, sneak, sprint;
	/* secondary_fire arrives in WeaponInput, not the InputData bits, but
	   the physics reads it: the sights slow a body exactly like sneaking.
	   holding_gun is the "is the tool the gun" test. */
	int secondary_fire;
	int holding_gun;
	float move_scale;
} td_physics_input;

typedef struct {
	float x, y, z;
} td_physics_vec3;

typedef struct {
	td_physics_vec3 pos;   /* what PositionData carries, the hip */
	td_physics_vec3 vel;   /* blocks per 1/32s, z downward */
	td_physics_vec3 ori;  /* unit facing; ori.z >= 0.5 disables climbing */

	int crouching; /* the body's state, not the key */
	int airborne;
	int wade;

	/* Seconds since the last ledge climb; the eye trails pos upward for a
	   quarter second after one. */
	float since_climb;

	/* The eye, which is NOT the position. Kept so nothing guesses at it. */
	td_physics_vec3 eye;
} td_physics_body;

typedef struct {
	int fall_damage; /* hit points; the client tells the server in XR, a
	                    server running the body tells itself */
	int landed;      /* a landing that halved the horizontal speed */
	int climbed;     /* went up a ledge rather than onto it */
} td_physics_step_result;

/* One fixed slice, the constant everyone steps at. Leftovers shorter than
   a slice are carried, never run as a short step: friction is per-step and
   does not compose. */
#define TD_P_FIXED_STEP (1.0f / 60.0f)

/* Is the voxel containing this point solid, as far as a body is concerned?
   Off the sides -> yes, the map has walls; z < 0 -> no; z in [63,64) ->
   whatever voxel 62 holds; z >= 64 -> yes. Truncates, as the original does. */
int td_physics_clip_box(float x, float y, float z);

/* Stand up if there is room. Crouching always takes; standing may be
   refused by the ceiling, which leaves the body crouched. */
int td_physics_set_crouch(td_physics_body* b, int want);
int td_physics_try_uncrouch(td_physics_body* b);

/* One step of dt seconds. */
td_physics_step_result td_physics_step(td_physics_body* b,
                                       const td_physics_input* in, float dt);

/* Step the body forward by `seconds` in fixed slices. `carry` is the
   leftover, kept by the caller between ticks. */
td_physics_step_result td_physics_advance(td_physics_body* b,
                                          const td_physics_input* in,
                                          float seconds, float* carry);

/* Convenience: an input with nothing held, scale one. */
void td_physics_input_clear(td_physics_input* in);

#endif
