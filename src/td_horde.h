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

/* The horde's brain, a faithful port of XRspades' Horde (Sources/Training
   at xrs_td): the field the walking dead read, the waves that raise them,
   and the veto that keeps a brick from sealing the last way in.

   The map is one 64-bit word a column, bit z set where the voxel is solid,
   z top-down as the wire and the vxl both speak it. The field is a Dijkstra
   over the standing surfaces (kSurfMax a column, kStandHead open voxels of
   headroom each), one field the legs walk and one the spade would, and the
   same flood answers the veto with a candidate column held out.

   Constants and behaviours match the source exactly, for the coop
   compatibility the mode owes: same prices, same ramps, same chats. */

#ifndef TD_HORDE_H
#define TD_HORDE_H

#include <stdint.h>

#define TD_H_W 512
#define TD_H_H 512
#define TD_H_D 64
#define TD_H_SITES 10
#define TD_H_SURF 4

/* The crossing prices, the source's own knobs. */
#define TD_H_WALK_CLIMB 2      /* a jump, up or down, nothing taller */
#define TD_H_WALK_DROP 5       /* a spawn stands no higher over its ring */
#define TD_H_STAND_HEAD 3      /* the voxels of headroom a floor asks */
#define TD_H_FALL 63          /* the drop the spade's walk may pour off */
#define TD_H_DIG_PENALTY 6     /* steps a block of climb costs the spade */
#define TD_H_LEVEL_SHY 8       /* steps a block of climb or drop costs */
#define TD_H_JUMP_SHY 5        /* steps a two-block tread rides over */
#define TD_H_WALL_SHY 2        /* steps a walled shoulder of a landing costs */
#define TD_H_SPAWN_SEARCH 200  /* rings a corner's anchor may be sought in */
#define TD_H_ROAM_MARGIN 16
#define TD_H_ROAM_PULL 64
#define TD_H_ROOM_HALF 2      /* the clearing a wave is born in, half its side */
#define TD_H_MAX_ZOMBIES 250

enum {
	TD_HORDE_PREP = 0,
	TD_HORDE_WAVE = 1,
	TD_HORDE_INTERMISSION = 2,
	TD_HORDE_VICTORY = 3,
	TD_HORDE_DEFEAT = 4
};

typedef struct {
	int x, y, z;
	double at;
	int corner;
} td_horde_spawn_at;

typedef struct {
	int x, y, z;
} td_horde_cell;

typedef struct {
	int core_x, core_y;
	int core_top_z; /* the marker's own top layer, -1 when unnamed */
	int spawn_x[TD_H_SITES], spawn_y[TD_H_SITES], spawn_z[TD_H_SITES];
	int spawn_named;
	int spawn_count;
	int spawn_point_cap;
	int roam_spawns;
	int wave_count_max;
	int wave_scale;
	int core_hp;
	int core_mend;
	int dig;
	double prep_seconds, intermission_seconds, spawn_interval;
	double wave_safety_seconds, field_period, dig_seconds;
} td_horde_config;

/* One zombie due, born on a floor of its corner's clearing. */

/* The default config, the source's own numbers; the caller moves the core
   and the spawn sites to what the map names. */
void td_horde_config_default(td_horde_config* out);

/* The column loader: called once a column at start, fills the 64-bit
   solidity word (bit z, top-down). Returns 0 to fail the start. */
typedef int (*td_horde_column_fn)(void* ctx, int x, int y, uint64_t* out);

int td_horde_start(const td_horde_config* cfg, td_horde_column_fn load, void* ctx);
void td_horde_stop(void);
int td_horde_running(void);

/* The clock the host runs on (world time, seconds). */
void td_horde_restart(double now);
void td_horde_tick(double now);

/* A block changed: keeps the columns true, stales the field (the debounce
   recomputes it at the field period). */
void td_horde_map_edit(int x, int y, int z, int solid);

/* The core's word moved the column: the field the legs walk turns to
   the new cell at its own next reading, the same debounce an edit of
   the map has. */
