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

/* The player physics, ported line by line from XRspades' physics (clipbox,
   try_uncrouch, boxclipmove, move_player, reposition_player). The map is
   the horde's columns, read through td_horde_solid; everything else is the
   source's own arithmetic, untouched. */

#include "td_physics.h"
#include "td_horde.h"
#include <math.h>

/* sqrt(2)/2, the diagonal scale, written as the original writes it. */
static const float kDiagonal = 0.70710678118654752440f;

static int h_solid_at(int x, int y, int z) {
	return td_horde_solid(x, y, z);
}

int td_physics_clip_box(float x, float y, float z) {
	int sz;
	if(x < 0.0f || x >= (float)TD_H_W || y < 0.0f || y >= (float)TD_H_H)
		return 1;
	if(z < 0.0f)
		return 0;
	sz = (int)z;
	/* the bedrock layer answers for the one below it, and everything
	   under that is solid - the whole of the game's water behaviour */
	if(sz == 63)
		sz = 62;
	else if(sz >= 64)
		return 1;
	/* x and y are inside the map by the test above, so the truncation
	   here is a floor, as the original's is */
	return h_solid_at((int)x, (int)y, sz);
}

/* The strafe vector: the facing turned ninety degrees in the xy plane,
   then normalised. A facing straight up or down has no xy part to turn and
   the original divides by its length regardless; a reported orientation
   can say anything, so there is a floor on the divisor here. */
static void strafe_vector(const td_physics_body* b, float* sx, float* sy) {
	const float f = sqrtf(b->ori.x * b->ori.x + b->ori.y * b->ori.y);
	if(f < 1e-6f) {
		*sx = 0.0f;
		*sy = 0.0f;
		return;
	}
	*sx = -b->ori.y / f;
	*sy = b->ori.x / f;
}

static void reposition_player(td_physics_body* b) {
	float f;
	b->eye = b->pos;
	/* lastclimb - ftotclk: within a quarter second of a climb the eye is
	   lifted, fading to nothing */
	f = -b->since_climb;
	if(f > -0.25f)
		b->eye.z += (f + 0.25f) / 0.25f;
}

int td_physics_try_uncrouch(td_physics_body* b) {
	const float x1 = b->pos.x + TD_P_HALF_WIDTH, x2 = b->pos.x - TD_P_HALF_WIDTH;
	const float y1 = b->pos.y + TD_P_HALF_WIDTH, y2 = b->pos.y - TD_P_HALF_WIDTH;
	const float z1 = b->pos.z + 2.25f; /* where the feet would go */
	const float z2 = b->pos.z - 1.35f; /* where the head would go */

	/* airborne: nothing to push off, the body simply lowers its feet and
	   stays where it is - this branch does NOT move pos */
	if(b->airborne &&
	   !(td_physics_clip_box(x1, y1, z1) || td_physics_clip_box(x1, y2, z1) ||
	     td_physics_clip_box(x2, y1, z1) || td_physics_clip_box(x2, y2, z1)))
		return 1;

	/* grounded: raise the head, which means pos.z decreases */
	if(!(td_physics_clip_box(x1, y1, z2) || td_physics_clip_box(x1, y2, z2) ||
	     td_physics_clip_box(x2, y1, z2) || td_physics_clip_box(x2, y2, z2))) {
		b->pos.z -= 0.9f;
		b->eye.z -= 0.9f;
		return 1;
	}
	return 0;
}

int td_physics_set_crouch(td_physics_body* b, int want) {
	if(!!want == !!b->crouching)
		return 1;
	if(want) {
		/* the body shrinks upward from the feet, so the hip drops: +z */
		b->pos.z += 0.9f;
		b->eye.z += 0.9f;
		b->crouching = 1;
		return 1;
	}
	if(!td_physics_try_uncrouch(b))
		return 0; /* a ceiling says no */
	b->crouching = 0;
	return 1;
}

