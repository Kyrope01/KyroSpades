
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

#ifndef PLAYER_H
#define PLAYER_H

#include <stdbool.h>

#include "aabb.h"
#include "network.h"

/* Protocol player IDs run from 0 through 254. ID 255 is the server's
   pseudo-player for actions such as kills, block changes and system messages.
   Keep a storage slot for that sentinel, but never count it as a real player. */
#define PLAYER_ID_SERVER 255
#define PLAYER_COUNT_MAX PLAYER_ID_SERVER
#define PLAYERS_MAX (PLAYER_ID_SERVER + 1)
#define TEAM_1 0
#define TEAM_2 1
#define TEAM_SPECTATOR 255

extern struct GameState {
	struct Team {
		char name[11];
		unsigned char red, green, blue;
	} team_1;
	struct Team team_2;
	unsigned char gamemode_type;
	union Gamemodes gamemode;
	struct {
		unsigned char team_capturing, tent;
		float progress, rate, update;
	} progressbar;
} gamestate;

#define GAMEMODE_CTF 0
#define GAMEMODE_TC 1

extern int button_map[3];

extern unsigned char local_player_id;
extern unsigned char local_player_health;
extern unsigned char local_player_blocks;
extern unsigned char local_player_grenades;
extern unsigned char local_player_ammo, local_player_ammo_reserved;
extern unsigned char local_player_respawn_time;
extern float local_player_death_time;
extern unsigned char local_player_respawn_cnt_last;
extern unsigned char local_player_newteam;
extern unsigned char local_player_lasttool;

extern float local_player_last_damage_timer;
extern float local_player_last_damage_x;
extern float local_player_last_damage_y;
extern float local_player_last_damage_z;

extern char local_player_drag_active;
extern int local_player_drag_x;
extern int local_player_drag_y;
extern int local_player_drag_z;
extern int local_player_drag_amount;

extern int player_intersection_type;
extern int player_intersection_player;
extern float player_intersection_dist;

struct player_intersection {
	bool head;
	bool torso;
	bool leg_left;
	bool leg_right;
	bool arms;
	union {
		struct {
			float head;
			float torso;
			float leg_left;
			float leg_right;
			float arms;
		};
		float values[5];
	} distance;
};

bool player_intersection_exists(struct player_intersection* s);
int player_intersection_choose(struct player_intersection* s, float* distance);
/* Legacy ZeroSpades servers identify the undead by team name. The Player Outfit
   extension provides an explicit Undead outfit when the server supports it. */
bool player_team_is_zombie(unsigned char team);

extern float tactical_sprint_amount;
extern float weapon_raise_state;
extern struct Player {
	char name[17];
	struct Position {
		float x, y, z;
	} pos;
	struct Orientation {
		float x, y, z;
	} orientation;
	AABB bb_2d;
	struct Orientation orientation_smooth;
	/* Set once the server has reported a real orientation for this player.
	   Until then orientation_smooth is only the team's default spawn facing,
	   which is unrelated to where the player actually spawns looking, so the
	   first reported orientation is adopted instead of smoothed towards. */
	unsigned char has_network_orientation;
	struct Position gun_pos;
	struct Position casing_dir;
	float gun_shoot_timer;
	int ammo, ammo_reserved;
	float spade_use_timer;
	unsigned char spade_used, spade_use_type;
	unsigned int score;
	unsigned char team, weapon, held_item;
	unsigned char outfit; /* resolved Player Outfit ID; 1 is Undead */
	unsigned char alive, connected;
	float item_showup, item_disabled, items_show_start, weapon_last_shot;
	unsigned char items_show;
	union {
		unsigned int packed;
		struct {
			unsigned char red, green, blue;
		};
	} block;
	struct {
		union {
			unsigned char packed; // useful to load PacketInput quickly
			struct {
				unsigned char up : 1;
				unsigned char down : 1;
				unsigned char left : 1;
				unsigned char right : 1;
				unsigned char jump : 1;
				unsigned char crouch : 1;
				unsigned char sneak : 1;
				unsigned char sprint : 1;
			};
		} keys;
		union {
			unsigned char packed;
			struct {
				unsigned char lmb : 1;
				unsigned char rmb : 1;
				float lmb_start, rmb_start;
			};
		} buttons;
	} input;

	struct {
		unsigned char jump, airborne, wade;
		float lastclimb;
		struct Velocity {
			float x, y, z;
		} velocity;
		struct Position eye;
	} physics;

	struct {
		float feet_started, feet_started_cycle;
		char feet_cylce;
		float tool_started;
	} sound;

	/* Previous fixed-tick state, used by the render interpolation
	   (partial ticks, Minecraft-style). Snapshotted by
	   player_snapshot_prev() right before every 60 Hz physics tick. */
	struct Position prev_pos, prev_eye;

	/* Correction blending: when the server repositions this player,
	   the simulation snaps to the authoritative value instantly but the
	   RENDERED position keeps this decaying offset so the on-screen
	   motion glides instead of teleporting (Source-style error
	   smoothing, view-only). */
	struct Position net_offset;

	/* Last authoritative position received for this player
	   (WorldUpdate) + arrival time, for velocity refresh and
	   adaptive blending. */
	struct Position server_pos;
	float server_pos_time;
} players[PLAYERS_MAX];
// pyspades/pysnip/piqueserver sometimes uses ids that are out of range

