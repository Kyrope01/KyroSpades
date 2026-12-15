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

/* The horde's brain, the body of it - a port of XRspades' Horde.cpp, the
   same prices, the same waves, the same words, so a town defended against
   one server stands against the other. The comments here are about the
   how; td_horde.h holds the what. */

#include "td_horde.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define TD_H_UNREACHABLE (-1)
#define TD_H_CELLS (TD_H_W * TD_H_H)

/* The map, the surfaces, and the three fields: the legs' own, the spade's,
   and the veto's candidate word. */
static uint64_t* h_cols = NULL;
static int16_t* h_surf_z = NULL;
static int8_t* h_surf_n = NULL;
static int32_t *h_dist = NULL, *h_dig_dist = NULL, *h_veto_dist = NULL;
/* The hunt field: the same surfaces, flooded from the person the host
   names instead of the core. One walk for every hunter. */
static int32_t* h_hunt_dist = NULL;
static int h_hunt_x = -1, h_hunt_y = -1;
static double h_hunt_at = -1e9;
static int32_t *h_heap_d = NULL, *h_heap_s = NULL;
static int h_heap_n = 0, h_heap_cap = 0;
static int h_on = 0;

static td_horde_config h_cfg;

static int h_phase = TD_HORDE_PREP, h_wave = 0, h_up = 0, h_placed = 0, h_core_hp = 0;
static double h_phase_until = 0.0, h_deadline = -1.0, h_field_at = 0.0;
static int h_net_fired = 0, h_dirty = 0, h_scouted = 0;
static int h_ball_next = 0; /* boss count of the next wave, set by the host */
static int h_ball_now = 0;  /* boss count of the running wave */
static int h_hold = 0;     /* bosses the host reports standing; the wave does
                              not clear while one still stands */

static int h_anchor_x[TD_H_SITES], h_anchor_y[TD_H_SITES], h_anchor_z[TD_H_SITES];
static int h_rank[TD_H_SITES], h_roam_x[TD_H_SITES], h_roam_y[TD_H_SITES];
static int h_lot[TD_H_SITES], h_lot_n = 0, h_lot_wave = -1;

static td_horde_spawn_at h_pending[TD_H_MAX_ZOMBIES];
static int h_pending_n = 0;

static uint64_t h_rng = 0x2545F4914F6CDD1DULL;

static uint64_t h_rand(void) {
	uint64_t x = h_rng;
	x ^= x << 13;
	x ^= x >> 7;
	x ^= x << 17;
	h_rng = x;
	return x;
}

static double h_bits01(void) {
	return (double)(h_rand() >> 11) * (1.0 / 9007199254740992.0);
}

static int h_cell(int x, int y) {
	return y * TD_H_W + x;
}

void td_horde_config_default(td_horde_config* out) {
	if(!out)
		return;
	memset(out, 0, sizeof(*out));
	out->core_x = 256;
	out->core_y = 256;
	out->core_top_z = -1;
	{
		static const int sx[TD_H_SITES] = {32, 479, 32, 479, 181, 330, 181, 330, 32, 479};
		static const int sy[TD_H_SITES] = {32, 32, 479, 479, 32, 32, 479, 479, 255, 255};
		for(int c = 0; c < TD_H_SITES; ++c) {
			out->spawn_x[c] = sx[c];
			out->spawn_y[c] = sy[c];
			out->spawn_z[c] = -1;
		}
	}
	out->spawn_named = 0;
	out->spawn_count = TD_H_SITES;
	out->spawn_point_cap = TD_H_SITES;
	out->roam_spawns = 0;
	out->wave_count_max = 0;
	out->wave_scale = 100;
	out->core_hp = 150;
	out->core_mend = 25;
	out->dig = 1;
	out->prep_seconds = 20.0;
	out->intermission_seconds = 12.0;
	out->spawn_interval = 0.25;
	out->wave_safety_seconds = 240.0;
	out->field_period = 2.0;
	out->dig_seconds = 1.0 / 3.0;
}

/* --- the standing surfaces ------------------------------------------------ */

static void h_fill_surfaces(int x, int y) {
	int i = h_cell(x, y);
	uint64_t col = h_cols[i];
	int n = 0, prev_solid = 0;
	for(int z = 0; z < TD_H_D; ++z) {
		int solid = (int)((col >> z) & 1u);
		if(solid && !prev_solid) {
			/* A solid run opens at z: its top voxel, standable only with
			   kStandHead open voxels above it - the dead stand three
			   tall. z counts down, so the band above the surface runs
			   z-kStandHead to z-1. */
			if(z >= TD_H_STAND_HEAD &&
			   ((col >> (z - TD_H_STAND_HEAD)) & ((1ull << TD_H_STAND_HEAD) - 1u)) == 0) {
				h_surf_z[i * TD_H_SURF + n] = (int16_t)z;
				if(++n == TD_H_SURF)
					break;
			}
		}
		prev_solid = solid;
	}
	h_surf_n[i] = (int8_t)n;
}

int td_horde_surf_count(int x, int y) {
	if(x < 0 || x >= TD_H_W || y < 0 || y >= TD_H_H)
		return 0;
	int i = h_cell(x, y);
	if(h_surf_n[i] < 0)
		h_fill_surfaces(x, y);
	return h_surf_n[i];
}

static int h_surface(int x, int y, int k) {
	if(k < 0 || k >= td_horde_surf_count(x, y))
		return -1;
	return h_surf_z[h_cell(x, y) * TD_H_SURF + k];
}

int td_horde_ground(int x, int y) {
	return h_surface(x, y, 0);
}

static int h_best_state(const int32_t* dist, int x, int y);

/* The ground the last resort lands on: the floor the legs count,
   opened under the birth clearing - a carried pack stands only on
   honest legs-ground, the road it read, never over a gate or down a
   hole. -1 when the cell holds no floor the dead may be stood on. */
int td_horde_stand_floor(int x, int y) {
	int k, z;
	if(x < 0 || x >= TD_H_W || y < 0 || y >= TD_H_H)
		return -1;
	k = h_best_state(h_dist, x, y);
	if(k < 0)
		return -1;
	z = h_surface(x, y, k);
	if(z < 4)
		return -1; /* not the room above, even in the open sky */
	{
		uint64_t window = 0xFull << (z - 4);
		for(int ny = y - TD_H_ROOM_HALF; ny <= y + TD_H_ROOM_HALF; ++ny)
			for(int nx = x - TD_H_ROOM_HALF; nx <= x + TD_H_ROOM_HALF; ++nx) {
				if(nx < 0 || nx >= TD_H_W || ny < 0 || ny >= TD_H_H)
					continue;
				if(td_horde_column(nx, ny) & window)
					return -1;
			}
	}
	return z;
}

/* The host's own reads of the config the horde runs. */
int td_horde_dig_enabled(void) {
	return h_cfg.dig ? 1 : 0;
}

double td_horde_dig_seconds(void) {
	return h_cfg.dig_seconds;
}

uint64_t td_horde_column(int x, int y) {
	if(x < 0 || x >= TD_H_W || y < 0 || y >= TD_H_H)
		return 0;
	return h_cols[h_cell(x, y)];
}

int td_horde_solid(int x, int y, int z) {
	if(z < 0 || z >= TD_H_D)
		return 0;
	return (int)((td_horde_column(x, y) >> z) & 1u);
}

/* The best surface of a cell on a field: the floor the walk reaches best,
   ties to the lower slot, -1 when nothing there is on the walk. */
static int h_best_state(const int32_t* dist, int x, int y) {
	if(x < 0 || x >= TD_H_W || y < 0 || y >= TD_H_H)
		return -1;
	int best = TD_H_UNREACHABLE, bk = -1;
	const int32_t* d = &dist[h_cell(x, y) * TD_H_SURF];
	for(int k = 0; k < TD_H_SURF; ++k)
		if(d[k] != TD_H_UNREACHABLE && (best == TD_H_UNREACHABLE || d[k] < best)) {
			best = d[k];
			bk = k;
		}
	return bk;
}

static int h_best_dig_state(int x, int y) {
	return h_best_state(h_dig_dist, x, y);
}

/* The reached floor that meets the feet at z: of the floors the field
   reaches, the one this side of the soles, ties to the cheaper floor. */
static int h_near_state(const int32_t* dist, int x, int y, int z) {
	if(x < 0 || x >= TD_H_W || y < 0 || y >= TD_H_H)
		return -1;
	int i = h_cell(x, y);
	const int32_t* d = &dist[i * TD_H_SURF];
	int bk = -1, bdz = 0;
	for(int k = 0; k < TD_H_SURF; ++k) {
		if(d[k] == TD_H_UNREACHABLE)
			continue;
		int dz = h_surf_z[i * TD_H_SURF + k] - z;
		if(dz < 0)
			dz = -dz;
		if(bk < 0 || dz < bdz || (dz == bdz && d[k] < d[bk])) {
			bk = k;
			bdz = dz;
		}
	}
	return bk;
}

/* --- the heap --------------------------------------------------------------- */

static int h_heap_grow(void) {
	int cap = h_heap_cap ? h_heap_cap * 2 : (1 << 20);
	if(cap <= h_heap_cap)
		return 0;
	/* Each array is reallocated into its own temporary: a half-finished
	   growth that kept the new distance array but dropped the new score
	   array left the score pointer dangling on the block realloc had
	   already freed. */
	int32_t* d = (int32_t*)realloc(h_heap_d, (size_t)cap * sizeof(int32_t));
	if(!d)
		return 0;
	int32_t* s = (int32_t*)realloc(h_heap_s, (size_t)cap * sizeof(int32_t));
	if(!s) {
		/* The distance array grew, the score array did not: keep the
		   heap at its old capacity so the two stay the same length. */
		h_heap_d = d;
		return 0;
	}
	h_heap_d = d;
	h_heap_s = s;
	h_heap_cap = cap;
	return 1;
}