void td_horde_move_core(int x, int y, int top_z);

/* The scale the coming wave's size is taken at, in hundredths: the
   host thins a boomer round to its own share while it waits. */
void td_horde_set_wave_scale(int scale);

/* The phases and the counts, as the host reads them. */
int td_horde_phase(void);
int td_horde_wave(void);
int td_horde_core_hp(void);
int td_horde_core_max_hp(void);
void td_horde_add_core_max_hp(int amount);
int td_horde_up(void);
int td_horde_placed(void);
int td_horde_wave_cleared(void);
int td_horde_safety_fired(void);
double td_horde_phase_left(double now);

/* The spawns due: fills out (up to max), returns how many; the walking
   count rises by the same number. */
int td_horde_take_due(td_horde_spawn_at* out, int max, double now);

void td_horde_on_zombie_killed(void);
void td_horde_on_core_damaged(int amount);
/* The host's own take of a wave (the safety net's hand): clears what
   waits, mends the core, moves a Defeat to the Intermission. */
void td_horde_clear_wave(double now);

/* Boss waves: the host sets the boss count of the next wave before it
   starts, and reports the bosses standing every tick - a boss wave
   spawns no walkers of its own and clears only when its bosses are
   down. The corner's own site is the fallback the host spawns the
   bosses at when the scout held no door there. */
void td_horde_ball_wave_next(int balls);
void td_horde_balls_standing(int standing);
int td_horde_spawn_site(int corner, int* x, int* y);

/* The fronts the wave `wave` comes on, and their ranked corners. */
int td_horde_fronts(int wave);
int td_horde_ranked_corner(int rank);
int td_horde_spawn_pool(void);
int td_horde_corner_anchor(int corner, int* x, int* y);

/* The wave's own arithmetic. */
int td_horde_wave_target(int wave);
int td_horde_wave_points(int wave);
int td_horde_wave_pack(int wave);
int td_horde_wave_zombies(int wave);

/* The field's reads. Distances are the walk's steps, -1 unreachable. */
int td_horde_distance(int x, int y);
int td_horde_distance_at(int x, int y, int z);
int td_horde_dig_distance_at(int x, int y, int z);
int td_horde_near_core(int x, int y, int cells);
int td_horde_next_step(int x, int y, int* tx, int* ty);
int td_horde_next_step_foot(int x, int y, int zfoot, int* tx, int* ty, int* tz);
int td_horde_next_dig_step(int x, int y, int zfoot, int* tx, int* ty, int* tz);
int td_horde_ground(int x, int y);
int td_horde_stand_floor(int x, int y);
int td_horde_dig_enabled(void);
double td_horde_dig_seconds(void);
int td_horde_solid(int x, int y, int z);
uint64_t td_horde_column(int x, int y);
int td_horde_surf_count(int x, int y);

/* The hunt field: the same surfaces, the same prices, flooded from the
   person the host names instead of the core - one walk for every hunter,
   as the core field is one walk for every grunt. Follow names the person
   (a flood the moment they take a cell, TD_H_HUNT_REFRESH seconds while
   they hold it, -1 stands the hunt down); step lends the advice the
   press reads, reach the distance the chase and its windows score on. */
#define TD_H_HUNT_REFRESH 1.0
void td_horde_hunt_follow(int px, int py, double now);
int td_horde_hunt_step(int x, int y, int* tx, int* ty);
int td_horde_hunt_reach(int x, int y);

/* The veto: may this block stand, or this line of columns? */
int td_horde_can_build(int x, int y, int z);
int td_horde_can_build_line(const int* xs, const int* ys, int n);

/* The ways in: the walk's own trace, the legs' and the spade's; out is
   filled back to front (the far end first), the length returned, -1 when
   the field is silent there. cap is the caller's buffer. */
int td_horde_trace_route(int x, int y, td_horde_cell* out, int cap);
int td_horde_trace_dig(int x, int y, td_horde_cell* out, int cap);

#endif