#define CORPSE_MAX 256

struct CorpseEntry {
	int active;
	int player_id;
	struct Position pos;
	struct Orientation orientation;
	struct Orientation orientation_smooth;
	struct Velocity velocity;
	unsigned char team;
	unsigned char is_zombie;
	unsigned char outfit;
};

extern struct CorpseEntry corpses[CORPSE_MAX];

void player_on_held_item_change(struct Player* p);
int player_can_spectate(struct Player* p);
float player_section_height(int section);
void player_init(void);

/* Render interpolation / correction blending (movement feel) */
extern float physics_tick_alpha;        /* 0..1 fraction into the current physics tick */
extern struct Position view_offset;     /* decaying camera offset for the local player */
void player_snapshot_prev(void);        /* call right before every fixed physics tick */
void player_prev_snap(int id);          /* discard interpolation history (teleports/spawns) */
void player_render_interpolate_begin(void);
void player_render_interpolate_end(void);
void player_net_correct(int id, float nx, float ny, float nz); /* remote players */
void player_local_correct(float nx, float ny, float nz);       /* local player (view_offset) */
void player_set_orientation(int id, float x, float y, float z); /* remote players */
float player_height(const struct Player* p);
float player_height2(const struct Player* p);
void player_reposition(struct Player* p);
/* locked=1 advances fixed-step player movement/collision. locked=0 updates
   render-rate remote orientation/correction smoothing and corpse simulation;
   it must not run authoritative player movement a second time. */
void player_update(float dt, int locked);
void player_render_all(void);
void player_render(struct Player* p, int id);
void player_collision(const struct Player* p, Ray* ray, struct player_intersection* intersects);
void player_reset(struct Player* p);
void player_outfit_ext_set_negotiated(bool supported);
void player_outfit_ext_reset_map(void);
void player_outfit_ext_reset_player(unsigned char player_id);
void player_outfit_ext_set_player(unsigned char player_id, unsigned char outfit, unsigned char colour);
/* The team whose colour this player's model wears while the outfit extension is
   negotiated: the Set Outfit Colour when it names a team, else their own. */
unsigned char player_outfit_ext_colour(unsigned char player_id);
void player_outfit_ext_set_teams(const unsigned char* entries, int length);
void player_outfit_ext_apply_player(unsigned char player_id);
bool player_uses_undead_outfit(const struct Player* p);
int player_move(struct Player* p, float fsynctics, int id);
int player_uncrouch(struct Player* p);
int overlaps_with_player(int bx, int by, int bz);
/* Placement reach and player overlap, in map coordinates. */
bool player_block_in_range(int bx, int by, int bz);
/* Attempt one local block build; false if the target/cooldown is invalid. */
bool player_try_place_block(void);
int* player_block_pick(void);
void player_edit_mode_update(void);
void player_update_pending_block(void);
void player_cancel_pending_block(void);
void player_save_corpse(int player_id);
void player_clear_corpses(void);
void player_update_corpses(float dt);
void player_render_corpses(void);

#endif