static void h_heap_push(int32_t d, int32_t s) {
	if(h_heap_n >= h_heap_cap && !h_heap_grow())
		return;
	int i = h_heap_n++;
	h_heap_d[i] = d;
	h_heap_s[i] = s;
	while(i > 0) {
		int p = (i - 1) >> 1;
		if(h_heap_d[p] <= h_heap_d[i])
			break;
		int32_t td = h_heap_d[p], ts = h_heap_s[p];
		h_heap_d[p] = h_heap_d[i];
		h_heap_s[p] = h_heap_s[i];
		h_heap_d[i] = td;
		h_heap_s[i] = ts;
		i = p;
	}
}

static void h_heap_pop(int* d, int* s) {
	*d = h_heap_d[0];
	*s = h_heap_s[0];
	--h_heap_n;
	if(h_heap_n == 0)
		return;
	h_heap_d[0] = h_heap_d[h_heap_n];
	h_heap_s[0] = h_heap_s[h_heap_n];
	int i = 0;
	for(;;) {
		int l = i * 2 + 1, r = l + 1, m = i;
		if(l < h_heap_n && h_heap_d[l] < h_heap_d[m])
			m = l;
		if(r < h_heap_n && h_heap_d[r] < h_heap_d[m])
			m = r;
		if(m == i)
			break;
		int32_t td = h_heap_d[m], ts = h_heap_s[m];
		h_heap_d[m] = h_heap_d[i];
		h_heap_s[m] = h_heap_s[i];
		h_heap_d[i] = td;
		h_heap_s[i] = ts;
		i = m;
	}
}

/* --- the field -------------------------------------------------------------- */

/* Whether a column is held out of this walk: the one ask's own column, or
   one of the many a line brings in its sorted set. */
static int h_held_out(int x, int y, int block_x, int block_y, const int32_t* held, int held_n) {
	if(x == block_x && y == block_y)
		return 1;
	if(!held || held_n <= 0)
		return 0;
	{
		int32_t key = (int32_t)h_cell(x, y);
		int lo = 0, hi = held_n - 1;
		while(lo <= hi) {
			int mid = (lo + hi) >> 1;
			if(held[mid] == key)
				return 1;
			if(held[mid] < key)
				lo = mid + 1;
			else
				hi = mid - 1;
		}
	}
	return 0;
}

/* The walk itself: a Dijkstra over the standing surfaces, from the core's
   own floors out. Without `dig` it is the reversible crossing the legs
   walk and the veto asks with; with it the richer one a spade would. See
   td_horde.h and the source for the prices - they are the mode's own
   balance, carried across unchanged. */
static void h_flood(int32_t* dist, int block_x, int block_y, int dig,
                    const int32_t* held, int held_n, int seed_x, int seed_y) {
	for(size_t i = 0; i < (size_t)TD_H_CELLS * TD_H_SURF; ++i)
		dist[i] = TD_H_UNREACHABLE;
	static const int kDx[4] = {1, -1, 0, 0};
	static const int kDy[4] = {0, 0, 1, -1};
	const int cx = h_cfg.core_x, cy = h_cfg.core_y;
	if(cx < 0 || cx >= TD_H_W || cy < 0 || cy >= TD_H_H)
		return;
	if(h_held_out(cx, cy, block_x, block_y, held, held_n))
		return;
	h_heap_n = 0;
	/* The hunt seeds differently: every surface of the hunted person's
	   column joins at zero, and all surfaces of their four neighbours
	   join at one - the walk to them spreads from wherever they stand,
	   and the crossing prices keep the rest of the route honest. */
	if(seed_x >= 0 && seed_y >= 0) {
		int k, m;
		for(k = 0; k < td_horde_surf_count(seed_x, seed_y); ++k) {
			int s = h_cell(seed_x, seed_y) * TD_H_SURF + k;
			if(dist[s] == TD_H_UNREACHABLE &&
			   !h_held_out(seed_x, seed_y, block_x, block_y, held, held_n)) {
				dist[s] = 0;
				h_heap_push(0, (int32_t)s);
			}
		}
		for(k = 0; k < 4; ++k) {
			int x = seed_x + kDx[k], y = seed_y + kDy[k];
			int base;
			if(x < 0 || x >= TD_H_W || y < 0 || y >= TD_H_H)
				continue;
			if(h_held_out(x, y, block_x, block_y, held, held_n))
				continue;
			base = h_cell(x, y) * TD_H_SURF;
			for(m = 0; m < td_horde_surf_count(x, y); ++m)
				if(dist[base + m] == TD_H_UNREACHABLE) {
					dist[base + m] = 1;
					h_heap_push(1, (int32_t)(base + m));
				}
		}
	} else {
	/* The seeds: the core's own floors - only the ones at the marker's
	   named layer when the host names it - and the cells beside them, on
	   the floors that truly stand beside the core. A marker buried past
	   reach falls to the deepest floor of each neighbour. */
	{
		int core_z[TD_H_SURF];
		int nq = 0;
		int core_n = td_horde_surf_count(cx, cy);
		for(int k = 0; k < core_n; ++k) {
			int z = h_surf_z[h_cell(cx, cy) * TD_H_SURF + k];
			if(h_cfg.core_top_z >= 0 && abs(z - h_cfg.core_top_z) > 1)
				continue;
			core_z[nq++] = z;
			{
				int s = h_cell(cx, cy) * TD_H_SURF + k;
				if(dist[s] == TD_H_UNREACHABLE && !h_held_out(cx, cy, block_x, block_y, held, held_n)) {
					dist[s] = 0;
					h_heap_push(0, (int32_t)s);
				}
			}
		}
		if(h_cfg.core_top_z < 0) {
			for(int k = 0; k < 4; ++k) {
				int x = cx + kDx[k], y = cy + kDy[k];
				if(x < 0 || x >= TD_H_W || y < 0 || y >= TD_H_H)
					continue;
				if(h_held_out(x, y, block_x, block_y, held, held_n))
					continue;
				int base = h_cell(x, y) * TD_H_SURF;
				for(int m = 0; m < td_horde_surf_count(x, y); ++m)
					if(dist[base + m] == TD_H_UNREACHABLE) {
						dist[base + m] = 1;
						h_heap_push(1, (int32_t)(base + m));
					}
			}
		} else if(nq > 0) {
			for(int k = 0; k < 4; ++k) {
				int nx = cx + kDx[k], ny = cy + kDy[k];
				if(nx < 0 || nx >= TD_H_W || ny < 0 || ny >= TD_H_H)
					continue;
				if(nx == block_x && ny == block_y)
					continue;
				for(int m = 0; m < td_horde_surf_count(nx, ny); ++m) {
					int nz = h_surf_z[h_cell(nx, ny) * TD_H_SURF + m];
					int beside = 0;
					for(int j = 0; j < nq && !beside; ++j) {
						int dz = nz - core_z[j];
						if(dz >= -TD_H_WALK_CLIMB && dz <= TD_H_FALL)
							beside = 1;
					}
					if(beside) {
						int s = h_cell(nx, ny) * TD_H_SURF + m;
						if(dist[s] == TD_H_UNREACHABLE && !h_held_out(nx, ny, block_x, block_y, held, held_n)) {
							dist[s] = 1;
							h_heap_push(1, (int32_t)s);
						}
					}
				}
			}
		} else {
			for(int k = 0; k < 4; ++k) {
				int nx = cx + kDx[k], ny = cy + kDy[k];
				if(nx < 0 || nx >= TD_H_W || ny < 0 || ny >= TD_H_H)
					continue;
				if(nx == block_x && ny == block_y)
					continue;
				int n = td_horde_surf_count(nx, ny);
				int deep = -1, deep_z = -1;
				for(int m = 0; m < n; ++m) {
					int nz = h_surf_z[h_cell(nx, ny) * TD_H_SURF + m];
					if(deep < 0 || nz > deep_z) {
						deep_z = nz;
						deep = m;
					}
				}
				if(deep >= 0) {
					int s = h_cell(nx, ny) * TD_H_SURF + deep;
					if(dist[s] == TD_H_UNREACHABLE && !h_held_out(nx, ny, block_x, block_y, held, held_n)) {
						dist[s] = 1;
						h_heap_push(1, (int32_t)s);
					}
				}
			}
		}
	}
	}   /* the hunt seeds closed; the core seeds close above */
	while(h_heap_n > 0) {
		int d, s;
		h_heap_pop(&d, &s);
		if(d != dist[s])
			continue; /* a cheaper way came later */
		int i = s / TD_H_SURF;
		int k = s % TD_H_SURF;
		int x = i % TD_H_W;
		int y = i / TD_H_W;
		int z = h_surf_z[i * TD_H_SURF + k];
		for(int q = 0; q < 4; ++q) {
			int nx = x + kDx[q], ny = y + kDy[q];
			if(nx < 0 || nx >= TD_H_W || ny < 0 || ny >= TD_H_H)
				continue;
			if(h_held_out(nx, ny, block_x, block_y, held, held_n))
				continue;
			int ni = h_cell(nx, ny);
			int n = td_horde_surf_count(nx, ny);
			for(int m = 0; m < n; ++m) {
				/* z grows downward: dz is a drop and -dz a climb. Each of
				   the neighbour's surfaces is a crossing of its own. */
				int z2 = h_surf_z[ni * TD_H_SURF + m];
				int dz = z2 - z;
				int nd = d + 1;
				if(dig) {
					if(dz > TD_H_FALL)
						continue;
					if(dz > TD_H_WALK_CLIMB) {
						/* the fall pays its passage: the drop beyond the
						   jump is crossed at the climb's own price a block */
						nd += TD_H_DIG_PENALTY * (dz - TD_H_WALK_CLIMB);
					} else if(dz < -TD_H_WALK_CLIMB) {
						nd += TD_H_DIG_PENALTY * (-dz - TD_H_WALK_CLIMB);
					} else {
						int lvl = TD_H_LEVEL_SHY * (dz < 0 ? -dz : dz);
						/* the stair to the marker is free */
						if((dz == -1 || dz == 1) && h_cfg.core_top_z >= 0 &&
						   z + (dz > 0 ? dz : 0) >= h_cfg.core_top_z)
							lvl = 0;
						nd += lvl;
					}
				} else {
					/* reversible: what the legs take down they take back up */
					if(dz > TD_H_WALK_CLIMB || dz < -TD_H_WALK_CLIMB)
						continue;
					int lvl = TD_H_LEVEL_SHY * (dz < 0 ? -dz : dz);
					if((dz == -1 || dz == 1) && h_cfg.core_top_z >= 0 &&
					   z + (dz > 0 ? dz : 0) >= h_cfg.core_top_z)
						lvl = 0;
					nd += lvl;
					/* the tall tread rides a whole arc: the jump pays its
					   shy on top of its blocks */
					if(dz == -TD_H_WALK_CLIMB || dz == TD_H_WALK_CLIMB)
						nd += TD_H_JUMP_SHY;
				}
				/* the landing's two shoulder columns: room asks the same
				   headroom the walk demands overhead; a map's edge is sky */
				{
					uint64_t room = ((1ull << TD_H_STAND_HEAD) - 1ull) << (z2 - TD_H_STAND_HEAD);
					uint64_t side_a = kDx[q] != 0 ? td_horde_column(nx, ny + 1) : td_horde_column(nx + 1, ny);
					uint64_t side_b = kDx[q] != 0 ? td_horde_column(nx, ny - 1) : td_horde_column(nx - 1, ny);
					if(side_a & room)
						nd += TD_H_WALL_SHY;
					if(side_b & room)
						nd += TD_H_WALL_SHY;
				}
				{
					int ns = ni * TD_H_SURF + m;
					if(dist[ns] != TD_H_UNREACHABLE && dist[ns] <= nd)
						continue;
					dist[ns] = nd;
					h_heap_push((int32_t)nd, (int32_t)ns);
				}
			}
		}
	}
}

