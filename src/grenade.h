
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

#ifndef GRENADE_H
#define GRENADE_H

/* The Tower Defense faces no player slot holds: the server names its
   boss's projectiles by them, so the client reads the kind by the
   thrower's id. The bolt flies the spitter's spitball and lands a
   pool; the head flies a boomer's head and bursts as a grenade. */
#define GRENADE_THROWER_BOSS_BOLT 254
#define GRENADE_THROWER_BOSS_HEAD 255
/* The RPG's own round, the word the wire speaks with a fuse below
   zero: a straight cruise a block a tick, a light bow to the pull,
   and a burst of air at the range's own end when nothing stands in
   the way. */
#define GRENADE_ROCKET_SPEED 60.0F
#define GRENADE_ROCKET_GRAVITY 0.138F
#define GRENADE_ROCKET_RANGE 300.0F

struct Grenade {
	unsigned char team;
	unsigned char owner_id; /* player who threw it; used for grenade damage-number attribution */
	unsigned char acid; /* a spitter's or the boss's bolt: a pool, not a crater */
	unsigned char head; /* the boss's fury throw: a boomer's head that bursts */
	unsigned char rocket; /* the RPG's round: straight, no bounce, no fuse */
	float fuse_length;
	float created;
	struct Position pos;
	struct Position prev_pos; /* position before the last fixed tick (render interpolation) */
	struct Velocity velocity;
};

void grenade_init(void);
void grenade_deinit(void);
void grenade_add(struct Grenade* g);
void grenade_update(float dt);
void grenade_render(void);

#endif