/* boxclipmove(), with the body's own dt rather than a global fsynctics. */
static void box_clip_move(td_physics_body* b, const td_physics_input* in,
                          float dt, int* climbed) {
	float f = dt * TD_P_VELOCITY_TO_BLOCKS;
	const float nx = f * b->vel.x + b->pos.x;
	const float ny = f * b->vel.y + b->pos.y;
	float offset, m, nz;
	int climb = 0;

	if(b->crouching) {
		offset = 0.45f;
		m = 0.9f;
	} else {
		offset = 0.9f;
		m = 1.35f;
	}

	nz = b->pos.z + offset;

	/* --- x: the probe on the leading face of the box ------------------- */
	f = (b->vel.x < 0.0f) ? -0.45f : 0.45f;
	{
		float z = m;
		while(z >= -1.36f &&
		      !td_physics_clip_box(nx + f, b->pos.y - 0.45f, nz + z) &&
		      !td_physics_clip_box(nx + f, b->pos.y + 0.45f, nz + z))
			z -= 0.9f;
		if(z < -1.36f) {
			b->pos.x = nx; /* the whole body is clear */
		} else if(!in->crouch && b->ori.z < 0.5f && !in->sprint) {
			/* try again from 0.35, which skips the bottom row of
			   probes: an obstruction only at the feet is a step, and
			   a step is climbable. Looking down, crouching, or
			   sprinting all turn this off */
			z = 0.35f;
			while(z >= -2.36f &&
			      !td_physics_clip_box(nx + f, b->pos.y - 0.45f, nz + z) &&
			      !td_physics_clip_box(nx + f, b->pos.y + 0.45f, nz + z))
				z -= 0.9f;
			if(z < -2.36f) {
				b->pos.x = nx;
				climb = 1;
			} else {
				b->vel.x = 0.0f;
			}
		} else {
			b->vel.x = 0.0f;
		}
	}

	/* --- y -------------------------------------------------------------- */
	f = (b->vel.y < 0.0f) ? -0.45f : 0.45f;
	{
		float z = m;
		while(z >= -1.36f &&
		      !td_physics_clip_box(b->pos.x - 0.45f, ny + f, nz + z) &&
		      !td_physics_clip_box(b->pos.x + 0.45f, ny + f, nz + z))
			z -= 0.9f;
		if(z < -1.36f) {
			b->pos.y = ny;
		} else if(!in->crouch && b->ori.z < 0.5f && !in->sprint && !climb) {
			z = 0.35f;
			while(z >= -2.36f &&
			      !td_physics_clip_box(b->pos.x - 0.45f, ny + f, nz + z) &&
			      !td_physics_clip_box(b->pos.x + 0.45f, ny + f, nz + z))
				z -= 0.9f;
			if(z < -2.36f) {
				b->pos.y = ny;
				climb = 1;
			} else {
				b->vel.y = 0.0f;
			}
		} else if(!climb) {
			b->vel.y = 0.0f;
		}
	}

	/* --- z -------------------------------------------------------------- */
	if(climb) {
		/* a climb is not a jump and does not go through the velocity:
		   the body is moved up a whole block this tick, pays half its
		   horizontal speed, and gravity is skipped entirely */
		b->vel.x *= 0.5f;
		b->vel.y *= 0.5f;
		b->since_climb = 0.0f;
		nz -= 1.0f;
		m = -1.35f;
	} else {
		if(b->vel.z < 0.0f)
			m = -m; /* rising: test the head, not the feet */
		nz += b->vel.z * dt * TD_P_VELOCITY_TO_BLOCKS;
	}

	/* airborne until something under us says otherwise - set before the
	   test, so a body that walks off an edge is airborne on the tick it
	   leaves it */
	b->airborne = 1;

	if(td_physics_clip_box(b->pos.x - 0.45f, b->pos.y - 0.45f, nz + m) ||
	   td_physics_clip_box(b->pos.x - 0.45f, b->pos.y + 0.45f, nz + m) ||
	   td_physics_clip_box(b->pos.x + 0.45f, b->pos.y - 0.45f, nz + m) ||
	   td_physics_clip_box(b->pos.x + 0.45f, b->pos.y + 0.45f, nz + m)) {
		if(b->vel.z >= 0.0f) {
			/* landed. Deep enough and it is water we landed in */
			b->wade = b->pos.z > TD_P_WADE_Z;
			b->airborne = 0;
		}
		b->vel.z = 0.0f;
	} else {
		b->pos.z = nz - offset;
	}

	reposition_player(b);
	*climbed = climb;
}