/* Can a wave still walk in? The anchors' reach is what the veto protects:
   with the candidate held out, the walk must still stand somewhere a wave
   could raise from, in some corner's reach. */
static int h_reach_spawn(const int32_t* dist) {
	int pool = td_horde_spawn_pool();
	for(int c = 0; c < pool; ++c) {
		int cx = h_roam_x[c], cy = h_roam_y[c];
		for(int r = 0; r < TD_H_SPAWN_SEARCH; ++r) {
			for(int y = cy - r; y <= cy + r; ++y) {
				if(y == cy - r || y == cy + r) {
					for(int x = cx - r; x <= cx + r; ++x) {
						if(x < 0 || x >= TD_H_W || y < 0 || y >= TD_H_H)
							continue;
						const int32_t* d = &dist[h_cell(x, y) * TD_H_SURF];
						for(int k = 0; k < TD_H_SURF; ++k)
							if(d[k] != TD_H_UNREACHABLE)
								return 1;
					}
				} else {
					int x = cx - r;
					if(x >= 0 && x < TD_H_W && y >= 0 && y < TD_H_H) {
						const int32_t* d = &dist[h_cell(x, y) * TD_H_SURF];
						for(int k = 0; k < TD_H_SURF; ++k)
							if(d[k] != TD_H_UNREACHABLE)
								return 1;
					}
					x = cx + r;
					if(x >= 0 && x < TD_H_W && y >= 0 && y < TD_H_H) {
						const int32_t* d = &dist[h_cell(x, y) * TD_H_SURF];
						for(int k = 0; k < TD_H_SURF; ++k)
							if(d[k] != TD_H_UNREACHABLE)
								return 1;
					}
				}
			}
		}
	}
	return 0;
}

static void h_recompute(void) {
	for(size_t i = 0; i < (size_t)TD_H_CELLS * TD_H_SURF; ++i)
		h_surf_z[i] = -1;
	for(size_t i = 0; i < (size_t)TD_H_CELLS; ++i)
		h_surf_n[i] = -1;
	h_flood(h_dist, -1, -1, 0, NULL, 0, -1, -1);
	h_flood(h_dig_dist, -1, -1, 1, NULL, 0, -1, -1);
	h_dirty = 0;
	h_scouted = 0;
	/* the hunt walk goes stale at the same time: the next hunt_follow
	   floods it from wherever its person stands on the new ground */
	h_hunt_at = -1e9;
}

/* --- the reads --------------------------------------------------------------- */

int td_horde_distance(int x, int y) {
	if(x < 0 || x >= TD_H_W || y < 0 || y >= TD_H_H)
		return TD_H_UNREACHABLE;
	int best = TD_H_UNREACHABLE;
	const int32_t* d = &h_dist[h_cell(x, y) * TD_H_SURF];
	for(int k = 0; k < TD_H_SURF; ++k)
		if(d[k] != TD_H_UNREACHABLE && (best == TD_H_UNREACHABLE || d[k] < best))
			best = d[k];
	return best;
}

int td_horde_distance_at(int x, int y, int z) {
	int k = h_near_state(h_dist, x, y, z);
	if(k < 0)
		return TD_H_UNREACHABLE;
	return h_dist[h_cell(x, y) * TD_H_SURF + k];
}

int td_horde_dig_distance_at(int x, int y, int z) {
	int k = h_near_state(h_dig_dist, x, y, z);
	if(k < 0)
		return TD_H_UNREACHABLE;
	return h_dig_dist[h_cell(x, y) * TD_H_SURF + k];
}

int td_horde_near_core(int x, int y, int cells) {
	int dx = x - h_cfg.core_x, dy = y - h_cfg.core_y;
	if(dx < 0)
		dx = -dx;
	if(dy < 0)
		dy = -dy;
	return dx <= cells && dy <= cells;
}

/* The crossing price a walker pays into a neighbour's floor: the move, the
   levels, the jump, the shoulders - the same arithmetic the flood priced,
   read from the walker's own footing. */
static int h_cross_price(int z, int nx, int ny, int m, int dx, uint64_t side_a, uint64_t side_b) {
	int nz = h_surface(nx, ny, m);
	int dz = nz - z;
	if(dz > TD_H_WALK_CLIMB || dz < -TD_H_WALK_CLIMB)
		return -1;
	int price = 1 + TD_H_LEVEL_SHY * (dz < 0 ? -dz : dz);
	if(dz == -TD_H_WALK_CLIMB || dz == TD_H_WALK_CLIMB)
		price += TD_H_JUMP_SHY;
	{
		uint64_t room = ((1ull << TD_H_STAND_HEAD) - 1ull) << (z - TD_H_STAND_HEAD);
		if(side_a & room)
			price += TD_H_WALL_SHY;
		if(side_b & room)
			price += TD_H_WALL_SHY;
	}
	(void)dx;
	return price;
}

int td_horde_next_step(int x, int y, int* tx, int* ty) {
	static const int kDx[4] = {1, -1, 0, 0};
	static const int kDy[4] = {0, 0, 1, -1};
	if(x < 0 || x >= TD_H_W || y < 0 || y >= TD_H_H)
		return 0;
	if(td_horde_surf_count(x, y) <= 0)
		return 0;
	int bk = h_best_state(h_dist, x, y);
	int here = bk < 0 ? TD_H_UNREACHABLE : h_dist[h_cell(x, y) * TD_H_SURF + bk];
	int z = h_surface(x, y, bk < 0 ? 0 : bk);
	uint64_t side_ax = td_horde_column(x, y + 1), side_bx = td_horde_column(x, y - 1);
	uint64_t side_ay = td_horde_column(x + 1, y), side_by = td_horde_column(x - 1, y);
	int best = -1, bx = -1, by = -1;
	for(int k = 0; k < 4; ++k) {
		int nx = x + kDx[k], ny = y + kDy[k];
		if(nx < 0 || nx >= TD_H_W || ny < 0 || ny >= TD_H_H)
			continue;
		int base = h_cell(nx, ny) * TD_H_SURF;
		for(int m = 0; m < td_horde_surf_count(nx, ny); ++m) {
			int nd = h_dist[base + m];
			if(nd < 0)
				continue;
			uint64_t sa = kDx[k] != 0 ? side_ax : side_ay;
			uint64_t sb = kDx[k] != 0 ? side_bx : side_by;
			int price = h_cross_price(z, nx, ny, m, kDx[k], sa, sb);
			if(price < 0)
				continue;
			int score = nd + price;
			if(here >= 0 && score > here)
				continue;
			if(best < 0 || score < best) {
				best = score;
				bx = nx;
				by = ny;
			}
		}
	}
	if(here == 0)
		return 0; /* at the core's own cell: the zombie's own business */
	if(bx < 0) {
		/* off the field: head straight for the core, terrain permitting */
		int cx = h_cfg.core_x, cy = h_cfg.core_y;
		if(x == cx && y == cy)
			return 0;
		int ax = cx - x, ay = cy - y;
		if(ax < 0)
			ax = -ax;
		if(ay < 0)
			ay = -ay;
		int sx = ax >= ay ? (cx > x ? 1 : -1) : 0;
		int sy = sx == 0 ? (cy > y ? 1 : -1) : 0;
		if(sx != 0 && td_horde_surf_count(x + sx, y) > 0) {
			*tx = x + sx;
			*ty = y;
			return 1;
		}
		if(sy != 0 && td_horde_surf_count(x, y + sy) > 0) {
			*tx = x;
			*ty = y + sy;
			return 1;
		}
		if(sx != 0 && td_horde_surf_count(x, y + (cy > y ? 1 : -1)) > 0) {
			*tx = x;
			*ty = y + (cy > y ? 1 : -1);
			return 1;
		}
		return 0;
	}
	*tx = bx;
	*ty = by;
	return 1;
}

/* The hunt advice: the same weighing the pack next_step makes, taken on
   the hunt field - the neighbour with the lowest hunt distance that the
   walker's footing prices cheapest, so the route around a wall is still
   a route to the player wherever the map keeps one. At the hunted cell no
   step helps: attack and spawn are the hunter's business there. Off the
   field, straight for the person, terrain permitting - the chase keeps
   moving. False when no player is hunted, no ground is stood on, or
   nothing helps. */
int td_horde_hunt_step(int x, int y, int* tx, int* ty) {
	static const int kDx[4] = {1, -1, 0, 0};
	static const int kDy[4] = {0, 0, 1, -1};
	if(h_hunt_x < 0 || h_hunt_y < 0)
		return 0;
	if(x < 0 || x >= TD_H_W || y < 0 || y >= TD_H_H)
		return 0;
	if(td_horde_surf_count(x, y) <= 0)
		return 0; /* nowhere to stand */
	int bk = h_best_state(h_hunt_dist, x, y);
	int here = bk < 0 ? TD_H_UNREACHABLE : h_hunt_dist[h_cell(x, y) * TD_H_SURF + bk];
	int z = h_surface(x, y, bk < 0 ? 0 : bk);
	uint64_t side_ax = td_horde_column(x, y + 1), side_bx = td_horde_column(x, y - 1);
	uint64_t side_ay = td_horde_column(x + 1, y), side_by = td_horde_column(x - 1, y);
	int best = -1, bx = -1, by = -1;
	for(int k = 0; k < 4; ++k) {
		int nx = x + kDx[k], ny = y + kDy[k];
		if(nx < 0 || nx >= TD_H_W || ny < 0 || ny >= TD_H_H)
			continue;
		int base = h_cell(nx, ny) * TD_H_SURF;
		for(int m = 0; m < td_horde_surf_count(nx, ny); ++m) {
			int nd = h_hunt_dist[base + m];
			if(nd < 0)
				continue;
			uint64_t sa = kDx[k] != 0 ? side_ax : side_ay;
			uint64_t sb = kDx[k] != 0 ? side_bx : side_by;
			int price = h_cross_price(z, nx, ny, m, kDx[k], sa, sb);
			if(price < 0)
				continue;
			int score = nd + price;
			if(here >= 0 && score > here)
				continue;
			if(best < 0 || score < best) {
				best = score;
				bx = nx;
				by = ny;
			}
		}
	}
	if(here == 0)
		return 0; /* at the person's own cell: the hunter's own business */
	if(bx < 0) {
		/* off the field: press straight for the person, terrain permitting */
		if(x == h_hunt_x && y == h_hunt_y)
			return 0;
		int ax = h_hunt_x - x, ay = h_hunt_y - y;
		if(ax < 0)
			ax = -ax;
		if(ay < 0)
			ay = -ay;
		int sx = ax >= ay ? (h_hunt_x > x ? 1 : -1) : 0;
		int sy = sx == 0 ? (h_hunt_y > y ? 1 : -1) : 0;
		if(sx != 0 && td_horde_surf_count(x + sx, y) > 0) {
			*tx = x + sx;
			*ty = y;
			return 1;
		}
		if(sy != 0 && td_horde_surf_count(x, y + sy) > 0) {
			*tx = x;
			*ty = y + sy;
			return 1;
		}
		if(sx != 0 && td_horde_surf_count(x, y + (h_hunt_y > y ? 1 : -1)) > 0) {
			*tx = x;
			*ty = y + (h_hunt_y > y ? 1 : -1);
			return 1;
		}
		return 0;
	}
	*tx = bx;
	*ty = by;
	return 1;
}

/* The hunt field follows the person the host names: a flood each cell
   the person takes, and one per TD_H_HUNT_REFRESH seconds while they
   hold it. Map edits stale the walk along with everything else, the
   shared recompute handles it, and an unnamed person stands the field
   down so the hunters press their own way. */
void td_horde_hunt_follow(int px, int py, double now) {
	if(px < 0 || py < 0 || px >= TD_H_W || py >= TD_H_H) {
		h_hunt_x = -1;
		h_hunt_y = -1;
		return;
	}
	if(px == h_hunt_x && py == h_hunt_y &&
	   now - h_hunt_at < TD_H_HUNT_REFRESH)
		return;
	h_hunt_x = px;
	h_hunt_y = py;
	h_hunt_at = now;
	h_flood(h_hunt_dist, -1, -1, 0, NULL, 0, px, py);
}

/* The best the hunt field says about the column underfoot, asked by the
   host's chase and its windows: the walk has no data about columns it
   never reached, and -1 is the answer there. */
int td_horde_hunt_reach(int x, int y) {
	if(x < 0 || x >= TD_H_W || y < 0 || y >= TD_H_H)
		return TD_H_UNREACHABLE;
	if(h_hunt_x < 0 || h_hunt_dist == NULL)
		return TD_H_UNREACHABLE;
	int bk = h_best_state(h_hunt_dist, x, y);
	return bk < 0 ? TD_H_UNREACHABLE : h_hunt_dist[h_cell(x, y) * TD_H_SURF + bk];
}

int td_horde_next_step_foot(int x, int y, int zfoot, int* tx, int* ty, int* tz) {
	static const int kDx[4] = {1, -1, 0, 0};
	static const int kDy[4] = {0, 0, 1, -1};
	if(x < 0 || x >= TD_H_W || y < 0 || y >= TD_H_H)
		return 0;
	if(td_horde_surf_count(x, y) <= 0)
		return 0;
	int rk = h_near_state(h_dist, x, y, zfoot);
	int here = rk < 0 ? TD_H_UNREACHABLE : h_dist[h_cell(x, y) * TD_H_SURF + rk];
	int z = h_surface(x, y, rk < 0 ? 0 : rk);
	uint64_t side_ax = td_horde_column(x, y + 1), side_bx = td_horde_column(x, y - 1);
	uint64_t side_ay = td_horde_column(x + 1, y), side_by = td_horde_column(x - 1, y);
	int best = -1, bx = -1, by = -1, bz = z;
	for(int k = 0; k < 4; ++k) {
		int nx = x + kDx[k], ny = y + kDy[k];
		if(nx < 0 || nx >= TD_H_W || ny < 0 || ny >= TD_H_H)
			continue;
		int base = h_cell(nx, ny) * TD_H_SURF;
		for(int m = 0; m < td_horde_surf_count(nx, ny); ++m) {
			int nd = h_dist[base + m];
			if(nd < 0)
				continue;
			uint64_t sa = kDx[k] != 0 ? side_ax : side_ay;
			uint64_t sb = kDx[k] != 0 ? side_bx : side_by;
			int price = h_cross_price(z, nx, ny, m, kDx[k], sa, sb);
			if(price < 0)
				continue;
			int score = nd + price;
			if(here >= 0 && score > here)
				continue;
			if(best < 0 || score < best) {
				best = score;
				bx = nx;
				by = ny;
				bz = h_surface(nx, ny, m);
			}
		}
	}
	if(here == 0)
		return 0;
	if(bx < 0) {
		int cx = h_cfg.core_x, cy = h_cfg.core_y;
		if(x == cx && y == cy)
			return 0;
		int ax = cx - x, ay = cy - y;
		if(ax < 0)
			ax = -ax;
		if(ay < 0)
			ay = -ay;
		int sx = ax >= ay ? (cx > x ? 1 : -1) : 0;
		int sy = sx == 0 ? (cy > y ? 1 : -1) : 0;
		if(sx != 0 && td_horde_surf_count(x + sx, y) > 0) {
			*tx = x + sx;
			*ty = y;
			return 1;
		}
		if(sy != 0 && td_horde_surf_count(x, y + sy) > 0) {
			*tx = x;
			*ty = y + sy;
			return 1;
		}
		if(sx != 0 && td_horde_surf_count(x, y + (cy > y ? 1 : -1)) > 0) {
			*tx = x;
			*ty = y + (cy > y ? 1 : -1);
			return 1;
		}
		return 0;
	}
	*tx = bx;
	*ty = by;
	*tz = bz;
	return 1;
}

int td_horde_next_dig_step(int x, int y, int zfoot, int* tx, int* ty, int* tz) {
	static const int kDx[4] = {1, -1, 0, 0};
	static const int kDy[4] = {0, 0, 1, -1};
	if(x < 0 || x >= TD_H_W || y < 0 || y >= TD_H_H)
		return 0;
	if(td_horde_surf_count(x, y) <= 0)
		return 0;
	int rk = h_near_state(h_dig_dist, x, y, zfoot);
	int here = rk < 0 ? TD_H_UNREACHABLE : h_dig_dist[h_cell(x, y) * TD_H_SURF + rk];
	if(here <= 0)
		return 0; /* off the dig walk, or the core's own cell */
	int z = h_surface(x, y, rk < 0 ? 0 : rk);
	int best = -1, bx = -1, by = -1, bz = -1;
	for(int k = 0; k < 4; ++k) {
		int nx = x + kDx[k], ny = y + kDy[k];
		if(nx < 0 || nx >= TD_H_W || ny < 0 || ny >= TD_H_H)
			continue;
		int base = h_cell(nx, ny) * TD_H_SURF;
		for(int m = 0; m < td_horde_surf_count(nx, ny); ++m) {
			int nd = h_dig_dist[base + m];
			if(nd < 0 || nd >= here)
				continue; /* downhill only */
			if(best < 0 || nd < best) {
				best = nd;
				bx = nx;
				by = ny;
				bz = h_surface(nx, ny, m);
			}
		}
	}
	if(bx < 0)
		return 0; /* the doorstep is behind: nothing to advise */
	*tx = bx;
	*ty = by;
	*tz = bz;
	(void)z;
	return 1;
}