td_physics_step_result td_physics_step(td_physics_body* b,
                                       const td_physics_input* in, float dt) {
	td_physics_step_result out;
	float f, sx, sy, fell_at;

	out.fall_damage = 0;
	out.landed = 0;
	out.climbed = 0;
	if(dt <= 0.0f) {
		reposition_player(b);
		return out;
	}

	b->since_climb += dt;

	/* the jump: gated here, in the one place that knows, so holding the
	   key does not fly and a caller cannot get it wrong */
	if(in->jump && !b->airborne)
		b->vel.z = TD_P_JUMP_VELOCITY;

	/* acceleration for this tick; one branch wins - these are the
	   source's else-ifs, so an airborne sprinting body accelerates at the
	   airborne rate and a crouching one at the crouch rate */
	f = dt;
	if(b->airborne)
		f *= 0.1f;
	else if(in->crouch)
		f *= 0.3f;
	else if((in->secondary_fire && in->holding_gun) || in->sneak)
		f *= 0.5f;
	else if(in->sprint)
		f *= 1.3f;

	if((in->mf || in->mb) && (in->ml || in->mr))
		f *= kDiagonal;
	/* the pace the caller asks for, a scale on the acceleration */
	f *= in->move_scale;

	strafe_vector(b, &sx, &sy);

	if(in->mf) {
		b->vel.x += b->ori.x * f;
		b->vel.y += b->ori.y * f;
	} else if(in->mb) {
		b->vel.x -= b->ori.x * f;
		b->vel.y -= b->ori.y * f;
	}
	if(in->ml) {
		b->vel.x -= sx * f;
		b->vel.y -= sy * f;
	} else if(in->mr) {
		b->vel.x += sx * f;
		b->vel.y += sy * f;
	}

	/* gravity goes on before the divisor, so terminal velocity falls out
	   of the same line - the original's own comment about the friction
	   is the truth, and the arithmetic is load-bearing anyway */
	f = dt + 1.0f;
	b->vel.z += dt;
	b->vel.z /= f;
	if(b->wade)
		f = dt * 6.0f + 1.0f;
	else if(!b->airborne)
		f = dt * 4.0f + 1.0f;
	b->vel.x /= f;
	b->vel.y /= f;

	fell_at = b->vel.z;
	box_clip_move(b, in, dt, &out.climbed);

	/* landing: a landing that only slowed us and one that hurt are both a
	   landing */
	if(b->vel.z == 0.0f && fell_at > TD_P_FALL_SLOW) {
		b->vel.x *= 0.5f;
		b->vel.y *= 0.5f;
		out.landed = 1;
		if(fell_at > TD_P_FALL_DAMAGE_VELOCITY) {
			const float over = fell_at - TD_P_FALL_DAMAGE_VELOCITY;
			out.fall_damage = (int)(over * over * TD_P_FALL_DAMAGE_SCALAR);
		}
	}
	return out;
}

td_physics_step_result td_physics_advance(td_physics_body* b,
                                          const td_physics_input* in,
                                          float seconds, float* carry) {
	td_physics_step_result out;
	float left = seconds + *carry;
	out.fall_damage = 0;
	out.landed = 0;
	out.climbed = 0;
	while(left >= TD_P_FIXED_STEP) {
		td_physics_step_result r = td_physics_step(b, in, TD_P_FIXED_STEP);
		if(r.fall_damage > out.fall_damage)
			out.fall_damage = r.fall_damage;
		out.landed |= r.landed;
		out.climbed |= r.climbed;
		left -= TD_P_FIXED_STEP;
	}
	*carry = left;
	return out;
}

void td_physics_input_clear(td_physics_input* in) {
	in->mf = in->mb = in->ml = in->mr = 0;
	in->jump = in->crouch = in->sneak = in->sprint = 0;
	in->secondary_fire = 0;
	in->holding_gun = 0;
	in->move_scale = 1.0f;
}