/* --- the routes ---------------------------------------------------------------- */

int td_horde_trace_route(int x, int y, td_horde_cell* out, int cap) {
	static const int kDx[4] = {1, -1, 0, 0};
	static const int kDy[4] = {0, 0, 1, -1};
	if(!out || cap <= 0 || x < 0 || x >= TD_H_W || y < 0 || y >= TD_H_H)
		return -1;
	int k = h_best_state(h_dist, x, y);
	if(k < 0)
		return -1;
	int guard = cap < TD_H_CELLS ? cap : TD_H_CELLS;
	int n = 0;
	while(n < guard) {
		int z = h_surface(x, y, k);
		out[n].x = (int16_t)x;
		out[n].y = (int16_t)y;
		out[n].z = (int16_t)z;
		++n;
		int here = h_dist[h_cell(x, y) * TD_H_SURF + k];
		int best = -1, bx = -1, by = -1, bk = -1;
		for(int q = 0; q < 4; ++q) {
			int nx = x + kDx[q], ny = y + kDy[q];
			if(nx < 0 || nx >= TD_H_W || ny < 0 || ny >= TD_H_H)
				continue;
			int base = h_cell(nx, ny) * TD_H_SURF;
			for(int m = 0; m < td_horde_surf_count(nx, ny); ++m) {
				int nd = h_dist[base + m];
				if(nd < 0 || nd >= here)
					continue; /* downhill only */
				int dz = h_surface(nx, ny, m) - z;
				if(dz > TD_H_WALK_CLIMB || dz < -TD_H_WALK_CLIMB)
					continue;
				if(best < 0 || nd < best) {
					best = nd;
					bx = nx;
					by = ny;
					bk = m;
				}
			}
		}
		if(bx < 0)
			break; /* the doorstep: no lower crossing from here */
		x = bx;
		y = by;
		k = bk;
	}
	return n;
}

int td_horde_trace_dig(int x, int y, td_horde_cell* out, int cap) {
	static const int kDx[4] = {1, -1, 0, 0};
	static const int kDy[4] = {0, 0, 1, -1};
	if(!out || cap <= 0 || x < 0 || x >= TD_H_W || y < 0 || y >= TD_H_H)
		return -1;
	int k = h_best_dig_state(x, y);
	if(k < 0)
		return -1;
	int guard = cap < TD_H_CELLS ? cap : TD_H_CELLS;
	int n = 0;
	while(n < guard) {
		int z = h_surface(x, y, k);
		out[n].x = (int16_t)x;
		out[n].y = (int16_t)y;
		out[n].z = (int16_t)z;
		++n;
		int here = h_dig_dist[h_cell(x, y) * TD_H_SURF + k];
		int best = -1, bx = -1, by = -1, bk = -1;
		for(int q = 0; q < 4; ++q) {
			int nx = x + kDx[q], ny = y + kDy[q];
			if(nx < 0 || nx >= TD_H_W || ny < 0 || ny >= TD_H_H)
				continue;
			int base = h_cell(nx, ny) * TD_H_SURF;
			for(int m = 0; m < td_horde_surf_count(nx, ny); ++m) {
				int nd = h_dig_dist[base + m];
				if(nd < 0 || nd >= here)
					continue;
				if(best < 0 || nd < best) {
					best = nd;
					bx = nx;
					by = ny;
					bk = m;
				}
			}
		}
		if(bx < 0)
			break;
		x = bx;
		y = by;
		k = bk;
	}
	return n;
}

/* --- the veto ------------------------------------------------------------------ */

int td_horde_can_build(int x, int y, int z) {
	if(x < 0 || x >= TD_H_W || y < 0 || y >= TD_H_H)
		return 1;
	if(z < 0 || z >= TD_H_D)
		return 1;
	h_flood(h_veto_dist, x, y, 0, NULL, 0, -1, -1);
	if(h_reach_spawn(h_veto_dist))
		return 1;
	if(!h_reach_spawn(h_dist))
		return 1; /* sealed before this block too: fail open */
	return 0; /* this block would seal the last way in */
}

int td_horde_can_build_line(const int* xs, const int* ys, int n) {
	if(!xs || !ys || n <= 0)
		return 1;
	{
		int32_t held[512 * 2];
		int hn = 0;
		for(int i = 0; i < n && hn < (int)(sizeof(held) / sizeof(held[0])); ++i) {
			if(xs[i] < 0 || xs[i] >= TD_H_W || ys[i] < 0 || ys[i] >= TD_H_H)
				return 1; /* off the field: never the veto's to ask */
			held[hn++] = (int32_t)h_cell(xs[i], ys[i]);
		}
		/* sorted unique, the binary search's own ask */
		for(int i = 1; i < hn; ++i) {
			int32_t v = held[i];
			int j = i - 1;
			while(j >= 0 && held[j] > v) {
				held[j + 1] = held[j];
				--j;
			}
			held[j + 1] = v;
		}
		{
			int m = 0;
			for(int i = 0; i < hn; ++i)
				if(m == 0 || held[m - 1] != held[i])
					held[m++] = held[i];
			hn = m;
		}
		if(hn == 0)
			return 1;
		h_flood(h_veto_dist, -1, -1, 0, held, hn, -1, -1);
		if(h_reach_spawn(h_veto_dist))
			return 1;
		if(!h_reach_spawn(h_dist))
			return 1;
		return 0;
	}
}

/* --- the asking rounds ------------------------------------------------------ */

/* The dealt asking round: the sectors shuffled, a centre drawn inside
   each, in the ring around the town rather than pinned to the border. A
   map that named its sites keeps them exactly where it named them. */
static void h_roam(void) {
	if(h_cfg.spawn_named) {
		h_scouted = 0;
		return;
	}
	{
		int deal[TD_H_SITES];
		for(int c = 0; c < TD_H_SITES; ++c)
			deal[c] = c;
		for(int i = TD_H_SITES - 1; i > 0; --i) {
			int j = (int)(h_rand() % (uint64_t)(i + 1));
			int t = deal[i];
			deal[i] = deal[j];
			deal[j] = t;
		}
		{
			const double cx = (double)h_cfg.core_x, cy = (double)h_cfg.core_y;
			const double m = (double)TD_H_ROAM_MARGIN;
			for(int c = 0; c < TD_H_SITES; ++c) {
				/* the corner's own sector, pointed anywhere within it but
				   never across its borders into the next */
				double sector = ((double)deal[c] + 0.15 + 0.70 * h_bits01()) * 6.283185307179586 / (double)TD_H_SITES;
				double dx = cos(sector), dy = sin(sector);
				double run = 1.0e9;
				if(dx > 1.0e-6)
					run = (TD_H_W - m - cx) / dx;
				else if(dx < -1.0e-6)
					run = (m - cx) / dx;
				if(dy > 1.0e-6) {
					double r2 = (TD_H_H - m - cy) / dy;
					if(r2 < run)
						run = r2;
				} else if(dy < -1.0e-6) {
					double r2 = (m - cy) / dy;
					if(r2 < run)
						run = r2;
				}
				if(run < 24.0)
					run = 24.0;
				{
					double t = run - h_bits01() * (double)TD_H_ROAM_PULL;
					if(t < 24.0)
						t = 24.0;
					int x = (int)(cx + dx * t);
					int y = (int)(cy + dy * t);
					if(x < (int)m)
						x = (int)m;
					if(y < (int)m)
						y = (int)m;
					if(x > TD_H_W - 1 - (int)m)
						x = TD_H_W - 1 - (int)m;
					if(y > TD_H_H - 1 - (int)m)
						y = TD_H_H - 1 - (int)m;
					h_roam_x[c] = x;
					h_roam_y[c] = y;
				}
			}
		}
	}
	h_scouted = 0;
}

/* The named pool draws its fronts by lot, keeping the scout order between
   the drawn: every named point takes its turn, none camped and none
   forgotten. */
static void h_draw_lot(int target_wave) {
	if(h_lot_wave == target_wave)
		return;
	{
		int nc = td_horde_wave_points(target_wave);
		int pool = td_horde_spawn_pool();
		h_lot_n = 0;
		for(int r = 0; r < pool; ++r)
			if(h_anchor_x[h_rank[r]] >= 0)
				h_lot[h_lot_n++] = h_rank[r];
		if(h_lot_n > nc && nc >= 0) {
			for(int i = h_lot_n - 1; i > 0; --i) {
				int j = (int)(h_rand() % (uint64_t)(i + 1));
				int t = h_lot[i];
				h_lot[i] = h_lot[j];
				h_lot[j] = t;
			}
			/* sorted back into the scout's own order, the shortest way in
			   walking first among the drawn */
			for(int i = 1; i < nc; ++i) {
				int v = h_lot[i], vr = TD_H_SITES;
				int j = i - 1;
				for(int r = 0; r < pool; ++r)
					if(h_rank[r] == v) {
						vr = r;
						break;
					}
				while(j >= 0) {
					int ur = TD_H_SITES;
					for(int r = 0; r < pool; ++r)
						if(h_rank[r] == h_lot[j]) {
							ur = r;
							break;
						}
					if(ur <= vr)
						break;
					h_lot[j + 1] = h_lot[j];
					--j;
				}
				h_lot[j + 1] = v;
			}
			h_lot_n = nc;
		}
	}
	h_lot_wave = target_wave;
}

/* One pass of the anchors' reading over the field it is handed: the rings
   around each asked-for centre swept for the cell the field reaches LAST
   (the frontier), at the ring's own ground level - or, on a map that named
   its sites, the first cell the walk reaches at the asked layer. The
   anchored corners are then ranked by the way the walk reads into each:
   the ones that arrive first, the shorter way first of all. */
static int h_scout_pass(const int32_t* fld, int dig_read) {
	static const int kRungMax = 8 * TD_H_SPAWN_SEARCH;
	static int rungs_x[8 * TD_H_SPAWN_SEARCH];
	static int rungs_y[8 * TD_H_SPAWN_SEARCH];
	static int rungs_g[8 * TD_H_SPAWN_SEARCH];
	static int levels[8 * TD_H_SPAWN_SEARCH];
	const int pool = td_horde_spawn_pool();
	for(int c = 0; c < TD_H_SITES; ++c) {
		h_anchor_x[c] = -1;
		h_anchor_y[c] = 0;
		h_anchor_z[c] = -1;
		if(c >= pool)
			continue;
		{
			int ask = h_cfg.spawn_z[c];
			int cx = h_roam_x[c], cy = h_roam_y[c];
			int best_d = -1;
			for(int r = 0; r < TD_H_SPAWN_SEARCH; ++r) {
				int nr = 0;
				for(int y = cy - r; y <= cy + r; ++y) {
					int frame = (y == cy - r || y == cy + r);
					for(int xi = 0; xi <= (frame ? 2 * r : 1); ++xi) {
						int x = frame ? (cx - r + xi) : (xi == 0 ? cx - r : cx + r);
						if(x < 0 || x >= TD_H_W || y < 0 || y >= TD_H_H)
							continue;
						if(td_horde_surf_count(x, y) <= 0)
							continue;
						{
							const int32_t* d = &fld[h_cell(x, y) * TD_H_SURF];
							int stands = 0;
							for(int k = 0; k < TD_H_SURF; ++k)
								if(d[k] >= 0) {
									stands = 1;
									break;
								}
							if(!stands)
								continue;
						}
						{
							int g = td_horde_ground(x, y);
							if(ask >= 0) {
								g = -1;
								{
									int go = TD_H_WALK_DROP + 1;
									for(int k = 0; k < td_horde_surf_count(x, y); ++k) {
										int z2 = h_surface(x, y, k);
										int off = z2 > ask ? z2 - ask : ask - z2;
										if(off > TD_H_WALK_DROP)
											continue;
										if(g < 0 || off < go) {
											g = z2;
											go = off;
										}
									}
								}
								if(g < 0)
									continue;
							}
							if(nr < kRungMax) {
								rungs_x[nr] = x;
								rungs_y[nr] = y;
								rungs_g[nr] = g;
								++nr;
							}
						}
					}
				}
				if(nr == 0)
					continue;
				/* the ring's ground level: the height most of its
				   candidates stand at, ties to the lower ground */
				for(int i = 0; i < nr; ++i)
					levels[i] = rungs_g[i];
				for(int i = 1; i < nr; ++i) {
					int v = levels[i], j = i - 1;
					while(j >= 0 && levels[j] > v) {
						levels[j + 1] = levels[j];
						--j;
					}
					levels[j + 1] = v;
				}
				{
					int level = levels[0], best_n = 0, run_n = 0;
					for(int i = 0; i < nr; ++i) {
						if(i > 0 && levels[i] != levels[i - 1])
							run_n = 0;
						++run_n;
						if(run_n >= best_n) {
							best_n = run_n;
							level = levels[i];
						}
					}
					for(int i = 0; i < nr; ++i) {
						int dzg = rungs_g[i] - level;
						if(dzg < 0)
							dzg = -dzg;
						if(dzg > TD_H_WALK_DROP)
							continue;
						{
							int d = TD_H_UNREACHABLE;
							const int32_t* dd = &fld[h_cell(rungs_x[i], rungs_y[i]) * TD_H_SURF];
							for(int k = 0; k < TD_H_SURF; ++k)
								if(dd[k] >= 0 && (d < 0 || dd[k] < d))
									d = dd[k];
							if(h_cfg.spawn_named) {
								/* a named birthplace, not a centre to read a
								   frontier from: the first reached cell at
								   the asked layer */
								if(d >= 0) {
									h_anchor_x[c] = rungs_x[i];
									h_anchor_y[c] = rungs_y[i];
									h_anchor_z[c] = rungs_g[i];
									break;
								}
								continue;
							}
							if(d > best_d) {
								best_d = d;
								h_anchor_x[c] = rungs_x[i];
								h_anchor_y[c] = rungs_y[i];
								h_anchor_z[c] = rungs_g[i];
							}
						}
					}
					if(h_cfg.spawn_named && h_anchor_x[c] >= 0)
						break;
				}
			}
		}
	}
	/* the ranking: the way in that arrives beats one that dies against a
	   cliff, the shorter way walks first of all, no anchor waits last */
	{
		struct h_way {
			int corner, end, dist, anchored;
		} ways[TD_H_SITES];
		td_horde_cell trace[4096];
		const int tcap = (int)(sizeof(trace) / sizeof(trace[0]));
		for(int c = 0; c < pool; ++c) {
			ways[c].corner = c;
			ways[c].anchored = h_anchor_x[c] >= 0;
			ways[c].end = 0;
			ways[c].dist = 0;
			if(ways[c].anchored) {
				int n = dig_read ? td_horde_trace_dig(h_anchor_x[c], h_anchor_y[c], trace, tcap)
				                 : td_horde_trace_route(h_anchor_x[c], h_anchor_y[c], trace, tcap);
				int best = TD_H_UNREACHABLE;
				const int32_t* d = &fld[h_cell(h_anchor_x[c], h_anchor_y[c]) * TD_H_SURF];
				for(int k = 0; k < TD_H_SURF; ++k)
					if(d[k] >= 0 && (best < 0 || d[k] < best))
						best = d[k];
				ways[c].dist = best;
				if(n <= 0) {
					ways[c].end = TD_H_UNREACHABLE;
				} else {
					int best_end = TD_H_UNREACHABLE;
					const int32_t* dd = &fld[h_cell(trace[n - 1].x, trace[n - 1].y) * TD_H_SURF];
					for(int k = 0; k < TD_H_SURF; ++k)
						if(dd[k] >= 0 && (best_end < 0 || dd[k] < best_end))
							best_end = dd[k];
					ways[c].end = best_end;
				}
			}
		}
		for(int i = 1; i < pool; ++i) {
			struct h_way v = ways[i];
			int j = i - 1;
			while(j >= 0) {
				const struct h_way* a = &ways[j];
				int a_first = 0;
				if(a->anchored != v.anchored)
					a_first = a->anchored;
				else if(a->anchored) {
					int a_arrives = a->end <= 1, v_arrives = v.end <= 1;
					if(a_arrives != v_arrives)
						a_first = a_arrives;
					else if(a->dist != v.dist)
						a_first = a->dist < v.dist;
					else if(a->end != v.end)
						a_first = a->end < v.end;
					else
						a_first = a->corner < v.corner;
				} else {
					a_first = a->corner < v.corner;
				}
				if(a_first)
					break;
				ways[j + 1] = ways[j];
				--j;
			}
			ways[j + 1] = v;
		}
		for(int c = 0; c < pool; ++c)
			h_rank[c] = ways[c].corner;
		for(int c = 0; c < pool; ++c)
			if(h_anchor_x[c] >= 0)
				return 1; /* the pass found a way in */
	}
	return 0;
}

/* The reading itself: the legs' pass first, the spade's only for a town
   the walls sealed whole. */
static void h_scout(void) {
	if(h_dirty)
		h_recompute();
	if(!h_scout_pass(h_dist, 0) && h_cfg.dig)
		h_scout_pass(h_dig_dist, 1);
	h_scouted = 1;
	if(h_cfg.spawn_named)
		h_draw_lot(h_phase == TD_HORDE_WAVE ? h_wave : h_wave + 1);
}

/* The wave stands on the scout's reading: the first of the ranked corners
   walks the way in, and the wave rises in a clearing on the road - the
   first cell of the route that opens a five-by-five square four voxels
   high above a floor the walk itself reaches, the anchor's own floor the
   honest room when nowhere does. */
static void h_place_wave(double now) {
	typedef struct {
		int found, x, y, z;
		int mx[27], my[27], mz[27];
		int nm;
	} site_t;
	site_t sites[TD_H_SITES];
	static const int kRoomTol = 2;
	td_horde_cell road[4096];
	const int tcap = (int)(sizeof(road) / sizeof(road[0]));
	if(!h_scouted)
		h_scout();
	if(h_cfg.spawn_named)
		h_draw_lot(h_wave);
	{
		int n = h_ball_now > 0 ? 0 : td_horde_wave_zombies(h_wave);
		int nc = td_horde_wave_points(h_wave);
		int ranks = 0, i;
		if(h_cfg.spawn_named) {
			for(int r = 0; r < h_lot_n; ++r) {
				if(h_anchor_x[h_lot[r]] < 0)
					break;
				++ranks;
			}
		} else {
			for(int r = 0; r < nc && h_anchor_x[h_rank[r]] >= 0; ++r)
				++ranks;
		}
		for(int c = 0; c < TD_H_SITES; ++c)
			sites[c].found = 0;
		h_pending_n = 0;
		for(i = 0; i < n && ranks > 0 && h_pending_n < TD_H_MAX_ZOMBIES; ++i) {
			int corner = h_cfg.spawn_named ? h_lot[i % ranks] : h_rank[i % ranks];
			/* raised below */
			{
				site_t* st = &sites[corner];
				int ax = h_anchor_x[corner], ay = h_anchor_y[corner];
				if(!st->found) {
					int bx = 0, by = 0, bz = 0;
					st->found = 1;
					st->x = ax;
					st->y = ay;
					/* a map that named its sites named a floor as well: the
					   anchor holds the site and its own layer the floor */
					if(h_cfg.spawn_named && h_anchor_z[corner] >= 0) {
						st->z = h_anchor_z[corner];
					} else {
						int bk = h_best_state(h_dist, ax, ay);
						st->z = bk >= 0 ? h_surface(ax, ay, bk) : h_surface(ax, ay, 0);
						{
							int nroad = td_horde_trace_route(ax, ay, road, tcap);
							int found = 0;
							for(int t = 0; t < nroad && !found; ++t) {
								int cand[TD_H_SURF], off[TD_H_SURF], nf = 0;
								for(int k = 0; k < TD_H_SURF; ++k) {
									int cz = h_surface(road[t].x, road[t].y, k);
									int o;
									if(cz < 0)
										break;
									if(h_dist[h_cell(road[t].x, road[t].y) * TD_H_SURF + k] < 0)
										continue;
									o = cz > road[t].z ? cz - road[t].z : road[t].z - cz;
									if(o > kRoomTol)
										continue;
									{
										int p = nf++;
										while(p > 0 && (off[p - 1] > o || (off[p - 1] == o && cand[p - 1] > cz))) {
											off[p] = off[p - 1];
											cand[p] = cand[p - 1];
											--p;
										}
										off[p] = o;
										cand[p] = cz;
									}
								}
								for(int q = 0; q < nf && !found; ++q) {
									int cx = road[t].x, cy2 = road[t].y, cz = cand[q];
									/* box_clear: the five-by-five square, four
									   voxels high, open above the floor */
									int clear = 1;
									if(cz < 4)
										clear = 0;
									if(clear) {
										uint64_t window = 0xFull << (cz - 4);
										for(int ny2 = cy2 - TD_H_ROOM_HALF; ny2 <= cy2 + TD_H_ROOM_HALF && clear; ++ny2)
											for(int nx = cx - TD_H_ROOM_HALF; nx <= cx + TD_H_ROOM_HALF && clear; ++nx) {
												if(nx < 0 || nx >= TD_H_W || ny2 < 0 || ny2 >= TD_H_H)
													continue;
												if(td_horde_column(nx, ny2) & window)
													clear = 0;
											}
									}
									if(clear) {
										st->x = cx;
										st->y = cy2;
										st->z = cz;
										found = 1;
									}
								}
							}
						}
					}
					/* the birthplaces inside the clearing: the site itself,
					   then ring by ring every column that carries its own
					   floor within kRoomTol and a body's room */
					{
						int mi = 0;
						bx = st->x;
						by = st->y;
						bz = st->z;
						st->mx[mi] = bx;
						st->my[mi] = by;
						st->mz[mi] = bz;
						++mi;
						for(int r = 1; r <= TD_H_ROOM_HALF; ++r) {
							for(int dy = -r; dy <= r; ++dy) {
								for(int dx = -r; dx <= r; ++dx) {
									int vx, vy;
									if(dy > -r && dy < r && dx > -r && dx < r)
										continue; /* the ring only */
									vx = st->x + dx;
									vy = st->y + dy;
									if(vx < 0 || vx >= TD_H_W || vy < 0 || vy >= TD_H_H)
										continue;
									{
										int bz2 = -1, bo = 0;
										for(int k = 0; k < td_horde_surf_count(vx, vy); ++k) {
											int z2 = h_surface(vx, vy, k);
											int off = z2 > st->z ? z2 - st->z : st->z - z2;
											int clear_of;
											if(off > kRoomTol)
												continue;
											/* clear_of: the floor's own column and every
											   side, four open voxels above it */
											clear_of = z2 >= 4;
											if(clear_of) {
												uint64_t window = 0xFull << (z2 - 4);
												static const int kCx[4] = {1, -1, 0, 0};
												static const int kCy[4] = {0, 0, 1, -1};
												if(td_horde_column(vx, vy) & window)
													clear_of = 0;
												for(int k = 0; k < 4 && clear_of; ++k) {
													int nx = vx + kCx[k], ny2 = vy + kCy[k];
													if(nx < 0 || nx >= TD_H_W || ny2 < 0 || ny2 >= TD_H_H)
														continue;
													if(td_horde_column(nx, ny2) & window)
														clear_of = 0;
												}
											}
											if(!clear_of)
												continue;
											if(bz2 < 0 || off < bo) {
												bz2 = z2;
												bo = off;
											}
										}
										if(bz2 >= 0 && mi < (int)(sizeof(st->mx) / sizeof(st->mx[0]))) {
											st->mx[mi] = vx;
											st->my[mi] = vy;
											st->mz[mi] = bz2;
											++mi;
										}
									}
								}
							}
						}
						st->nm = mi;
					}
				}
				/* the leader takes the site itself; the rest fill the
				   clearing around it, never piling on the leader */
				{
					int nm = st->nm;
					int mi = 0;
					if(i > 0 && nm > 1)
						mi = 1 + (i - 1) % (nm - 1);
					h_pending[h_pending_n].x = st->mx[mi];
					h_pending[h_pending_n].y = st->my[mi];
					h_pending[h_pending_n].z = st->mz[mi];
					h_pending[h_pending_n].at = now + (double)i * h_cfg.spawn_interval;
					h_pending[h_pending_n].corner = corner;
					++h_pending_n;
				}
			}
		}
		/* the due order, the earliest out first */
		for(int i = 1; i < h_pending_n; ++i) {
			td_horde_spawn_at v = h_pending[i];
			int j = i - 1;
			while(j >= 0 && h_pending[j].at > v.at) {
				h_pending[j + 1] = h_pending[j];
				--j;
			}
			h_pending[j + 1] = v;
		}
		h_placed = h_pending_n;
	}
}

/* --- the phases ---------------------------------------------------------------- */

static void h_begin_wave(double now) {
	++h_wave;
	h_phase = TD_HORDE_WAVE;
	/* take the boss count set for this wave, then clear it for
	   the next one */
	h_ball_now = h_ball_next;
	h_ball_next = 0;
	h_net_fired = 0;
	/* a boss wave loads no net: it ends when the last boss
	   dies, or on /clearwave, never on the clock */
	h_deadline = h_ball_now > 0 ? -1.0
	    : (h_cfg.wave_safety_seconds > 0.0
	           ? now + h_cfg.wave_safety_seconds : -1.0);
	h_place_wave(now);
}

void td_horde_tick(double now) {
	if(!h_on)
		return;
	if(h_dirty && now - h_field_at >= h_cfg.field_period) {
		h_recompute();
		h_field_at = now;
	}
	switch(h_phase) {
		case TD_HORDE_PREP:
			if(!h_scouted)
				h_scout();
			if(now >= h_phase_until)
				h_begin_wave(now);
			break;
		case TD_HORDE_WAVE:
			if(h_deadline >= 0.0 && !h_net_fired && now >= h_deadline)
				h_net_fired = 1; /* latched: the host clears the wave */
			if(td_horde_wave_cleared()) {
				if(h_cfg.wave_count_max > 0 && h_wave >= h_cfg.wave_count_max) {
					h_phase = TD_HORDE_VICTORY;
					break;
				}
				h_phase = TD_HORDE_INTERMISSION;
				h_phase_until = now + h_cfg.intermission_seconds;
				h_core_hp = h_core_hp + h_cfg.core_mend < h_cfg.core_hp ? h_core_hp + h_cfg.core_mend : h_cfg.core_hp;
				if(h_cfg.roam_spawns)
					h_roam();
			}
			break;
		case TD_HORDE_INTERMISSION:
			if(!h_scouted)
				h_scout();
			if(now >= h_phase_until)
				h_begin_wave(now);
			break;
		default:
			break;
	}
}

int td_horde_take_due(td_horde_spawn_at* out, int max, double now) {
	int n = 0;
	if(!out || max <= 0)
		return 0;
	while(h_pending_n > 0 && h_pending[0].at <= now && n < max) {
		out[n++] = h_pending[0];
		--h_pending_n;
		for(int i = 0; i < h_pending_n; ++i)
			h_pending[i] = h_pending[i + 1];
	}
	if(n > 0)
		h_up += n;
	return n;
}

void td_horde_on_zombie_killed(void) {
	if(h_up > 0)
		h_up -= 1;
}

void td_horde_on_core_damaged(int amount) {
	h_core_hp = h_core_hp - amount;
	if(h_core_hp < 0)
		h_core_hp = 0;
	if(h_core_hp == 0) {
		h_phase = TD_HORDE_DEFEAT;
		h_pending_n = 0;
	}
}

void td_horde_clear_wave(double now) {
	h_pending_n = 0;
	h_up = 0;
	h_core_hp = h_cfg.core_hp;
	h_net_fired = 0;
	h_deadline = -1.0;
	h_ball_now = 0;
	if(h_phase == TD_HORDE_DEFEAT) {
		h_phase = TD_HORDE_INTERMISSION;
		h_phase_until = now + h_cfg.intermission_seconds;
	}
}

int td_horde_fronts(int wave) {
	if(h_cfg.spawn_named) {
		int fronts = 0;
		for(int r = 0; r < h_lot_n; ++r) {
			if(h_anchor_x[h_lot[r]] < 0)
				break;
			++fronts;
		}
		return fronts;
	}
	{
		int nc = td_horde_wave_points(wave);
		int fronts = 0;
		for(int r = 0; r < nc && h_anchor_x[h_rank[r]] >= 0; ++r)
			++fronts;
		return fronts;
	}
}

int td_horde_ranked_corner(int rank) {
	if(rank < 0 || rank >= TD_H_SITES)
		return -1;
	/* a named pool's fronts are drawn by lot: the reading walks the
	   fronts the wave itself opens, the drawn in their drawn order -
	   the scout's rank alone would paint the ways in from fronts the
	   wave never opens */
	if(h_cfg.spawn_named && rank < h_lot_n)
		return h_lot[rank];
	return h_rank[rank];
}

int td_horde_spawn_pool(void) {
	if(!h_cfg.spawn_named || h_cfg.spawn_count < 1)
		return TD_H_SITES;
	return h_cfg.spawn_count < TD_H_SITES ? h_cfg.spawn_count : TD_H_SITES;
}

int td_horde_corner_anchor(int corner, int* x, int* y) {
	if(corner < 0 || corner >= TD_H_SITES)
		return 0;
	if(h_anchor_x[corner] < 0)
		return 0;
	if(x)
		*x = h_anchor_x[corner];
	if(y)
		*y = h_anchor_y[corner];
	return 1;
}

/* --- the wave's own arithmetic ---------------------------------------------------- */

int td_horde_wave_target(int wave) {
	int w = wave < 1 ? 1 : wave;
	int t;
	if(w <= 5)
		t = 5 + 5 * (w - 1);
	else if(w <= 10)
		t = 25 + 10 * (w - 5);
	else
		t = 75 + 20 * (w - 10);
	{
		int scale = h_cfg.wave_scale < 0 ? 0 : h_cfg.wave_scale;
		t = t * scale / 100;
	}
	return t < 1 ? 1 : t;
}

int td_horde_wave_points(int wave) {
	int pool = td_horde_spawn_pool();
	int cap = h_cfg.spawn_point_cap < 1 ? 1 : (h_cfg.spawn_point_cap > TD_H_SITES ? TD_H_SITES : h_cfg.spawn_point_cap);
	if(cap > pool)
		cap = pool;
	{
		int w = wave < 1 ? 1 : wave;
		return w < cap ? w : cap;
	}
}

int td_horde_wave_pack(int wave) {
	int points = td_horde_wave_points(wave);
	int want = td_horde_wave_target(wave);
	if(want < 1)
		want = 1;
	return (want + points - 1) / points;
}

int td_horde_wave_zombies(int wave) {
	int z = td_horde_wave_points(wave) * td_horde_wave_pack(wave);
	return z > TD_H_MAX_ZOMBIES ? TD_H_MAX_ZOMBIES : z;
}

/* --- the state the host reads ------------------------------------------------------ */

int td_horde_phase(void) {
	return h_phase;
}

int td_horde_wave(void) {
	return h_wave;
}

int td_horde_core_hp(void) {
	return h_core_hp;
}

int td_horde_core_max_hp(void) {
	return h_cfg.core_hp;
}

/* The plating the store sells: the ceiling climbs by the amount, the
   wound it stands with it - the mend and the bites keep the same
   ceiling, whatever it has climbed to. */
void td_horde_add_core_max_hp(int amount) {
	h_cfg.core_hp += amount;
	if(h_cfg.core_hp < 1)
		h_cfg.core_hp = 1;
	h_core_hp += amount;
	if(h_core_hp < 0)
		h_core_hp = 0;
}

int td_horde_up(void) {
	return h_up;
}

int td_horde_placed(void) {
	return h_placed;
}

int td_horde_wave_cleared(void) {
	return h_pending_n == 0 && h_up <= 0 && h_hold <= 0;
}

int td_horde_safety_fired(void) {
	return h_net_fired;
}

void td_horde_ball_wave_next(int balls) {
	h_ball_next = balls;
}

void td_horde_balls_standing(int standing) {
	h_hold = standing;
}

int td_horde_spawn_site(int corner, int* x, int* y) {
	if(corner < 0 || corner >= TD_H_SITES)
		return 0;
	if(x)
		*x = h_cfg.spawn_x[corner];
	if(y)
		*y = h_cfg.spawn_y[corner];
	return 1;
}

double td_horde_phase_left(double now) {
	if(h_phase == TD_HORDE_PREP || h_phase == TD_HORDE_INTERMISSION)
		return h_phase_until - now;
	return -1.0;
}

int td_horde_running(void) {
	return h_on;
}

/* --- the life ---------------------------------------------------------------------- */

int td_horde_start(const td_horde_config* cfg, td_horde_column_fn load, void* ctx) {
	if(!cfg || !load)
		return 0;
	td_horde_stop();
	h_cols = (uint64_t*)malloc((size_t)TD_H_CELLS * sizeof(uint64_t));
	h_surf_z = (int16_t*)malloc((size_t)TD_H_CELLS * TD_H_SURF * sizeof(int16_t));
	h_surf_n = (int8_t*)malloc((size_t)TD_H_CELLS);
	h_dist = (int32_t*)malloc((size_t)TD_H_CELLS * TD_H_SURF * sizeof(int32_t));
	h_dig_dist = (int32_t*)malloc((size_t)TD_H_CELLS * TD_H_SURF * sizeof(int32_t));
	h_veto_dist = (int32_t*)malloc((size_t)TD_H_CELLS * TD_H_SURF * sizeof(int32_t));
	h_hunt_dist = (int32_t*)malloc((size_t)TD_H_CELLS * TD_H_SURF * sizeof(int32_t));
	h_heap_d = (int32_t*)malloc((size_t)(1 << 20) * sizeof(int32_t));
	h_heap_s = (int32_t*)malloc((size_t)(1 << 20) * sizeof(int32_t));
	if(!h_cols || !h_surf_z || !h_surf_n || !h_dist || !h_dig_dist || !h_veto_dist ||
	   !h_hunt_dist || !h_heap_d || !h_heap_s) {
		td_horde_stop();
		return 0;
	}
	h_heap_cap = 1 << 20;
	h_heap_n = 0;
	h_cfg = *cfg;
	for(int y = 0; y < TD_H_H; ++y) {
		for(int x = 0; x < TD_H_W; ++x) {
			uint64_t col = 0;
			if(!load(ctx, x, y, &col)) {
				td_horde_stop();
				return 0;
			}
			h_cols[h_cell(x, y)] = col;
		}
	}
	h_rng = (uint64_t)time(NULL) ^ 0x9E3779B97F4A7C15ULL;
	if(h_rng == 0)
		h_rng = 0x2545F4914F6CDD1DULL;
	for(int c = 0; c < TD_H_SITES; ++c) {
		h_roam_x[c] = h_cfg.spawn_x[c];
		h_roam_y[c] = h_cfg.spawn_y[c];
	}
	h_lot_wave = -1;
	h_lot_n = 0;
	for(int c = 0; c < TD_H_SITES; ++c)
		h_rank[c] = c;
	if(h_cfg.roam_spawns)
		h_roam();
	h_core_hp = h_cfg.core_hp;
	h_recompute();
	h_phase = TD_HORDE_PREP;
	h_wave = 0;
	h_up = 0;
	h_placed = 0;
	h_pending_n = 0;
	h_net_fired = 0;
	h_deadline = -1.0;
	h_ball_next = 0;
	h_ball_now = 0;
	h_hold = 0;
	h_phase_until = 0.0; /* unarmed: the host's restart(now) arms the prep */
	h_field_at = 0.0;
	h_on = 1;
	return 1;
}

void td_horde_stop(void) {
	free(h_cols);
	free(h_surf_z);
	free(h_surf_n);
	free(h_dist);
	free(h_dig_dist);
	free(h_veto_dist);
	free(h_hunt_dist);
	free(h_heap_d);
	free(h_heap_s);
	h_cols = NULL;
	h_surf_z = NULL;
	h_surf_n = NULL;
	h_dist = h_dig_dist = h_veto_dist = NULL;
	h_hunt_dist = NULL;
	h_hunt_x = -1;
	h_hunt_y = -1;
	h_hunt_at = -1e9;
	h_heap_d = h_heap_s = NULL;
	h_heap_cap = 0;
	h_heap_n = 0;
	h_on = 0;
}

void td_horde_map_edit(int x, int y, int z, int solid) {
	if(!h_on || x < 0 || x >= TD_H_W || y < 0 || y >= TD_H_H || z < 0 || z >= TD_H_D)
		return;
	{
		uint64_t* col = &h_cols[h_cell(x, y)];
		if(solid)
			*col |= 1ull << z;
		else
			*col &= ~(1ull << z);
	}
	h_dirty = 1;
}

/* The core's own word: the column walks to a new cell and everything
   that follows it follows at once - the field the legs walk is staled
   the same way an edit of the map stales it, so the dead turn to it at
   their own next reading. */
void td_horde_move_core(int x, int y, int top_z) {
	if(!h_on)
		return;
	h_cfg.core_x = x;
	h_cfg.core_y = y;
	h_cfg.core_top_z = top_z;
	h_dirty = 1;
}

/* The scale the coming wave's size is taken at, in hundredths: the
   host thins a boomer round to its own share while the wave still
   waits, and stands the scale back at the whole between them. */
void td_horde_set_wave_scale(int scale) {
	h_cfg.wave_scale = scale;
}

void td_horde_restart(double now) {
	h_phase = TD_HORDE_PREP;
	h_wave = 0;
	h_up = 0;
	h_core_hp = h_cfg.core_hp;
	h_pending_n = 0;
	h_net_fired = 0;
	h_deadline = -1.0;
	h_ball_next = 0;
	h_ball_now = 0;
	h_hold = 0;
	h_phase_until = now + h_cfg.prep_seconds;
	h_recompute();
}
