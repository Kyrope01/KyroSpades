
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

#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "aimtrainer.h"
#include "demo.h"
#include <float.h>
#include <math.h>
#include <limits.h>

#include "common.h"
#include "camera.h"
#include "block_placement.h"
#include "player.h"
#include "sound.h"
#include "map.h"
#include "matrix.h"
#include "model.h"
#include "font.h"
#include "cameracontroller.h"
#include "config.h"
#include "glx.h"
#include "tracer.h"
#include "weapon.h"
#include "window.h"
#include "particle.h"
#include "hud.h"
#include "teamplay.h"
#include "bloodmarks.h"
#include "damagenumbers.h"
#include "lighting.h"
#include "muzzleflash.h"
#include "flashlight_ext.h"
#include "edit_mode.h"
#include "vr_presence_ext.h"
#include "smoke_ext.h"
#include "smoke_ext_outfits.h"
#include "smoke_ext_store.h"
#include <math.h>
#include "cameracontroller.h"
bool player_team_is_zombie(unsigned char team) {
	const char* source;
	char name[sizeof(gamestate.team_1.name) + 1];
	size_t start = 0, end, length;

	if(team == TEAM_1)
		source = gamestate.team_1.name;
	else if(team == TEAM_2)
		source = gamestate.team_2.name;
	else
		return false;

	length = strlen(source);
	end = length;
	while(start < end && isspace((unsigned char)source[start]))
		start++;
	while(end > start && isspace((unsigned char)source[end - 1]))
		end--;
	length = end - start;
	if(length >= sizeof(name))
		return false;
	for(size_t i = 0; i < length; i++)
		name[i] = (char)tolower((unsigned char)source[start + i]);
	name[length] = '\0';
	return strcmp(name, "zombie") == 0 || strcmp(name, "zombies") == 0;
}

/* Draft ZeroSpades Player Outfit extension state. The override is kept
   separately from Player so Set Outfit can arrive before Create/Existing
   Player, as the extension requires. 255 means "use the current team outfit". */
static unsigned char player_outfit_overrides[PLAYERS_MAX];
/* The team whose colour an override wears, from the Set Outfit Colour byte:
   0, 1, or 255 for the player's own. */
static unsigned char player_outfit_colours[PLAYERS_MAX];
static unsigned char player_team_outfits[256];
static bool player_outfit_extension_negotiated;
static bool player_outfit_colours_initialised;
static bool player_team_outfits_received;

static unsigned char player_outfit_resolve(unsigned char player_id, unsigned char team) {
	unsigned char outfit = player_outfit_overrides[player_id];
	if(outfit == 255) {
		if(player_outfit_extension_negotiated || player_team_outfits_received)
			outfit = player_team_outfits[team];
		else
			outfit = player_team_is_zombie(team) ? 1 : 0;
	}
	/* The outfit ids now name whole model sets, resolved at render time. */
	return outfit;
}

/* A static array starts at zero, which here means "team 1's colour"; every id
   starts out wearing its own. */
static void player_outfit_colours_init(void) {
	if(player_outfit_colours_initialised)
		return;
	player_outfit_colours_initialised = true;
	memset(player_outfit_overrides, 255, sizeof(player_outfit_overrides));
	memset(player_outfit_colours, 255, sizeof(player_outfit_colours));
}

void player_outfit_ext_set_negotiated(bool supported) {
	player_outfit_colours_init();
	/* Negotiation happens once per connection, so this is where a previous
	   server's per-player outfits and colours are forgotten. */
	memset(player_outfit_overrides, 255, sizeof(player_outfit_overrides));
	memset(player_outfit_colours, 255, sizeof(player_outfit_colours));
	player_outfit_extension_negotiated = supported;
	if(!supported) {
		player_team_outfits_received = false;
		memset(player_team_outfits, 0, sizeof(player_team_outfits));
	}
}

void player_outfit_ext_reset_map(void) {
	player_outfit_colours_init();
	/* Team Outfits lasts for the connection; Map Start only clears per-player
	   outfit overrides, as specified by the extension. */
	memset(player_outfit_overrides, 255, sizeof(player_outfit_overrides));
	memset(player_outfit_colours, 255, sizeof(player_outfit_colours));
	for(int i = 0; i < PLAYERS_MAX; i++)
		players[i].outfit = 0;
}

void player_outfit_ext_reset_player(unsigned char player_id) {
	player_outfit_overrides[player_id] = 255;
	player_outfit_colours[player_id] = 255;
	players[player_id].outfit = 0;
}

void player_outfit_ext_set_player(unsigned char player_id, unsigned char outfit, unsigned char colour) {
	player_outfit_overrides[player_id] = outfit;
	/* Only 0, 1 and 255 name a colour; anything else leaves the player in
	   their own team's, as an absent Colour would. */
	player_outfit_colours[player_id] = colour == 0 || colour == 1 ? colour : 255;
	if(players[player_id].connected)
		players[player_id].outfit = player_outfit_resolve(player_id, players[player_id].team);
}

unsigned char player_outfit_ext_colour(unsigned char player_id) {
	unsigned char colour = player_outfit_colours[player_id];
	return colour == 0 || colour == 1 ? colour : players[player_id].team;
}

void player_outfit_ext_set_teams(const unsigned char* entries, int length) {
	if(length < 0 || (length % 2) != 0 || (length > 0 && !entries))
		return;
	memset(player_team_outfits, 0, sizeof(player_team_outfits));
	for(int i = 0; i < length; i += 2) {
		unsigned char team = entries[i];
		unsigned char outfit = entries[i + 1];
		if(team > 1) /* only teams 0 and 1 exist; the rest are ignored */
			continue;
		player_team_outfits[team] = outfit;
	}
	player_team_outfits_received = true;
}

void player_outfit_ext_apply_player(unsigned char player_id) {
	players[player_id].outfit = player_outfit_resolve(player_id, players[player_id].team);
}

bool player_uses_undead_outfit(const struct Player* p) {
	return p && p->outfit == 1;
}

/* The outfit is drawn in the colour the server named where the normal uniform
   would be; the held tool and weapon keep the player's own team colour.

   The HUD's team-selector previews are not player slots: hud.c renders them with
   PLAYERS_MAX as the id, so they must take the model's own team. Indexing
   `players` with that id reads past the array, which painted both previews in
   whichever team colour happened to sit in the adjacent memory. */
static unsigned char player_model_team(const struct Player* p, int id) {
	if(id < 0 || id >= PLAYERS_MAX)
		return p->team;
	if(!player_outfit_extension_negotiated)
		return players[id].team;
	return player_outfit_ext_colour((unsigned char)id);
}

/* Light the model about to be drawn.

   A HUD preview is not a world object: hud.c builds it on the stack with its
   position at the origin, so kv6_calclight() sampled the map's corner and shaded
   both team-selector models with that corner's sun occlusion - they came out as
   the same near-black silhouette, which is what made their team colours
   unreadable. (-1, -1, -1) is the engine's "full sun, no map position" form,
   the same one the Skins preview uses. */
static void player_model_light(const struct Player* p, int id) {
	if(id < 0 || id >= PLAYERS_MAX)
		kv6_calclight(-1, -1, -1);
	else
		kv6_calclight(p->pos.x, p->pos.y, p->pos.z);
}

static float os_sprint_state=0, os_sprint_smooth=0, os_raise_state=1, os_last_time=0, os_aim_state=0, os_aim_smooth=0;
float tactical_sprint_amount = 0.0f; // exposed for HUD crosshair hide
float weapon_raise_state = 1.0f;      // exposed for dynamic custom crosshair gap
/* First-person look sway state. Keeping this across render frames lets mouse
   deltas be filtered instead of snapping the arms once per input event. */
static float os_sway_x=0, os_sway_y=0, os_last_rot_x=0, os_last_rot_y=0;
static int os_sway_initialized=0;
static float os_lerp_smooth(float cur,float tgt,float dt,float p){float f=1.0f-powf(p,dt);return cur+(tgt-cur)*f;}

static void player_draw_esp_body(struct Player* p, unsigned char red, unsigned char green, unsigned char blue, int filled);
static void player_esp_team_color(int team, unsigned char* red, unsigned char* green, unsigned char* blue);

struct GameState gamestate;

// Check if a player is obscured from the camera's viewpoint
static int player_is_obscured(struct Player* p) {
        struct Camera_HitType hit;
        float tx = p->physics.eye.x;
        float ty = p->physics.eye.y + player_height(p) * 0.5F;
        float tz = p->physics.eye.z;
        /* In first person the ray starts inside our own hitbox. Including
           ourselves makes the nearest hit PLAYER instead of the wall, so
           Teamplay ESP can show only the HUD name while its box is skipped. */
        float dx = tx - camera_x, dy = ty - camera_y, dz = tz - camera_z;
        float distance = sqrtf(dx * dx + dy * dy + dz * dz);
        /* A wall beyond the target cannot obscure it, even if the ray
           misses its animated hitbox. Keep other player hits in the test. */
        camera_hit_mask(&hit, local_player_id, camera_x, camera_y, camera_z,
                        dx, dy, dz, distance);
        // Player is obscured if terrain is hit before the player hitbox.
        return hit.type == CAMERA_HITTYPE_BLOCK;
}

// Check if a player is within frustum and render distance
static int player_in_view(struct Player* p) {
	float rd = settings.render_distance + 2.0F;
	return camera_CubeInFrustum(p->pos.x, p->pos.y, p->pos.z, 1.0F, 2.0F)
	       && distance2D(p->pos.x, p->pos.z, camera_x, camera_z) <= rd * rd;
}

/* ZeroSpades' build box and 3-block Chebyshev range, transformed from
   protocol-down coordinates to the map-up coordinates used by KS. */
int overlaps_with_player(int bx, int by, int bz) {
    if(camera_mode != CAMERAMODE_FPS || local_player_id == PLAYER_ID_SERVER)
        return 0;
    struct Player* p = &players[local_player_id];
    if(!p->alive || p->team == TEAM_SPECTATOR)
        return 0;
    return block_placement_overlaps(bx, by, bz, p->physics.eye.x, p->physics.eye.y,
                                    p->physics.eye.z, p->input.keys.crouch);
}

bool player_block_in_range(int bx, int by, int bz) {
    const struct Player* p = &players[local_player_id];
    return block_placement_in_range(bx, by, bz, p->physics.eye.x, p->physics.eye.y, p->physics.eye.z);
}

int button_map[3];

struct CorpseEntry corpses[CORPSE_MAX];

unsigned char local_player_id = 0;
unsigned char local_player_health = 100;
unsigned char local_player_blocks = 50;
unsigned char local_player_grenades = 3;
unsigned char local_player_ammo, local_player_ammo_reserved;
unsigned char local_player_respawn_time = 0;
float local_player_death_time = 0.0F;
unsigned char local_player_respawn_cnt_last = 255;
unsigned char local_player_newteam;
unsigned char local_player_lasttool;

float local_player_last_damage_timer;
float local_player_last_damage_x;
float local_player_last_damage_y;
float local_player_last_damage_z;

char local_player_drag_active = 0;
int local_player_drag_x;
int local_player_drag_y;
int local_player_drag_z;
int local_player_drag_amount = 0;

int player_intersection_type = -1;
int player_intersection_player = 0;
float player_intersection_dist = 1024.0F;

struct Player players[PLAYERS_MAX];

/* Keep a short click during a jump until the player clears the target. This
   remains server-authoritative: neither the map nor stock is predicted. */
static bool pending_block;
static int pending_x, pending_y, pending_z;

void player_cancel_pending_block(void) { pending_block = false; }

static bool build_context_valid(void) {
    bool editing = edit_mode_local();
    if(!network_connected || !network_logged_in || network_map_transfer || demo_is_playing() ||
       local_player_id == PLAYER_ID_SERVER || button_map[1] || screen_current != SCREEN_NONE ||
       chat_input_mode != CHAT_NO_INPUT || !hud_active->render_world)
        return false;
    const struct Player* p = &players[local_player_id];
    if(editing) {
        bool spectating = p->team == TEAM_SPECTATOR || camera_mode == CAMERAMODE_SPECTATOR;
        return p->connected && p->held_item == TOOL_BLOCK && !p->input.keys.sprint
               && (camera_mode == CAMERAMODE_FPS || spectating);
    }
    if(camera_mode != CAMERAMODE_FPS || !local_player_blocks)
        return false;
    return p->connected && p->alive && p->team != TEAM_SPECTATOR &&
           p->held_item == TOOL_BLOCK && !p->input.keys.sprint;
}

static bool block_target_valid(int x, int y, int z) {
    bool editing = edit_mode_local();
    if(x < 0 || x >= map_size_x || y < (editing ? 1 : 2) || y >= map_size_y ||
       z < 0 || z >= map_size_z || !map_isair(x, y, z))
        return false;
    if(editing)
        return true; /* unlimited distance and air building */
    if(!player_block_in_range(x, y, z))
        return false;
    static const int dirs[6][3] = {{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1}};
    for(int i = 0; i < 6; ++i) {
        int nx=x+dirs[i][0], ny=y+dirs[i][1], nz=z+dirs[i][2];
        if(nx >= 0 && nx < map_size_x && ny >= 0 && ny < map_size_y && nz >= 0 && nz < map_size_z &&
           !map_isair(nx,ny,nz)) return true;
    }
    return false;
}

static bool send_block(int x, int y, int z) {
    struct Player* p = &players[local_player_id];
    bool editing = edit_mode_local();
    static double last_edit_build = -1.0;
    if(editing && last_edit_build == window_time()) return false;
    if(!build_context_valid() || (!editing && window_time() - p->item_showup < 0.5F) ||
       !block_target_valid(x,y,z) || (!editing && overlaps_with_player(x,y,z))) return false;
    struct PacketBlockAction blk = {0};
    blk.player_id = local_player_id;
    blk.action_type = ACTION_BUILD;
    blk.x = x; blk.y = z; blk.z = 63-y;
    network_sync_build_state();
    network_send(PACKET_BLOCKACTION_ID, &blk, sizeof(blk));
    /* Stock is server-authoritative through PlayerProperties/Restock, but
       waiting for the echo would make the HUD lag a full round trip. Predict
       the decrement here only -- the echo handlers must not decrement again
       or every build is counted twice and the stock never refills correctly.
       In Edit Mode the player never runs out of blocks, so no stock moves.
       the tower spends no block: its own store (smoke_ext_store) stands down
       the prediction too. */
    if(!smoke_ext_store() && local_player_blocks) {
        if(!editing)
            local_player_blocks--;
    }
    if(editing) last_edit_build = window_time();
    p->item_showup = window_time();
    return true;
}

int* player_block_pick(void) {
    return edit_mode_local() ? camera_terrain_pick(0) : camera_terrain_pick_local(0);
}

bool player_try_place_block(void) {
    bool editing = edit_mode_local();
    if(!build_context_valid() || pending_block ||
       (!editing && window_time() - players[local_player_id].item_showup < 0.5F))
        return false;
    int* pos = player_block_pick();
    if(!pos || !block_target_valid(pos[0],pos[1],pos[2])) return false;
    if(!editing && overlaps_with_player(pos[0],pos[1],pos[2])) {
        if(players[local_player_id].physics.airborne) {
            pending_x=pos[0]; pending_y=pos[1]; pending_z=pos[2]; pending_block=true;
        }
        return false;
    }
    return send_block(pos[0],pos[1],pos[2]);
}

void player_update_pending_block(void) {
    if(!pending_block) return;
    struct Player* p = &players[local_player_id];
    if(!build_context_valid() || !p->physics.airborne || !block_target_valid(pending_x,pending_y,pending_z)) {
        pending_block = false;
        return;
    }
    if(!overlaps_with_player(pending_x,pending_y,pending_z) && send_block(pending_x,pending_y,pending_z))
        pending_block = false;
}

static void player_edit_view_hit(struct Camera_HitType* hit) {
    float rx, ry, rz;
    if(settings.free_aim && camera_mode == CAMERAMODE_FPS)
        camera_vector_from_angles(camera_crosshair_rot_x, camera_crosshair_rot_y, &rx, &ry, &rz);
    else
        camera_vector_from_angles(camera_rot_x, camera_rot_y, &rx, &ry, &rz);
    camera_hit(hit, local_player_id, camera_x, camera_y, camera_z, rx, ry, rz, camera_hit_range());
}

static bool player_edit_block_action(int action, const struct Camera_HitType* hit) {
    if(hit->type != CAMERA_HITTYPE_BLOCK) return false;
    /* Wire z 63 is the indestructible layer; z 62 is Kyro y == 1. */
    if(hit->y < 1 || hit->y >= map_size_y) return false;
    struct PacketBlockAction blk = {0};
    blk.player_id = local_player_id;
    blk.action_type = action;
    blk.x = hit->x; blk.y = hit->z; blk.z = 63 - hit->y;
    network_sync_build_state();
    network_send(PACKET_BLOCKACTION_ID, &blk, sizeof(blk));
    return true;
}

/* Edit Mode lets the local player build and destroy at any distance, with no
   cooldown, and from the spectator camera when not on a team. */
void player_edit_mode_update(void) {
    if(!edit_mode_local() || demo_is_playing() || !network_connected || !network_logged_in
       || network_map_transfer || screen_current != SCREEN_NONE || chat_input_mode != CHAT_NO_INPUT)
        return;
    struct Player* p = &players[local_player_id];
    if(p->held_item == TOOL_BLOCK) {
        if(button_map[0]) player_try_place_block();
        return;
    }
    if(p->held_item != TOOL_SPADE || !p->connected) return;
    if(camera_mode == CAMERAMODE_SELECTION || camera_mode == CAMERAMODE_DEATH) return;
    struct Camera_HitType hit;
    if(button_map[0]) {
        player_edit_view_hit(&hit);
        if(player_edit_block_action(ACTION_DESTROY, &hit)) {
            p->spade_use_type = 1; p->spade_used = 1; p->spade_use_timer = game_time();
        }
    }
    if(button_map[1]) {
        player_edit_view_hit(&hit);
        if(player_edit_block_action(ACTION_SPADE, &hit)) {
            p->spade_use_type = 2; p->spade_used = 1; p->spade_use_timer = game_time();
        }
    }
}

#define FALL_DAMAGE_VELOCITY 0.58F
#define FALL_SLOW_DOWN 0.24F
#define SQRT 0.70710678F
#define WEAPON_PRIMARY 1
#define FALL_DAMAGE_SCALAR 4096

void player_save_corpse(int player_id) {
	if(player_id < 0 || player_id >= PLAYERS_MAX)
		return;
	if(!settings.disable_corpse_despawn)
		return;

	struct Player* p = &players[player_id];

	/* find a free slot */
	int slot = -1;
	for(int k = 0; k < CORPSE_MAX; k++) {
		if(!corpses[k].active) {
			slot = k;
			break;
		}
	}
	/* if full, evict oldest (first active slot) */
	if(slot < 0) {
		for(int k = 0; k < CORPSE_MAX; k++) {
			if(corpses[k].active) {
				slot = k;
				break;
			}
		}
	}
	if(slot < 0)
		return;

	corpses[slot].active = 1;
	corpses[slot].player_id = player_id;
	corpses[slot].pos = p->pos;
	corpses[slot].orientation = p->orientation;
	corpses[slot].orientation_smooth = p->orientation_smooth;
	corpses[slot].velocity = p->physics.velocity;
	corpses[slot].team = p->team;
	corpses[slot].is_zombie = player_uses_undead_outfit(p);
	corpses[slot].outfit = p->outfit;
}

void player_clear_corpses(void) {
	for(int k = 0; k < CORPSE_MAX; k++)
		corpses[k].active = 0;
}

void player_update_corpses(float dt) {
	if(!settings.disable_corpse_despawn)
		return;

	for(int k = 0; k < CORPSE_MAX; k++) {
		if(!corpses[k].active)
			continue;

		/* skip corpses whose player is still dead (regular path handles them) */
		int pid = corpses[k].player_id;
		if(pid >= 0 && pid < PLAYERS_MAX && !players[pid].alive && players[pid].connected)
			continue;

		/* freeze settled corpses */
		if(corpses[k].velocity.x * corpses[k].velocity.x
			 + corpses[k].velocity.y * corpses[k].velocity.y
			 + corpses[k].velocity.z * corpses[k].velocity.z < 0.001F)
			continue;

		corpses[k].velocity.y -= dt;

		AABB dead_bb = {0};
		aabb_set_size(&dead_bb, 0.7F, 0.15F, 0.7F);
		aabb_set_center(&dead_bb,
			corpses[k].pos.x + corpses[k].velocity.x * dt * 32.0F,
			corpses[k].pos.y + corpses[k].velocity.y * dt * 32.0F,
			corpses[k].pos.z + corpses[k].velocity.z * dt * 32.0F);

		if(!aabb_intersection_terrain(&dead_bb, 0)) {
			corpses[k].pos.x += corpses[k].velocity.x * dt * 32.0F;
			corpses[k].pos.y += corpses[k].velocity.y * dt * 32.0F;
			corpses[k].pos.z += corpses[k].velocity.z * dt * 32.0F;
		} else {
			corpses[k].velocity.x *= 0.36F;
			corpses[k].velocity.y *= -0.36F;
			corpses[k].velocity.z *= 0.36F;
		}
	}
}

void player_render_corpses(void) {
	if(!settings.disable_corpse_despawn)
		return;

	for(int k = 0; k < CORPSE_MAX; k++) {
		if(!corpses[k].active)
			continue;

		int pid = corpses[k].player_id;

		/* skip if the player is still dead and connected (regular render handles it) */
		if(pid >= 0 && pid < PLAYERS_MAX && !players[pid].alive && players[pid].connected)
			continue;

		struct CorpseEntry* c = &corpses[k];

		float l = sqrt(distance3D(c->orientation_smooth.x, c->orientation_smooth.y, c->orientation_smooth.z, 0, 0, 0));
		float ox, oz;
		if(l <= 0.0001F) { ox = 1.0F; oz = 0.0F; }
		else { ox = c->orientation_smooth.x / l; oz = c->orientation_smooth.z / l; }

		matrix_push(matrix_model);
		matrix_translate(matrix_model, c->pos.x, c->pos.y + 0.25F, c->pos.z);
		matrix_pointAt(matrix_model, ox, 0.0F, oz);
		matrix_rotate(matrix_model, 90.0F, 0.0F, 1.0F, 0.0F);
		if(c->velocity.y < 0.05F && c->pos.y < 1.5F)
			matrix_translate(matrix_model, 0.0F, (sin(game_time() * 1.5F) - 1.0F) * 0.1F, 0.0F);
		matrix_upload();
		kv6_render(smoke_ext_outfits_part(c->outfit, c->player_id, SMOKE_OUTFIT_DEAD,
			&model_zombie_dead, &model_playerdead), c->team);
		matrix_pop(matrix_model);
	}
}

void player_init() {
	for(int k = 0; k < PLAYERS_MAX; k++) {
		player_reset(&players[k]);
		players[k].score = 0;
		player_prev_snap(k);
	}
	player_clear_corpses();
}

void player_reset(struct Player* p) {
	if(local_player_id != PLAYER_ID_SERVER && p == &players[local_player_id]) player_cancel_pending_block();
	p->connected = 0;
	p->alive = 0;
	p->outfit = 0;
	p->held_item = TOOL_GUN;
	p->weapon = 0;
	p->weapon_last_shot = 0;
	p->block.red = 111;
	p->block.green = 111;
	p->block.blue = 111;
	p->physics.velocity.x = 0.0F;
	p->physics.velocity.y = 0.0F;
	p->physics.velocity.z = 0.0F;
	p->physics.jump = 0;
	p->physics.airborne = 0;
	p->physics.wade = 0;
	p->input.keys.packed = 0;
	p->input.buttons.packed = 0;
	p->net_offset.x = p->net_offset.y = p->net_offset.z = 0.0F;
	p->server_pos_time = 0.0F;
	p->has_network_orientation = 0;
}

void player_on_held_item_change(struct Player* p) {
	if(p->input.buttons.lmb)
		p->input.buttons.lmb_start = game_time() + 0.8F;
	if(p->input.buttons.rmb)
		p->input.buttons.rmb_start = game_time() + 0.8F;

	p->item_disabled = game_time();
	p->items_show_start = game_time();
	p->item_showup = game_time() + 0.3F;
	p->items_show = 1;
}

int player_can_spectate(struct Player* p) {
	if(!p) return 0;
	// Validate local_player_id before accessing players array
	if(local_player_id >= PLAYERS_MAX) {
		return 0;
	}
	return p->connected
		&& ((players[local_player_id].team != TEAM_SPECTATOR && p->team == players[local_player_id].team)
			|| (players[local_player_id].team == TEAM_SPECTATOR && p->team != TEAM_SPECTATOR));
}

float player_swing_func(float x) {
	x -= (int)x;
	return (x < 0.5F) ? (x * 4.0F - 1.0F) : (3.0F - x * 4.0F);
}

float player_spade_func(float x) {
	return 1.0F - (x * 5 - (int)(x * 5));
}

float* player_tool_func(const struct Player* p) {
	static float ret[3];
	ret[0] = ret[1] = ret[2] = 0.0F;
	switch(p->held_item) {
		case TOOL_SPADE: {
			float t = game_time() - p->spade_use_timer;
			if(p->spade_use_type == 1 && t > 0.2F) {
				return ret;
			}
			if(p->spade_use_type == 2 && t > 1.0F) {
				return ret;
			}
			if(p == &players[local_player_id] && camera_mode == CAMERAMODE_FPS) {
				if(p->spade_use_type == 1) {
					ret[0] = player_spade_func(t) * 90.0F;
					return ret;
				}
				if(p->spade_use_type == 2) {
					/* One continuous pickaxe dig: wind-up (raise), slam down,
					   recover -- the old three-phase keyframes froze the
					   swing mid-air while thrusting, which read as a glitch.
					   Smoothstepped so the motion eases in and out. */
					if(t <= 0.35F) {
						float k = t / 0.35F;
						k = k * k * (3.0F - 2.0F * k);
						ret[0] = 60.0F * k;
						ret[1] = -22.5F * k;
						return ret;
					}
					if(t <= 0.6F) {
						float k = (t - 0.35F) / 0.25F;
						k = k * k * (3.0F - 2.0F * k);
						ret[0] = 60.0F * (1.0F - k);
						ret[1] = -22.5F * (1.0F - k);
						return ret;
					}
					/* t > 0.6: resting pose until the next dig */
				}
			} else {
				if(p->input.buttons.lmb) {
					ret[0] = (player_swing_func((game_time() - p->spade_use_timer) * 2.5F) + 1.0F) / 2.0F * 60.0F;
					return ret;
				}
				if(p->input.buttons.rmb) {
					ret[0] = (player_swing_func((game_time() - p->spade_use_timer) * 0.5F) + 1.0F) / 2.0F * 60.0F;
					return ret;
				}
			}
		}
			// case TOOL_GRENADE:
			/*if(p->input.buttons.lmb && p!=&players[local_player_id]) {
				ret[0] = max(-(game_time()-p->input.buttons.lmb_start)*35.0F,-35.0F);
				return ret;
			} else {
				return ret;
			}*/
	}
	return ret;
}

float* player_tool_translate_func(struct Player* p) {
	static float ret[3];
	ret[0] = ret[1] = ret[2] = 0.0F;
	if(game_time() - p->item_showup < 0.5F) {
		return ret;
	}
	if(p->held_item == TOOL_GUN
	   && game_time() - p->weapon_last_shot < weapon_delay(p->weapon)) {
		ret[2] = -(weapon_delay(p->weapon) - (game_time() - p->weapon_last_shot))
			/ weapon_delay(p->weapon) * weapon_recoil_anim(p->weapon);
		return ret;
	}

	if(p->held_item == TOOL_SPADE) {
		float t = game_time() - p->spade_use_timer;
		if(t > 1.0F) {
			return ret;
		}
		if(p->spade_use_type == 2) {
			/* Thrust forward as the pick slams down, pull back as it
			   recovers -- overlaps the swing instead of freezing it. */
			if(t > 0.35F && t <= 0.55F) {
				float k = (t - 0.35F) / 0.20F;
				k = k * k * (3.0F - 2.0F * k);
				ret[2] = 0.8F * k;
				return ret;
			}
			if(t > 0.55F && t <= 0.7F) {
				float k = (t - 0.55F) / 0.15F;
				k = k * k * (3.0F - 2.0F * k);
				ret[2] = 0.8F * (1.0F - k);
				return ret;
			}
		}
	}
	if(p->held_item == TOOL_GRENADE) {
		if(p->input.buttons.lmb) {
			ret[1] = (game_time() - p->input.buttons.lmb_start) * 1.3F;
			ret[0] = -ret[1];
			return ret;
		} else {
			return ret;
		}
	}
	return ret;
}

float player_height(const struct Player* p) {
	return p->input.keys.crouch ? 1.05F : 1.1F;
}

float player_height2(const struct Player* p) {
	return p->alive ? 0.0F : 1.0F;
}

float player_section_height(int section) {
	switch(section) {
		case HITTYPE_HEAD: return 1.0F;
		case HITTYPE_TORSO: return 0.0F;
		case HITTYPE_ARMS: return 0.25F;
		case HITTYPE_LEGS: return -1.0F;
		default: return 0.0F;
	}
}

bool player_intersection_exists(struct player_intersection* s) {
	return s->head || s->torso || s->arms || s->leg_left || s->leg_right;
}

int player_intersection_choose(struct player_intersection* s, float* dist) {
	int type = -1; /* No hit: callers compare the returned distance first. */
	*dist = FLT_MAX;

	if(s->arms && s->distance.arms < *dist) {
		type = HITTYPE_ARMS;
		*dist = s->distance.arms;
	}

	if(s->leg_left && s->distance.leg_left < *dist) {
		type = HITTYPE_LEGS;
		*dist = s->distance.leg_left;
	}

	if(s->leg_right && s->distance.leg_right < *dist) {
		type = HITTYPE_LEGS;
		*dist = s->distance.leg_right;
	}

	if(s->torso && s->distance.torso < *dist) {
		type = HITTYPE_TORSO;
		*dist = s->distance.torso;
	}

	if(s->head && s->distance.head < *dist) {
		type = HITTYPE_HEAD;
		*dist = s->distance.head;
	}

	return type;
}

/* ------------------------------------------------------------------ */
/* Movement-feel: render interpolation (partial ticks) and correction  */
/* blending. All of this is view-only: the simulation remains identical*/
/* to the 60 Hz server-side physics, only what is drawn is smoothed.   */
/* ------------------------------------------------------------------ */

struct Position view_offset = {0.0F, 0.0F, 0.0F};

/* provided by network.c (adaptive blend rate from WorldUpdate cadence) */
extern float network_correction_rate(void);

static struct Position interp_saved_pos[PLAYERS_MAX];
static struct Position interp_saved_eye[PLAYERS_MAX];
static int interp_active = 0;

void player_snapshot_prev(void) {
	for(int k = 0; k < PLAYERS_MAX; k++)
		if(players[k].connected) {
			players[k].prev_pos = players[k].pos;
			players[k].prev_eye = players[k].physics.eye;
		}
}

void player_prev_snap(int id) {
	if(id < 0 || id >= PLAYERS_MAX) return;
	struct Player* p = &players[id];
	p->prev_pos = p->pos;
	p->prev_eye = p->physics.eye;
	p->net_offset.x = p->net_offset.y = p->net_offset.z = 0.0F;
}

/* Reposition the player model state to interpolated values for the
   duration of the world render, then restore. This catches every
   consumer (models, nametags, shadows, FPV gun) without touching the
   simulation state used by game logic. */
void player_render_interpolate_begin(void) {
	if(interp_active)
		return;
	/* Needed when EITHER feature is on: the correction-blend offset is
	   consumed here at render time even when tick interpolation is off
	   (alpha = 1.0 keeps the player's current sim position + offset). */
	if(!settings.render_interpolation && !settings.net_smooth_corrections)
		return;
	interp_active = 1;
	float alpha = settings.render_interpolation ? physics_tick_alpha : 1.0F;
	for(int k = 0; k < PLAYERS_MAX; k++) {
		if(!players[k].connected)
			continue;
		struct Player* p = &players[k];
		interp_saved_pos[k] = p->pos;
		interp_saved_eye[k] = p->physics.eye;
		p->pos.x = p->prev_pos.x + (p->pos.x - p->prev_pos.x) * alpha + p->net_offset.x;
		p->pos.y = p->prev_pos.y + (p->pos.y - p->prev_pos.y) * alpha + p->net_offset.y;
		p->pos.z = p->prev_pos.z + (p->pos.z - p->prev_pos.z) * alpha + p->net_offset.z;
		p->physics.eye.x = p->prev_eye.x + (interp_saved_eye[k].x - p->prev_eye.x) * alpha + p->net_offset.x;
		p->physics.eye.y = p->prev_eye.y + (interp_saved_eye[k].y - p->prev_eye.y) * alpha + p->net_offset.y;
		p->physics.eye.z = p->prev_eye.z + (interp_saved_eye[k].z - p->prev_eye.z) * alpha + p->net_offset.z;
	}
}

void player_render_interpolate_end(void) {
	if(!interp_active)
		return;
	for(int k = 0; k < PLAYERS_MAX; k++) {
		if(!players[k].connected)
			continue;
		players[k].pos = interp_saved_pos[k];
		players[k].physics.eye = interp_saved_eye[k];
	}
	interp_active = 0;
}

/* Server-driven repositioning of a REMOTE player (WorldUpdate / relayed
   position). The simulation state is corrected instantly so subsequent
   input-driven prediction stays truthful; only the rendered position is
   kept continuous via net_offset. */
void player_net_correct(int k, float nx, float ny, float nz) {
	if(k < 0 || k >= PLAYERS_MAX) return;
	/* read_PacketGrenade rejects its floats for the same reason: a nonfinite
	   position would propagate through the velocity estimate and the eye. */
	if(!isfinite(nx) || !isfinite(ny) || !isfinite(nz)
	   || fabsf(nx) > 1000000.0F || fabsf(ny) > 1000000.0F || fabsf(nz) > 1000000.0F)
		return;
	struct Player* p = &players[k];
	float dx = nx - p->pos.x, dy = ny - p->pos.y, dz = nz - p->pos.z;
	float d2 = dx * dx + dy * dy + dz * dz;
	float now = window_time();

	/* Velocity refresh: estimate actual velocity from consecutive
	   authoritative positions (helps footstep timing and extrapolation
	   during update gaps). Skipped on teleports. */
	if(d2 < 25.0F && p->server_pos_time > 0.0F) {
		float dtw = now - p->server_pos_time;
		if(dtw > 0.05F) {
			float vx = (nx - p->server_pos.x) / dtw / 32.0F;
			float vy = (ny - p->server_pos.y) / dtw / 32.0F;
			float vz = (nz - p->server_pos.z) / dtw / 32.0F;
			if(vx * vx + vy * vy + vz * vz < 2.25F) { /* cap: 1.5/s internal */
				p->physics.velocity.x = vx;
				p->physics.velocity.y = vy;
				p->physics.velocity.z = vz;
			}
		}
	}
	p->server_pos.x = nx;
	p->server_pos.y = ny;
	p->server_pos.z = nz;
	p->server_pos_time = now;

	if(d2 > 25.0F || !settings.net_smooth_corrections) {
		/* > 5 blocks: genuine teleport (spawn/admin move) -- snap everything */
		p->pos.x = nx;
		p->pos.y = ny;
		p->pos.z = nz;
		p->physics.eye.x = nx;
		p->physics.eye.y = ny;
		p->physics.eye.z = nz;
		player_prev_snap(k);
		return;
	}

	/* capture the current on-screen position the same way the render
	   interpolation computes it, then absorb the whole jump into the
	   decaying render offset so the transition is invisible */
	float alpha = settings.render_interpolation ? physics_tick_alpha : 1.0F;
	float rx = p->prev_pos.x + (p->pos.x - p->prev_pos.x) * alpha + p->net_offset.x;
	float ry = p->prev_pos.y + (p->pos.y - p->prev_pos.y) * alpha + p->net_offset.y;
	float rz = p->prev_pos.z + (p->pos.z - p->prev_pos.z) * alpha + p->net_offset.z;

	p->pos.x = nx;
	p->pos.y = ny;
	p->pos.z = nz;
	p->physics.eye.x = nx;
	p->physics.eye.y = ny;
	p->physics.eye.z = nz;
	p->prev_pos = p->pos;
	p->prev_eye = p->physics.eye;

	p->net_offset.x = rx - nx;
	p->net_offset.y = ry - ny;
	p->net_offset.z = rz - nz;
}

/* Server-forced position correction of the LOCAL player (the classic
   rubberband). Simulation snaps to the authoritative position (keeping
   prediction truthful) while the camera keeps a decaying offset. */
void player_local_correct(float nx, float ny, float nz) {
	struct Player* p = &players[local_player_id];
	float dx = nx - p->pos.x, dy = ny - p->pos.y, dz = nz - p->pos.z;
	float d2 = dx * dx + dy * dy + dz * dz;

	if(d2 > 25.0F || !settings.net_smooth_corrections || !p->alive) {
		p->pos.x = nx;
		p->pos.y = ny;
		p->pos.z = nz;
		p->physics.eye.x = nx;
		p->physics.eye.y = ny + player_height(p);
		p->physics.eye.z = nz;
		player_prev_snap(local_player_id);
		view_offset.x = view_offset.y = view_offset.z = 0.0F;
		return;
	}

	float alpha = settings.render_interpolation ? physics_tick_alpha : 1.0F;
	float rx = p->prev_eye.x + (p->physics.eye.x - p->prev_eye.x) * alpha + view_offset.x;
	float ry = p->prev_eye.y + (p->physics.eye.y - p->prev_eye.y) * alpha + view_offset.y;
	float rz = p->prev_eye.z + (p->physics.eye.z - p->prev_eye.z) * alpha + view_offset.z;

	p->pos.x = nx;
	p->pos.y = ny;
	p->pos.z = nz;
	p->physics.eye.x = nx;
	p->physics.eye.y = ny;
	p->physics.eye.z = nz;
	p->prev_pos = p->pos;
	p->prev_eye = p->physics.eye;

	view_offset.x = rx - nx;
	view_offset.y = ry - ny;
	view_offset.z = rz - nz;
}

/* Time constant, in seconds, of the relaxation of a remote player's rendered
   orientation towards the one the server last reported. Larger is smoother but
   lags further behind. This value keeps 0.9 of the error per 1/60 s step
   (tau = (1/60) / -ln 0.9), the rate the filter was originally tuned at, so
   nobody loses smoothing relative to the old 60fps behaviour. */
#define ORIENTATION_SMOOTHING_TIME_CONSTANT 0.158F

void player_set_orientation(int id, float x, float y, float z) {
	if(id < 0 || id >= PLAYERS_MAX)
		return;

	/* The orientation is a direction, not a vector. The head model is scaled
	   by its length, the leg-swing basis is built from it and the smoothing
	   relaxes one direction towards another - all three assume a unit
	   vector. A server that reports an unnormalised direction would scale
	   the head and bend the smoothing, so normalise it here. A degenerate
	   direction is dropped: keeping the last good facing beats snapping the
	   player to a default one. */
	float len = sqrtf(x * x + y * y + z * z);
	if(!isfinite(len) || len < 0.0001F)
		return;
	float inv = 1.0F / len;
	x *= inv;
	y *= inv;
	z *= inv;

	struct Player* p = &players[id];
	p->orientation.x = x;
	p->orientation.y = y;
	p->orientation.z = z;

	/* Players are created facing their team's default direction, which is
	   unrelated to where they actually spawn looking. Adopt the first reported
	   orientation outright so that arbitrary heading is never smoothed through
	   on screen. */
	if(!p->has_network_orientation) {
		p->orientation_smooth = p->orientation;
		p->has_network_orientation = 1;
	}
}

void player_update(float dt, int locked) {
	/* The fixed-step call only advances authoritative movement.  Smoothing
	   and correction decay belong to the render-rate call, so calculating
	   their transcendental factors for the fixed-step call was pure waste
	   (and happened once per tick even when nobody was connected remotely). */
	float smooth_blend = 0.0F;
	float off_decay = 1.0F;
	float phase_now = 0.0F;
	int smoothing_ready = 0;

	for(int k = 0; k < PLAYERS_MAX; k++) {
		if(players[k].connected) {
			if(locked) {
				if(!aimtrainer_active() || k == local_player_id)
					player_move(&players[k], dt, k);
			} else {
				if(k != local_player_id) {
					if(!smoothing_ready) {
						/* dt is identical for every player in this call, so these
						   loop-invariant factors are only needed when a remote
						   player actually exists. */
						smooth_blend = 1.0F - expf(-dt / ORIENTATION_SMOOTHING_TIME_CONSTANT);
						off_decay = expf(-dt * network_correction_rate());
						phase_now = game_time();
						smoothing_ready = 1;
					}

					/* The leg-swing phase clock lives in player_move(), which only
					   runs for the local player, so a remote player's phase never
					   advanced and its feet_cylce never toggled: the legs stayed
					   frozen on one side and the ramp ran away. Advance the same
					   clock here, gated on the player actually moving. */
					{
						struct Player* rp = &players[k];
						float footstep_period = rp->input.keys.sprint ? (0.5F / 1.3F) : 0.5F;
						bool moving = rp->input.keys.up || rp->input.keys.down
							|| rp->input.keys.left || rp->input.keys.right
							|| (rp->physics.velocity.x * rp->physics.velocity.x
								+ rp->physics.velocity.z * rp->physics.velocity.z)
							   > 0.125F * 0.125F;
						if(moving && phase_now - rp->sound.feet_started_cycle > footstep_period) {
							rp->sound.feet_started_cycle = phase_now;
							rp->sound.feet_cylce = !rp->sound.feet_cylce;
						}
					}

					/* The smoothed orientation s relaxes towards the networked one o:

					       ds/dt = -(s - o) / tau

					   Over a step of dt with o held, the exact solution keeps
					   exp(-dt / tau) of the error. Being exact rather than an
					   Euler step it composes: two steps of dt / 2 land where one
					   step of dt does, so the settling rate is the same however
					   often this is called. The previous form blended with
					   powf(0.9F, dt * 60) and powf(0.1F, dt * 60) as two
					   independent weights, which only sum to 1 at exactly
					   dt == 1/60 -- so high-framerate clients got far lighter
					   smoothing than the filter was tuned for. */
					if(dt > 0.0F) {
						struct Orientation* s = &players[k].orientation_smooth;
						struct Orientation* o = &players[k].orientation;

						/* Near-antipodal orientations have no meaningful linear
						   interpolation: the blend passes through the origin and the
						   direction is lost. Snap, which is also the sanest depiction
						   of an instant about-face. */
						if(s->x * o->x + s->y * o->y + s->z * o->z <= -0.999F) {
							*s = *o;
						} else {
							s->x += (o->x - s->x) * smooth_blend;
							s->y += (o->y - s->y) * smooth_blend;
							s->z += (o->z - s->z) * smooth_blend;

							/* Guard the renormalization: a collapsed blend would
							   otherwise leave a zero vector behind and every
							   consumer would inherit it. */
							float len = sqrtf(s->x * s->x + s->y * s->y + s->z * s->z);
							if(len > 0.0F) {
								float inv = 1.0F / len;
								s->x *= inv;
								s->y *= inv;
								s->z *= inv;
							} else {
								*s = *o;
							}
						}
					}

					// decay correction-blend offset (view-only)
					players[k].net_offset.x *= off_decay;
					players[k].net_offset.y *= off_decay;
					players[k].net_offset.z *= off_decay;
					if(fabsf(players[k].net_offset.x) < 0.001F
					   && fabsf(players[k].net_offset.y) < 0.001F
					   && fabsf(players[k].net_offset.z) < 0.001F) {
						players[k].net_offset.x = players[k].net_offset.y = players[k].net_offset.z
							= 0.0F;
					}
				}
			}
		}
	}
	/* Corpses are render-rate entities. Updating them from both the fixed
	   simulation call and the fast call advanced them twice per frame and
	   doubled their collision work. */
	if(!locked)
		player_update_corpses(dt);
}

void player_render_all() {
	player_intersection_type = -1;
	player_intersection_dist = FLT_MAX;

	/* Loop-invariant across all 256 player slots below -- hoisted out of
	   the per-player branch it used to live in (was a pow() call inside
	   the render loop, executed once per non-local connected player, every
	   single frame). */
	const float render_dist_sq = (settings.render_distance + 2.0F) * (settings.render_distance + 2.0F);

	Ray ray;
	ray.origin.x = camera_x;
	ray.origin.y = camera_y;
	ray.origin.z = camera_z;
	ray.direction.x = sin(camera_rot_x) * sin(camera_rot_y);
	ray.direction.y = cos(camera_rot_y);
	ray.direction.z = cos(camera_rot_x) * sin(camera_rot_y);

	for(int k = 0; k < PLAYERS_MAX; k++) {
		if(!players[k].connected || players[k].team == TEAM_SPECTATOR)
			continue;
		/* Skip expensive remote simulation/rendering work offscreen or out of
		   range before running hitscan, particles, sounds and lights. */
		if(k != local_player_id
		   && (!camera_CubeInFrustum(players[k].pos.x, players[k].pos.y, players[k].pos.z, 1.0F, 2.0F)
		       || distance2D(players[k].pos.x, players[k].pos.z, camera_x, camera_z) > render_dist_sq))
			continue;

		if(!players[k].input.buttons.lmb && !players[k].input.buttons.rmb) {
			players[k].spade_used = 0;
			if(players[k].spade_use_type == 1)
				players[k].spade_use_type = 0;
			if(players[k].spade_use_type == 2)
				players[k].spade_use_timer = 0;
		}
		if(players[k].alive && players[k].held_item == TOOL_SPADE
		   && !(k == local_player_id && edit_mode_local())
		   && (players[k].input.buttons.lmb || players[k].input.buttons.rmb)
		   && game_time() - players[k].item_showup >= 0.5F) {
			// now run a hitscan and see if any block or player is in the way
			struct Camera_HitType hit;
			if(players[k].input.buttons.lmb && game_time() - players[k].spade_use_timer > 0.2F) {
				camera_hit_fromplayer(&hit, k, 4.0F);
				if(hit.y == 0 && hit.type == CAMERA_HITTYPE_BLOCK)
					hit.type = CAMERA_HITTYPE_NONE;
				switch(hit.type) {
					case CAMERA_HITTYPE_BLOCK:
						sound_create(SOUND_WORLD, &sound_hitground, hit.x + 0.5F, hit.y + 0.5F, hit.z + 0.5F);

						if(k == local_player_id)
							map_damage(hit.x, hit.y, hit.z, 50);

						if(k == local_player_id && map_damage_action(hit.x, hit.y, hit.z) && hit.y > 1) {
							struct PacketBlockAction blk;
							blk.action_type = ACTION_DESTROY;
							blk.player_id = local_player_id;
							blk.x = hit.x;
							blk.y = hit.z;
							blk.z = 63 - hit.y;
							network_send(PACKET_BLOCKACTION_ID, &blk, sizeof(blk));
							local_player_blocks = min(local_player_blocks + 1, 50);
							// read_PacketBlockAction(&blk,sizeof(blk));
						} else {
							particle_create_block(map_get(hit.x, hit.y, hit.z), hit.xb + 0.5F, hit.yb + 0.5F, hit.zb + 0.5F,
											2.5F, 1.0F, 4, 0.1F, 0.25F);
						}
						break;
					case CAMERA_HITTYPE_PLAYER:
						sound_create_sticky(&sound_spade_whack, players + k, k);
						{
							float hit_x = players[hit.player_id].physics.eye.x;
							float hit_y = players[hit.player_id].physics.eye.y
								+ player_section_height(hit.player_section);
							float hit_z = players[hit.player_id].physics.eye.z;
							particle_create(0x0000FF, hit_x, hit_y, hit_z, 3.5F, 1.0F, 8, 0.1F, 0.4F);

							/* Melee blood: splash roughly along the attacker's
							   facing direction, visible for any player's spade
							   swing (matches the existing particle bleed effect,
							   which also fires for non-local players). */
							bloodmarks_spatter(hit_x, hit_y, hit_z, players[k].orientation.x * 6.0F,
							                    players[k].orientation.y * 6.0F, players[k].orientation.z * 6.0F,
							                    k == local_player_id);
						}
						if(k == local_player_id) {
							struct PacketHit h;
							h.player_id = hit.player_id;
							h.hit_type = HITTYPE_SPADE;
							network_send(PACKET_HIT_ID, &h, sizeof(h));
						}
						break;
					case CAMERA_HITTYPE_NONE: sound_create_sticky(&sound_spade_woosh, players + k, k); break;
				}
				players[k].spade_use_type = 1;
				players[k].spade_used = 1;
				players[k].spade_use_timer = game_time();
			}

			if(players[k].input.buttons.rmb && game_time() - players[k].spade_use_timer > 1.0F) {
				if(players[k].spade_used) {
					camera_hit_fromplayer(&hit, k, 4.0F);
					if(hit.type == CAMERA_HITTYPE_BLOCK && hit.y > 1) {
						sound_create(SOUND_WORLD, &sound_hitground, hit.x + 0.5F, hit.y + 0.5F, hit.z + 0.5F);
						if(k == local_player_id) {
							struct PacketBlockAction blk;
							blk.action_type = ACTION_SPADE;
							blk.player_id = local_player_id;
							blk.x = hit.x;
							blk.y = hit.z;
							blk.z = 63 - hit.y;
							network_send(PACKET_BLOCKACTION_ID, &blk, sizeof(blk));
						}
					} else {
						sound_create_sticky(&sound_spade_woosh, players + k, k);
					}
				}
				players[k].spade_use_type = 2;
				players[k].spade_used = 1;
				players[k].spade_use_timer = game_time();
			}
		}
		if(k != local_player_id) {
			{
				struct player_intersection intersects = {0};
				player_render(players + k, k);
				player_collision(players + k, &ray, &intersects);
				if(player_intersection_exists(&intersects)) {
					float d;
					int type = player_intersection_choose(&intersects, &d);
					if(d < player_intersection_dist) {
						player_intersection_dist = d;
						player_intersection_player = k;
						player_intersection_type = type;
					}
				}
			}

			if(players[k].alive && players[k].held_item == TOOL_GUN && players[k].input.buttons.lmb) {
				if(game_time() - players[k].gun_shoot_timer > weapon_delay(players[k].weapon)) {
					sound_create_sticky(weapon_sound(players[k].weapon), players + k, k);

					float o[3] = {players[k].orientation.x, players[k].orientation.y, players[k].orientation.z};

					weapon_spread(&players[k], o);

					struct Camera_HitType hit;
					camera_hit(&hit, k, players[k].physics.eye.x, players[k].physics.eye.y + player_height(&players[k]),
							   players[k].physics.eye.z, o[0], o[1], o[2], camera_hit_range());
					tracer_pvelocity(o, &players[k]);
					tracer_add(players[k].weapon, players[k].physics.eye.x,
							   players[k].physics.eye.y + player_height(&players[k]), players[k].physics.eye.z, o[0],
							   o[1], o[2]);
					particle_create_casing(&players[k]);
					if(settings.dynamic_lights && settings.flash_lights) {
						float radius = players[k].weapon == WEAPON_SHOTGUN ? 10.0F : 7.0F;
						float intensity = players[k].weapon == WEAPON_SHOTGUN ? 2.2F : 1.5F;
						float mx = players[k].physics.eye.x + players[k].orientation.x * 0.9F;
						float my = players[k].physics.eye.y + player_height(&players[k])
							+ players[k].orientation.y * 0.9F;
						float mz = players[k].physics.eye.z + players[k].orientation.z * 0.9F;
						lighting_add_flash(mx, my, mz, 1.0F, 0.48F, 0.14F,
						                   radius, intensity, 0.085F);
					}
					switch(hit.type) {
						case CAMERA_HITTYPE_PLAYER: {
							float hit_x = players[hit.player_id].physics.eye.x;
							float hit_y = players[hit.player_id].physics.eye.y
								+ player_section_height(hit.player_section);
							float hit_z = players[hit.player_id].physics.eye.z;
							particle_create(0x0000FF, hit_x, hit_y, hit_z, 3.5F, 1.0F, 8, 0.1F, 0.4F);

							/* Blood decal for shots fired by OTHER players too --
							   purely visual, so it should appear regardless of
							   who pulled the trigger. Damage numbers, however,
							   are only shown for hits the local player lands
							   (see the local-player firing path in weapon.c). */
							bloodmarks_spatter(hit_x, hit_y, hit_z, o[0] * 12.0F, o[1] * 12.0F, o[2] * 12.0F, false);
							break;
						}
						case CAMERA_HITTYPE_BLOCK:
							particle_create_block(map_get(hit.x, hit.y, hit.z), hit.xb + 0.5F, hit.yb + 0.5F, hit.zb + 0.5F,
											2.5F, 1.0F, 4, 0.1F, 0.25F);
							break;
					}
					players[k].gun_shoot_timer = game_time();
				}
			}
		}
	}

	/* Draw spectator ESP as a final overlay pass.  Keeping it out of the main
	   player render loop prevents its deliberately unusual GL state (no fog,
	   no texture, no lighting, no depth) from leaking into later normal player
	   models and making visible players turn fog-colored. */
	if(camera_mode == CAMERAMODE_SPECTATOR && settings.esp_in_spec && !cameracontroller_bodyview_mode) {
		for(int k = 0; k < PLAYERS_MAX; k++) {
			if(k == local_player_id || !players[k].connected || players[k].team == TEAM_SPECTATOR)
				continue;
			/* A server mark owns its own colour; draw it in the Teamplay pass. */
			if(teamplay_marks[k].active && (teamplay_marks[k].surfaces & TEAMPLAY_WORLD))
				continue;
			if(!camera_CubeInFrustum(players[k].pos.x, players[k].pos.y, players[k].pos.z, 1.0F, 2.0F)
			   || distance2D(players[k].pos.x, players[k].pos.z, camera_x, camera_z) > render_dist_sq)
				continue;
			if(player_is_obscured(players + k)) {
				unsigned char red, green, blue;
				player_esp_team_color(players[k].team, &red, &green, &blue);
				player_draw_esp_body(players + k, red, green, blue, 1);
			}
		}
	}

	/* Teamplay uses exactly the spectator ESP box geometry, but only for
	   server-marked players or teammates while the server-authorized key is
	   held. Never infer a mark or reveal an unmarked enemy locally. */
	if((network_connected && network_logged_in && !network_map_transfer) || demo_is_playing()) {
		int team = players[local_player_id].team;
		bool teammates = camera_mode == CAMERAMODE_FPS && team != TEAM_SPECTATOR
			&& teamplay_overlay_opacity() > 0.f;
		for(int k = 0; k < PLAYERS_MAX; ++k) {
			struct Player* p = &players[k];
			if(k == local_player_id || !p->connected || !p->alive || p->team == TEAM_SPECTATOR)
				continue;
			TeamplayMark* mark = &teamplay_marks[k];
			bool marked = mark->active && (mark->surfaces & TEAMPLAY_WORLD);
			if(!marked && !(teammates && p->team == team)) continue;
			if(!player_in_view(p) || !player_is_obscured(p)) continue;
			unsigned char red, green, blue;
			if(marked) teamplay_mark_color(k, mark, &red, &green, &blue);
			else player_esp_team_color(p->team, &red, &green, &blue);
			/* A server ESP mark is a body outline; the client's own TEAM_ESP
			   pass keeps its filled box. */
			player_draw_esp_body(p, red, green, blue, !marked);
		}
	}

	player_render_corpses();
}

static float foot_function(const struct Player* p) {
	float period = p->input.keys.sprint ? (0.5F / 1.3F) : 0.5F;
	float elapsed = game_time() - p->sound.feet_started_cycle;
	/* The phase is a repeating ramp, so it has to be wrapped. The clock
	   behind it only advances for the local player (it lives in
	   player_move()), so a remote player's elapsed time grew without
	   bound and the leg rotation angle grew with it: the legs spun
	   faster and faster until they were a blur. A phase outside
	   [0, period) is meaningless anyway. */
	if(!(elapsed >= 0.0F) || !isfinite(elapsed))
		elapsed = 0.0F;
	elapsed = fmodf(elapsed, period);
	float f = elapsed / period;
	f = f * 2.0F - 1.0F;
	return p->sound.feet_cylce ? f : -f;
}

struct hitbox {
	float pivot[3];
	int size[3];
	float scale;
};

static const struct hitbox box_head = (struct hitbox) {
	.pivot = {2.5F, 2.5F, 0.5F},
	.size = {6, 6, 6},
	.scale = 0.1F,
};

static const struct hitbox box_torso = (struct hitbox) {
	.pivot = {3.5F, 1.5F, 9.5F},
	.size = {8, 4, 9},
	.scale = 0.1F,
};

static const struct hitbox box_torsoc = (struct hitbox) {
	.pivot = {3.5F, 6.5F, 6.5F},
	.size = {8, 8, 7},
	.scale = 0.1F,
};

static const struct hitbox box_arm_left = (struct hitbox) {
	.pivot = {5.5F, -0.5F, 5.5F},
	.size = {2, 9, 6},
	.scale = 0.1F,
};

static const struct hitbox box_arm_right = (struct hitbox) {
	.pivot = {-3.5F, 4.25F, 1.5F},
	.size = {3, 14, 2},
	.scale = 0.1F,
};

static const struct hitbox box_leg = (struct hitbox) {
	.pivot = {1.0F, 1.5F, 12.0F},
	.size = {3, 5, 12},
	.scale = 0.1F,
};

static const struct hitbox box_legc = (struct hitbox) {
	.pivot = {1.0F, 1.5F, 7.0F},
	.size = {3, 7, 8},
	.scale = 0.1F,
};

static void player_esp_bounds(const struct hitbox* box, float* x0, float* y0, float* z0, float* x1, float* y1, float* z1) {
	*x0 = -box->pivot[0] * box->scale;
	*y0 = -box->pivot[2] * box->scale;
	*z0 = -box->pivot[1] * box->scale;
	*x1 = (box->size[0] - box->pivot[0]) * box->scale;
	*y1 = (box->size[2] - box->pivot[2]) * box->scale;
	*z1 = (box->size[1] - box->pivot[1]) * box->scale;
}

static void player_esp_draw_cuboid_lines(float x0, float y0, float z0, float x1, float y1, float z1) {
	float vertices[] = {
		x0,y0,z0, x1,y0,z0,  x1,y0,z0, x1,y0,z1,  x1,y0,z1, x0,y0,z1,  x0,y0,z1, x0,y0,z0,
		x0,y1,z0, x1,y1,z0,  x1,y1,z0, x1,y1,z1,  x1,y1,z1, x0,y1,z1,  x0,y1,z1, x0,y1,z0,
		x0,y0,z0, x0,y1,z0,  x1,y0,z0, x1,y1,z0,  x1,y0,z1, x1,y1,z1,  x0,y0,z1, x0,y1,z1,
	};
	glx_draw_vertices_3d(vertices, 24, GL_LINES);
}

static void player_esp_draw_cuboid_fill(float x0, float y0, float z0, float x1, float y1, float z1) {
	float vertices[] = {
		/* bottom */ x0,y0,z0, x1,y0,z1, x1,y0,z0,  x0,y0,z0, x0,y0,z1, x1,y0,z1,
		/* top    */ x0,y1,z0, x1,y1,z0, x1,y1,z1,  x0,y1,z0, x1,y1,z1, x0,y1,z1,
		/* -x     */ x0,y0,z0, x0,y1,z0, x0,y1,z1,  x0,y0,z0, x0,y1,z1, x0,y0,z1,
		/* +x     */ x1,y0,z0, x1,y1,z1, x1,y1,z0,  x1,y0,z0, x1,y0,z1, x1,y1,z1,
		/* -z     */ x0,y0,z0, x1,y1,z0, x0,y1,z0,  x0,y0,z0, x1,y0,z0, x1,y1,z0,
		/* +z     */ x0,y0,z1, x0,y1,z1, x1,y1,z1,  x0,y0,z1, x1,y1,z1, x1,y0,z1,
	};
	glx_draw_vertices_3d(vertices, 36, GL_TRIANGLES);
}

static void player_esp_draw_hitbox(const struct hitbox* box, int fill) {
	float x0, y0, z0, x1, y1, z1;
	player_esp_bounds(box, &x0, &y0, &z0, &x1, &y1, &z1);
	if(fill)
		player_esp_draw_cuboid_fill(x0, y0, z0, x1, y1, z1);
	else
		player_esp_draw_cuboid_lines(x0, y0, z0, x1, y1, z1);
}

static void player_esp_team_color(int team, unsigned char* red, unsigned char* green, unsigned char* blue) {
	if(team == TEAM_1) {
		*red = gamestate.team_1.red; *green = gamestate.team_1.green; *blue = gamestate.team_1.blue;
	} else if(team == TEAM_2) {
		*red = gamestate.team_2.red; *green = gamestate.team_2.green; *blue = gamestate.team_2.blue;
	} else {
		*red = 255; *green = 220; *blue = 32;
	}
}

static void player_esp_draw_part(const struct hitbox* box, unsigned char red, unsigned char green, unsigned char blue,
                                 int filled) {
	if(filled) {
		glColor3ub(10, 10, 10);
		player_esp_draw_hitbox(box, 1);
	}
	glColor3ub(red, green, blue);
	player_esp_draw_hitbox(box, 0);
}

static bool hitbox_intersection(mat4 model, const struct hitbox* box, Ray* r, float* distance) {
	mat4 inv_model;
	glmc_mat4_inv(model, inv_model);

	vec3 origin, dir;
	glmc_mat4_mulv3(inv_model, r->origin.coords, 1.0F, origin);
	glmc_mat4_mulv3(inv_model, r->direction.coords, 0.0F, dir);

	float local_distance;
	bool hit = aabb_intersection_ray(
		&(AABB) {
			.min = {-box->pivot[0] * box->scale, -box->pivot[2] * box->scale, -box->pivot[1] * box->scale},
			.max = {(box->size[0] - box->pivot[0]) * box->scale, (box->size[2] - box->pivot[2]) * box->scale,
					(box->size[1] - box->pivot[1]) * box->scale},
		},
		&(Ray) {
			.origin.coords = {origin[0], origin[1], origin[2]},
			.direction.coords = {dir[0], dir[1], dir[2]},
		},
		&local_distance);
	if(hit && distance) {
		/* The intersection is measured in model space. Convert back to
		   world distance, including scaled head models. */
		float world_length = sqrtf(r->direction.x * r->direction.x + r->direction.y * r->direction.y + r->direction.z * r->direction.z);
		float local_length = sqrtf(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
		if(local_length <= 0.0F || !isfinite(local_length)) return false;
		*distance = local_distance * world_length / local_length;
	}
	return hit;
}

void player_collision(const struct Player* p, Ray* ray, struct player_intersection* intersects) {
	if(!p->alive || p->team == TEAM_SPECTATOR)
		return;

	float l = sqrt(distance3D(p->orientation_smooth.x, p->orientation_smooth.y, p->orientation_smooth.z, 0, 0, 0));
	float ox = l > 0.0001F ? p->orientation_smooth.x / l : 1.0F;
	float oy = l > 0.0001F ? p->orientation_smooth.y / l : 0.0F;
	float oz = l > 0.0001F ? p->orientation_smooth.z / l : 0.0F;

	const struct hitbox* torso = p->input.keys.crouch ? &box_torsoc : &box_torso;
	const struct hitbox* leg = p->input.keys.crouch ? &box_legc : &box_leg;

	float height = player_height(p) - 0.25F;

	float len = sqrtf(p->orientation.x * p->orientation.x + p->orientation.z * p->orientation.z);
	float fx = len > 0.0001F ? p->orientation.x / len : 1.0F;
	float fy = len > 0.0001F ? p->orientation.z / len : 0.0F;

	/* Project motion onto an orthonormal forward/sideways basis; fx can be 0. */
	float a = (p->physics.velocity.x * fx + p->physics.velocity.z * fy) / 0.25F;
	float b = (-p->physics.velocity.x * fy + p->physics.velocity.z * fx) / 0.25F;

	float dist; // distance

	matrix_push(matrix_model);

	matrix_identity(matrix_model);
	matrix_translate(matrix_model, p->physics.eye.x, p->physics.eye.y + height, p->physics.eye.z);
	float head_scale = sqrtf(p->orientation.x * p->orientation.x + p->orientation.y * p->orientation.y
		+ p->orientation.z * p->orientation.z);
	matrix_translate(matrix_model, 0.0F, box_head.pivot[2] * (head_scale * box_head.scale - box_head.scale), 0.0F);
	matrix_scale3(matrix_model, head_scale);
	matrix_pointAt(matrix_model, ox, oy, oz);
	matrix_rotate(matrix_model, 90.0F, 0.0F, 1.0F, 0.0F);

	if(hitbox_intersection(matrix_model, &box_head, ray, &dist)) {
		intersects->head = 1;
		intersects->distance.head = dist;
	}

	matrix_identity(matrix_model);
	matrix_translate(matrix_model, p->physics.eye.x, p->physics.eye.y + height, p->physics.eye.z);
	matrix_pointAt(matrix_model, ox, 0.0F, oz);
	matrix_rotate(matrix_model, 90.0F, 0.0F, 1.0F, 0.0F);

	if(hitbox_intersection(matrix_model, torso, ray, &dist)) {
		intersects->torso = 1;
		intersects->distance.torso = dist;
	}

	matrix_push(matrix_model);
	matrix_translate(matrix_model, torso->size[0] * 0.1F * 0.5F - leg->size[0] * 0.1F * 0.5F,
					 -torso->size[2] * 0.1F * (p->input.keys.crouch ? 0.6F : 1.0F),
					 p->input.keys.crouch ? (-torso->size[2] * 0.1F * 0.75F) : 0.0F);
	matrix_rotate(matrix_model, 45.0F * foot_function(p) * a, 1.0F, 0.0F, 0.0F);
	matrix_rotate(matrix_model, 45.0F * foot_function(p) * b, 0.0F, 0.0F, 1.0F);

	if(hitbox_intersection(matrix_model, leg, ray, &dist)) {
		intersects->leg_left = 1;
		intersects->distance.leg_left = dist;
	}

	matrix_pop(matrix_model);
	matrix_translate(matrix_model, -torso->size[0] * 0.1F * 0.5F + leg->size[0] * 0.1F * 0.5F,
					 -torso->size[2] * 0.1F * (p->input.keys.crouch ? 0.6F : 1.0F),
					 p->input.keys.crouch ? (-torso->size[2] * 0.1F * 0.75F) : 0.0F);
	matrix_rotate(matrix_model, -45.0F * foot_function(p) * a, 1.0F, 0.0F, 0.0F);
	matrix_rotate(matrix_model, -45.0F * foot_function(p) * b, 0.0F, 0.0F, 1.0F);

	if(hitbox_intersection(matrix_model, leg, ray, &dist)) {
		intersects->leg_right = 1;
		intersects->distance.leg_right = dist;
	}

	matrix_identity(matrix_model);
	matrix_translate(matrix_model, p->physics.eye.x, p->physics.eye.y + height, p->physics.eye.z);
	matrix_translate(matrix_model, 0.0F, p->input.keys.crouch * 0.1F - 0.1F * 2, 0.0F);
	matrix_pointAt(matrix_model, ox, oy, oz);
	matrix_rotate(matrix_model, 90.0F, 0.0F, 1.0F, 0.0F);

	if(p->input.keys.sprint && !p->input.keys.crouch)
		matrix_rotate(matrix_model, 45.0F, 1.0F, 0.0F, 0.0F);

	float* angles = player_tool_func(p);
	matrix_rotate(matrix_model, angles[0], 1.0F, 0.0F, 0.0F);
	matrix_rotate(matrix_model, angles[1], 0.0F, 1.0F, 0.0F);

	if(hitbox_intersection(matrix_model, &box_arm_left, ray, &dist)) {
		intersects->arms = 1;
		intersects->distance.arms = dist;
	}

	matrix_rotate(matrix_model, -45.0F, 0.0F, 1.0F, 0.0F);

	if(hitbox_intersection(matrix_model, &box_arm_right, ray, &dist)) {
		intersects->arms = 1;
		intersects->distance.arms = dist;
	}

	matrix_pop(matrix_model);
}

static void player_draw_esp_body(struct Player* p, unsigned char red, unsigned char green, unsigned char blue,
                                 int filled) {
	if(!p->alive || p->team == TEAM_SPECTATOR)
		return;

	float l = sqrt(distance3D(p->orientation_smooth.x, p->orientation_smooth.y, p->orientation_smooth.z, 0, 0, 0));
	if(l <= 0.0001F)
		return;
	float ox = p->orientation_smooth.x / l;
	float oy = p->orientation_smooth.y / l;
	float oz = p->orientation_smooth.z / l;

	const struct hitbox* torso = p->input.keys.crouch ? &box_torsoc : &box_torso;
	const struct hitbox* leg = p->input.keys.crouch ? &box_legc : &box_leg;
	float height = player_height(p) - 0.25F;

	float len = sqrtf(p->orientation.x * p->orientation.x + p->orientation.z * p->orientation.z);
	if(len <= 0.0001F) len = 1.0F;
	float fx = p->orientation.x / len;
	float fy = p->orientation.z / len;
	float a = (p->physics.velocity.x * fx + fy * p->physics.velocity.z) / fmaxf(fx * fx + fy * fy, 0.0001F);
	float b = (fabsf(fx) > 0.0001F) ? (p->physics.velocity.z - fy * a) / fx : 0.0F;
	a /= 0.25F;
	b /= 0.25F;

	glx_set_line_width(1.0F);
	glColor3ub(red, green, blue);
	/* ESP outlines are informational overlays, not world geometry: disable fog,
	   lighting and texturing so the line color is exactly the team color.  The
	   previous version only disabled the spherical fog texture unit; if texture0
	   or lighting was left enabled by nearby model rendering, the lines could be
	   blended/modulated into the map fog color. */
#ifdef OPENGL_CORE
	GLboolean cull_was_on = glIsEnabled(GL_CULL_FACE);
	if(cull_was_on) glDisable(GL_CULL_FACE);
#elif !defined(OPENGL_ES)
	GLboolean fog_was_on = glIsEnabled(GL_FOG);
	GLboolean tex_was_on = glIsEnabled(GL_TEXTURE_2D);
	GLboolean lighting_was_on = glIsEnabled(GL_LIGHTING);
	GLboolean color_material_was_on = glIsEnabled(GL_COLOR_MATERIAL);
	GLboolean cull_was_on = glIsEnabled(GL_CULL_FACE);
	if(fog_was_on) glDisable(GL_FOG);
	if(tex_was_on) glDisable(GL_TEXTURE_2D);
	if(lighting_was_on) glDisable(GL_LIGHTING);
	if(color_material_was_on) glDisable(GL_COLOR_MATERIAL);
	if(cull_was_on) glDisable(GL_CULL_FACE);
#endif
	bool spherical_fog_was_on = glx_fog != 0;
	GLboolean depth_was_on = glIsEnabled(GL_DEPTH_TEST);
	GLboolean depth_write_was_on;
	glGetBooleanv(GL_DEPTH_WRITEMASK, &depth_write_was_on);
	if(spherical_fog_was_on) glx_disable_sphericalfog();
	glDisable(GL_DEPTH_TEST);
	glDepthMask(GL_FALSE);

	matrix_push(matrix_model);
	matrix_identity(matrix_model);
	matrix_translate(matrix_model, p->physics.eye.x, p->physics.eye.y + height, p->physics.eye.z);
	float head_scale = sqrtf(p->orientation.x * p->orientation.x + p->orientation.y * p->orientation.y
		+ p->orientation.z * p->orientation.z);
	matrix_translate(matrix_model, 0.0F, box_head.pivot[2] * (head_scale * box_head.scale - box_head.scale), 0.0F);
	matrix_scale3(matrix_model, head_scale);
	matrix_pointAt(matrix_model, ox, oy, oz);
	matrix_rotate(matrix_model, 90.0F, 0.0F, 1.0F, 0.0F);
	matrix_upload();
	player_esp_draw_part(&box_head, red, green, blue, filled);

	matrix_identity(matrix_model);
	matrix_translate(matrix_model, p->physics.eye.x, p->physics.eye.y + height, p->physics.eye.z);
	matrix_pointAt(matrix_model, ox, 0.0F, oz);
	matrix_rotate(matrix_model, 90.0F, 0.0F, 1.0F, 0.0F);
	matrix_upload();
	player_esp_draw_part(torso, red, green, blue, filled);

	matrix_push(matrix_model);
	matrix_translate(matrix_model, torso->size[0] * 0.1F * 0.5F - leg->size[0] * 0.1F * 0.5F,
					 -torso->size[2] * 0.1F * (p->input.keys.crouch ? 0.6F : 1.0F),
					 p->input.keys.crouch ? (-torso->size[2] * 0.1F * 0.75F) : 0.0F);
	matrix_rotate(matrix_model, 45.0F * foot_function(p) * a, 1.0F, 0.0F, 0.0F);
	matrix_rotate(matrix_model, 45.0F * foot_function(p) * b, 0.0F, 0.0F, 1.0F);
	matrix_upload();
	player_esp_draw_part(leg, red, green, blue, filled);
	matrix_pop(matrix_model);

	matrix_translate(matrix_model, -torso->size[0] * 0.1F * 0.5F + leg->size[0] * 0.1F * 0.5F,
					 -torso->size[2] * 0.1F * (p->input.keys.crouch ? 0.6F : 1.0F),
					 p->input.keys.crouch ? (-torso->size[2] * 0.1F * 0.75F) : 0.0F);
	matrix_rotate(matrix_model, -45.0F * foot_function(p) * a, 1.0F, 0.0F, 0.0F);
	matrix_rotate(matrix_model, -45.0F * foot_function(p) * b, 0.0F, 0.0F, 1.0F);
	matrix_upload();
	player_esp_draw_part(leg, red, green, blue, filled);

	matrix_identity(matrix_model);
	matrix_translate(matrix_model, p->physics.eye.x, p->physics.eye.y + height, p->physics.eye.z);
	matrix_translate(matrix_model, 0.0F, p->input.keys.crouch * 0.1F - 0.1F * 2, 0.0F);
	matrix_pointAt(matrix_model, ox, oy, oz);
	matrix_rotate(matrix_model, 90.0F, 0.0F, 1.0F, 0.0F);
	if(p->input.keys.sprint && !p->input.keys.crouch)
		matrix_rotate(matrix_model, 45.0F, 1.0F, 0.0F, 0.0F);
	float* angles = player_tool_func(p);
	matrix_rotate(matrix_model, angles[0], 1.0F, 0.0F, 0.0F);
	matrix_rotate(matrix_model, angles[1], 0.0F, 1.0F, 0.0F);
	matrix_upload();
	player_esp_draw_part(&box_arm_left, red, green, blue, filled);
	matrix_rotate(matrix_model, -45.0F, 0.0F, 1.0F, 0.0F);
	matrix_upload();
	player_esp_draw_part(&box_arm_right, red, green, blue, filled);

	matrix_pop(matrix_model);
	glDepthMask(depth_write_was_on);
	if(depth_was_on) glEnable(GL_DEPTH_TEST);
	if(spherical_fog_was_on) glx_enable_sphericalfog();
#ifdef OPENGL_CORE
	if(cull_was_on) glEnable(GL_CULL_FACE);
#elif !defined(OPENGL_ES)
	if(cull_was_on) glEnable(GL_CULL_FACE);
	if(color_material_was_on) glEnable(GL_COLOR_MATERIAL);
	if(lighting_was_on) glEnable(GL_LIGHTING);
	if(tex_was_on) glEnable(GL_TEXTURE_2D);
	if(fog_was_on) glEnable(GL_FOG);
#endif
	glColor3f(1.0F, 1.0F, 1.0F);
	matrix_upload();
}

/* An unlit lamp tip makes every synthetic remote flashlight visible, even
 * when that player's projected light isn't among the four nearest shader
 * sources this frame. Draw it depth-tested so walls still hide the player. */
static void player_render_flashlight_tip(int id) {
	float pos[3];
	if(!lighting_remote_flashlight_position(id, pos))
		return;
	/* A flickering light's lamp goes dark with its beam. */
	if(flashlight_ext_dark(id, window_time()))
		return;

	float dx = camera_x - pos[0], dz = camera_z - pos[2];
	float length = sqrtf(dx * dx + dz * dz);
	float right_x = length > 0.0001F ? dz / length : 1.0F;
	float right_z = length > 0.0001F ? -dx / length : 0.0F;
	const int order[6] = {0, 1, 2, 0, 2, 3};
	float previous_color[4];
#ifdef GLX_PROGRAMMABLE
	glx_get_current_color(previous_color);
#else
	glGetFloatv(GL_CURRENT_COLOR, previous_color);
#endif
	unsigned int previous_program = glx_current_program();
#if !defined(OPENGL_ES) && !defined(OPENGL_CORE)
	GLboolean texture_enabled = glIsEnabled(GL_TEXTURE_2D);
	GLboolean lighting_enabled = glIsEnabled(GL_LIGHTING);
	if(texture_enabled)
		glDisable(GL_TEXTURE_2D);
	if(lighting_enabled)
		glDisable(GL_LIGHTING);
#endif

	matrix_push(matrix_model);
	matrix_identity(matrix_model);
#ifdef GLX_PROGRAMMABLE
	glx_use_default_shader();
#else
	glx_use_program(0);
#endif
	matrix_upload();
	for(int pass = 0; pass < 2; pass++) {
		float size = pass ? 0.025F : 0.065F;
		float corners[4][3] = {
			{pos[0], pos[1] + size, pos[2]},
			{pos[0] + right_x * size, pos[1], pos[2] + right_z * size},
			{pos[0], pos[1] - size, pos[2]},
			{pos[0] - right_x * size, pos[1], pos[2] - right_z * size}
		};
		float vertices[18];
		for(int i = 0; i < 6; i++)
			memcpy(&vertices[i * 3], corners[order[i]], 3 * sizeof(float));
		if(flashlight_ext_negotiated()) {
			struct flashlight_beam beam = flashlight_ext_beam(id);
			float scale = pass ? 1.0F : 0.70F;
			glColor3f(scale * beam.red / 255.0F, scale * beam.green / 255.0F,
			            scale * beam.blue / 255.0F);
		} else {
			glColor3f(1.0F, pass ? 0.95F : 0.70F, pass ? 0.80F : 0.45F);
		}
		glx_draw_vertices_3d(vertices, 6, GL_TRIANGLES);
	}
	glColor4f(previous_color[0], previous_color[1], previous_color[2], previous_color[3]);
	matrix_pop(matrix_model);
	glx_use_program(previous_program);
	matrix_upload();
#if !defined(OPENGL_ES) && !defined(OPENGL_CORE)
	if(texture_enabled)
		glEnable(GL_TEXTURE_2D);
	if(lighting_enabled)
		glEnable(GL_LIGHTING);
#endif
}

/* ---- VR players (vr_presence_ext): a VR player's tracked head and hands,
   drawn as XRSpades draws them on a monitor (ClientPlayer.cpp: the remote VR
   body, LeanTorsoToNeck and AddVRBody). Everything is in world axes
   (x, up, z); the pose's offsets are from the sender's eye. */

static void vr_v3(float out[3], float x, float y, float z) {
	out[0] = x;
	out[1] = y;
	out[2] = z;
}
static float vr_dot(const float a[3], const float b[3]) {
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}
static void vr_cross(const float a[3], const float b[3], float out[3]) {
	float x = a[1] * b[2] - a[2] * b[1], y = a[2] * b[0] - a[0] * b[2], z = a[0] * b[1] - a[1] * b[0];
	vr_v3(out, x, y, z);
}
static float vr_len(const float a[3]) {
	return sqrtf(vr_dot(a, a));
}
static void vr_norm(float a[3]) {
	float l = vr_len(a);
	if(l > 1e-6F) {
		a[0] /= l;
		a[1] /= l;
		a[2] /= l;
	}
}
/* out = a + b * k */
static void vr_madd(const float a[3], const float b[3], float k, float out[3]) {
	vr_v3(out, a[0] + b[0] * k, a[1] + b[1] * k, a[2] + b[2] * k);
}

/* Multiplies the model matrix by the frame with these columns and origin. */
static void vr_apply_frame(const float x[3], const float y[3], const float z[3], const float o[3]) {
	mat4 m = {{x[0], x[1], x[2], 0.0F}, {y[0], y[1], y[2], 0.0F}, {z[0], z[1], z[2], 0.0F}, {o[0], o[1], o[2], 1.0F}};
	glmc_mat4_mul(matrix_model, m, matrix_model);
}

/* An upright model frame (the one pointAt + rotate(90, y) gives the player
   models: +Z forward, +Y up, +X = up x forward) from forward and up. */
static void vr_apply_upright(const float fwd[3], const float up[3], const float o[3]) {
	float x[3];
	vr_cross(up, fwd, x);
	vr_apply_frame(x, up, fwd, o);
}

/* A turn about the hips: the smallest one taking the torso's up onto the
   neck, at most `max_lean` radians (Rodrigues; s = sin, c = cos, k unit). */
struct vr_turn {
	float k[3], s, c;
};
static void vr_turn_apply(const struct vr_turn* t, const float v[3], float out[3]) {
	if(t->s < 1e-5F) {
		vr_v3(out, v[0], v[1], v[2]);
		return;
	}
	float kxv[3];
	vr_cross(t->k, v, kxv);
	float kd = vr_dot(t->k, v) * (1.0F - t->c);
	for(int i = 0; i < 3; i++) out[i] = v[i] * t->c + kxv[i] * t->s + t->k[i] * kd;
}

struct vr_body {
	struct vr_frame f;
	float eye[3];        /* the sender's eye, where the offsets are from */
	float fwd[3], right[3]; /* the body's heading, level */
	bool crouch;         /* drawn crouching (the server's crouch, or a duck in the room) */
	float drop;          /* how far the whole body is lowered for a duck in the room */
	float hips[3], top[3], torso_len;
	struct vr_turn lean;
	float torso_up[3], torso_right[3];
};

/* A VR player's eye: where KyroSpades hangs the torso from (eye.y +
   player_height - 0.25) is the torso's top, and XRSpades hangs a still head's
   neck, 0.2 under the eye, from that top. Standing 0.85 + 0.2; crouched the
   top is 0.80 and XRSpades' neck 0.05 above it: 1.05 both ways. */
#define VR_EYE_ABOVE_PHYSICS 1.05F

static bool vr_body_setup(struct Player* p, int id, struct vr_body* b) {
	if(id == local_player_id || id >= PLAYERS_MAX || !p->alive || !vr_presence_ext_frame(id, game_time(), &b->f))
		return false;
	vr_v3(b->eye, p->physics.eye.x, p->physics.eye.y + VR_EYE_ABOVE_PHYSICS, p->physics.eye.z);
	/* The body turns with the head, not with the facing, which jumps to the
	   gun hand while they shoot. */
	float hf[3] = {b->f.head.forward[0], 0.0F, b->f.head.forward[2]};
	if(vr_len(hf) > 0.1F) {
		vr_norm(hf);
	} else {
		vr_v3(hf, p->orientation_smooth.x, 0.0F, p->orientation_smooth.z);
		if(vr_len(hf) < 1e-4F)
			vr_v3(hf, 1.0F, 0.0F, 0.0F);
		vr_norm(hf);
	}
	vr_v3(b->fwd, hf[0], 0.0F, hf[2]);
	/* AoS right of a level heading (x, y) is (-y, x); in these axes: */
	vr_v3(b->right, -hf[2], 0.0F, hf[0]);
	b->crouch = p->input.keys.crouch;
	b->drop = 0.0F;
	return true;
}

/* Where the neck is: under the tracked head, along its own down. */
static void vr_neck(const struct vr_body* b, float out[3]) {
	float head[3];
	vr_madd(b->eye, b->f.head.offset, 1.0F, head);
	vr_madd(head, b->f.head.up, -0.2F, out);
}

/* The torso leans from the hips to under the tracked head, so leaning,
   ducking and a head above the game's eye keep the head on the shoulders.
   `top` is the unleaned torso's top. */
static void vr_body_lean(struct vr_body* b, const float top[3], float torso_len) {
	float up[3] = {0.0F, 1.0F, 0.0F};
	float neck[3], d[3];
	vr_neck(b, neck);
	b->torso_len = torso_len;
	vr_madd(top, up, -torso_len, b->hips);
	for(int i = 0; i < 3; i++) d[i] = neck[i] - top[i];
	/* A head this far off is lag or a floor measured wrong; a torso lying
	   flat looks worse than a head a little off its shoulders. */
	float horiz = sqrtf(d[0] * d[0] + d[2] * d[2]);
	if(horiz > 0.5F) {
		d[0] *= 0.5F / horiz;
		d[2] *= 0.5F / horiz;
	}
	d[1] = fmaxf(-0.6F, fminf(0.3F, d[1]));
	for(int i = 0; i < 3; i++) neck[i] = top[i] + d[i];
	float to[3];
	for(int i = 0; i < 3; i++) to[i] = neck[i] - b->hips[i];
	b->lean.s = 0.0F;
	b->lean.c = 1.0F;
	vr_v3(b->lean.k, 0.0F, 1.0F, 0.0F);
	if(vr_len(to) >= 0.1F) {
		vr_norm(to);
		float k[3];
		vr_cross(up, to, k);
		float s = vr_len(k), c = vr_dot(up, to);
		const float max_lean = 25.0F / 180.0F * 3.14159265F;
		if(atan2f(s, c) > max_lean) {
			s = sinf(max_lean);
			c = cosf(max_lean);
		}
		if(vr_len(k) > 1e-6F) {
			vr_norm(k);
			vr_v3(b->lean.k, k[0], k[1], k[2]);
			b->lean.s = s;
			b->lean.c = c;
		}
	}
	vr_turn_apply(&b->lean, up, b->torso_up);
	vr_turn_apply(&b->lean, b->right, b->torso_right);
	vr_madd(b->hips, b->torso_up, torso_len, b->top);
}

/* The lean, as a turn about the hips, ahead of a body part's own matrix. */
static void vr_apply_lean(const struct vr_body* b) {
	if(b->lean.s < 1e-5F)
		return;
	float angle = atan2f(b->lean.s, b->lean.c) / 3.14159265F * 180.0F;
	matrix_translate(matrix_model, b->hips[0], b->hips[1], b->hips[2]);
	matrix_rotate(matrix_model, angle, b->lean.k[0], b->lean.k[1], b->lean.k[2]);
	matrix_translate(matrix_model, -b->hips[0], -b->hips[1], -b->hips[2]);
}

/* A kv6 drawn the way OpenSpades' FromAxis(a0, a1, a2) * Scale(s0, s1, s2)
   draws it (voxel units, the file's own axes). KyroSpades' model space is
   (kv6 x, -kv6 z, kv6 y) times the model's scale, so the columns are a0,
   -a2 and a1. */
static void vr_render_os_part(struct kv6_t* model, int team, const float a0[3], const float a1[3],
							  const float a2[3], const float o[3], float s0, float s1, float s2) {
	if(!model->voxels)
		return;
	float inv = 1.0F / model->scale;
	float x[3], y[3], z[3];
	for(int i = 0; i < 3; i++) {
		x[i] = a0[i] * s0 * inv;
		y[i] = -a2[i] * s2 * inv;
		z[i] = a1[i] * s1 * inv;
	}
	matrix_push(matrix_model);
	vr_apply_frame(x, y, z, o);
	matrix_upload();
	kv6_render(model, team);
	matrix_pop(matrix_model);
}

/* An arm segment from `from` to `to`, `voxels` long as made (AddVRBody's
   armMatrix on a drawn body: 0.08 thick, stretched to reach). */
static void vr_render_segment(struct kv6_t* model, int team, const float from[3], const float to[3], float voxels) {
	float a2[3] = {to[0] - from[0], to[1] - from[1], to[2] - from[2]};
	float len = vr_len(a2);
	if(len > 1e-4F)
		vr_norm(a2);
	else
		vr_v3(a2, 0.0F, -1.0F, 0.0F);
	float down[3] = {0.0F, -1.0F, 0.0F}, xaxis[3] = {1.0F, 0.0F, 0.0F}, a1[3], a0[3];
	vr_cross(a2, down, a1);
	if(vr_len(a1) < 1e-3F)
		vr_cross(a2, xaxis, a1);
	vr_norm(a1);
	vr_cross(a1, a2, a0);
	vr_norm(a0);
	vr_render_os_part(model, team, a0, a1, a2, from, 0.08F, 0.08F, fmaxf(len, 0.05F) / voxels);
}

/* Both arms from the leaned torso's shoulders to the tracked hands: two
   bones, the elbow bent down and out, and the hand turned as the controller. */
static void vr_render_arms(const struct vr_body* b, int team) {
	const float upper = 0.55F, fore = 0.55F;
	float down[3] = {0.0F, -1.0F, 0.0F};
	for(int h = 0; h < 2; h++) {
		if(!vr_frame_has_hand(&b->f, h))
			continue;
		const struct vr_part* hp = &b->f.hand[h];
		bool left = h == VR_HAND_LEFT;
		float hand[3], wrist[3], shoulder[3], tmp[3];
		vr_madd(b->eye, hp->offset, 1.0F, hand);
		vr_madd(hand, hp->forward, -0.08F, wrist);
		vr_madd(b->top, b->torso_right, left ? -0.42F : 0.42F, tmp);
		vr_madd(tmp, b->torso_up, -0.15F, shoulder);

		float sw[3] = {wrist[0] - shoulder[0], wrist[1] - shoulder[1], wrist[2] - shoulder[2]};
		float d = vr_len(sw), dir[3];
		if(d > 1e-4F)
			vr_v3(dir, sw[0] / d, sw[1] / d, sw[2] / d);
		else
			vr_v3(dir, b->fwd[0], b->fwd[1], b->fwd[2]);
		float bend[3];
		for(int i = 0; i < 3; i++)
			bend[i] = down[i] + b->right[i] * (left ? -0.6F : 0.6F) - b->fwd[i] * 0.2F;
		float along = vr_dot(bend, dir);
		for(int i = 0; i < 3; i++) bend[i] -= dir[i] * along;
		if(vr_len(bend) > 1e-4F)
			vr_norm(bend);
		else
			vr_v3(bend, 0.0F, -1.0F, 0.0F);
		float reach = fmaxf(0.05F, fminf(d, upper + fore - 1e-3F));
		float x = (upper * upper - fore * fore + reach * reach) / (2.0F * reach);
		float y = sqrtf(fmaxf(upper * upper - x * x, 0.0F));
		float elbow[3];
		for(int i = 0; i < 3; i++) elbow[i] = shoulder[i] + dir[i] * x + bend[i] * y;

		vr_render_segment(&model_playerforearm, team, elbow, wrist, 9.0F);
		vr_render_segment(&model_playerupperarm, team, shoulder, elbow, 12.0F);
		/* The hand: its length along the controller's forward, a little
		   ahead of the wrist. */
		float at[3], hdown[3] = {-hp->up[0], -hp->up[1], -hp->up[2]};
		vr_madd(wrist, hp->forward, 0.1F, at);
		vr_render_os_part(&model_playerhand, team, hdown, hp->right, hp->forward, at, 0.08F, 0.08F, 0.07F);
	}
}

/* The tool's frame in the tool hand: KyroSpades' tool models have their
   pivot about where the hand closes on them (the gun's magazine), so the
   tool sits at the hand, pointing where the controller points. A shot kicks
   it back and lifts the muzzle; a spade swings as it does on everybody. */
static bool vr_tool_frame(const struct vr_body* b, struct Player* p) {
	int th = (b->f.flags & VR_POSE_TOOL_IN_LEFT_HAND) ? VR_HAND_LEFT : VR_HAND_RIGHT;
	if(!vr_frame_has_hand(&b->f, th))
		return false;
	const struct vr_part* hp = &b->f.hand[th];
	float hand[3];
	vr_madd(b->eye, hp->offset, 1.0F, hand);
	vr_apply_upright(hp->forward, hp->up, hand);
	if(p->held_item == TOOL_GUN) {
		float delay = weapon_delay(p->weapon);
		float since = game_time() - p->gun_shoot_timer;
		if(delay > 0.0F && since >= 0.0F && since < delay) {
			float k = fmaxf(0.0F, fminf(1.0F, ((delay - since) / delay - 0.5F) * 2.0F));
			k *= k;
			float kick = p->weapon == WEAPON_SMG ? 1.5F : (p->weapon == WEAPON_SHOTGUN ? 6.0F : 4.0F);
			matrix_translate(matrix_model, 0.0F, 0.0F, -0.06F * k);
			matrix_rotate(matrix_model, -kick * k, 1.0F, 0.0F, 0.0F);
		}
	} else if(p->held_item == TOOL_SPADE) {
		float* angles = player_tool_func(p);
		matrix_rotate(matrix_model, angles[0], 1.0F, 0.0F, 0.0F);
		matrix_rotate(matrix_model, angles[1], 0.0F, 1.0F, 0.0F);
	}
	return true;
}

void player_render(struct Player* p, int id) {
	player_model_light(p, id);

	/* Spectator ESP is drawn as TigerSpades-style colored outline boxes in
	   player_render_all(); keep the normal model renderer depth-correct. */
	int esp_active = 0;
	int obscured = 0;
	int in_view = player_in_view(p);

	if(camera_mode == CAMERAMODE_SPECTATOR && p->team != TEAM_SPECTATOR && !cameracontroller_bodyview_mode && settings.show_names_in_spec) {
		matrix_push(matrix_model);
		matrix_translate(matrix_model, p->pos.x, p->physics.eye.y + player_height(p) + 1.25F, p->pos.z);
		matrix_rotate(matrix_model, camera_rot_x / PI * 180.0F + 180.0F, 0.0F, 1.0F, 0.0F);
		matrix_rotate(matrix_model, -camera_rot_y / PI * 180.0F + 90.0F, 1.0F, 0.0F, 0.0F);
		matrix_scale(matrix_model, 1.0F / 92.0F, 1.0F / 92.0F, 1.0F / 92.0F);
		matrix_upload();

		switch(p->team) {
			case TEAM_1: glColor3ub(gamestate.team_1.red, gamestate.team_1.green, gamestate.team_1.blue); break;
			case TEAM_2: glColor3ub(gamestate.team_2.red, gamestate.team_2.green, gamestate.team_2.blue); break;
		}

		font_select(FONT_FIXEDSYS);
		/* A nameplate belongs to its player, not to whatever block happens to
		   be between the camera and it. esp_active is currently always 0 (the
		   ESP is drawn as outline boxes in player_render_all()), so this
		   must not be conditional. */
		GLboolean depth_test_was_on = glIsEnabled(GL_DEPTH_TEST);
		glDisable(GL_DEPTH_TEST);
		glx_set_alpha_test(true, 0.5F);
		font_centered(0, 0, 64, p->name);
		glx_set_alpha_test(false, 0.0F);
		if(depth_test_was_on)
			glEnable(GL_DEPTH_TEST);
		else
			glDisable(GL_DEPTH_TEST);
		matrix_pop(matrix_model);
		matrix_upload();
	}

	float l = sqrt(distance3D(p->orientation_smooth.x, p->orientation_smooth.y, p->orientation_smooth.z, 0, 0, 0));
	float ox = l > 0.0001F ? p->orientation_smooth.x / l : 1.0F;
	float oy = l > 0.0001F ? p->orientation_smooth.y / l : 0.0F;
	float oz = l > 0.0001F ? p->orientation_smooth.z / l : 0.0F;

	if(!p->alive) {
		if(id != local_player_id || camera_mode != CAMERAMODE_DEATH) {
			matrix_push(matrix_model);
			matrix_translate(matrix_model, p->pos.x, p->pos.y + 0.25F, p->pos.z);
			matrix_pointAt(matrix_model, ox, 0.0F, oz);
			matrix_rotate(matrix_model, 90.0F, 0.0F, 1.0F, 0.0F);
			if(p->physics.velocity.y < 0.05F && p->pos.y < 1.5F)
				matrix_translate(matrix_model, 0.0F, (sin(game_time() * 1.5F) - 1.0F) * 0.1F, 0.0F);
			matrix_upload();
			if(esp_active) {
				if(obscured || !in_view) {
					glColor3ub(0, 0, 0);
				}
				glDisable(GL_DEPTH_TEST);
			}
			kv6_render(smoke_ext_outfits_part(p->outfit, id, SMOKE_OUTFIT_DEAD,
				&model_zombie_dead, &model_playerdead), player_model_team(p, id));
			if(esp_active) {
				glEnable(GL_DEPTH_TEST);
			}
			matrix_pop(matrix_model);
		}

		return;
	}

	float time = game_time() * 1000.0F;

	/* A VR player (vr_presence_ext): the body turns with the tracked head,
	   and a head ducked well under a standing neck is drawn crouching, the
	   whole body lowered as a crouch lowers it. */
	struct vr_body vrb;
	bool vr = vr_body_setup(p, id, &vrb);
	if(vr) {
		ox = vrb.fwd[0];
		oy = 0.0F;
		oz = vrb.fwd[2];
		if(!vrb.crouch) {
			float neck[3];
			vr_neck(&vrb, neck);
			if(neck[1] < p->physics.eye.y + player_height(p) - 0.25F - 0.35F) {
				vrb.crouch = true;
				vrb.drop = 0.95F;
			}
		}
	}
	bool crouch = vr ? vrb.crouch : p->input.keys.crouch;

	struct kv6_t* torso = crouch
		? smoke_ext_outfits_part(p->outfit, id, SMOKE_OUTFIT_TORSOC, &model_zombie_torsoc, &model_playertorsoc)
		: smoke_ext_outfits_part(p->outfit, id, SMOKE_OUTFIT_TORSO, &model_zombie_torso, &model_playertorso);
	struct kv6_t* leg_left = crouch
		? smoke_ext_outfits_part(p->outfit, id, SMOKE_OUTFIT_LEGC, &model_zombie_legc, &model_playerlegc)
		: smoke_ext_outfits_part(p->outfit, id, SMOKE_OUTFIT_LEG, &model_zombie_leg, &model_playerleg);
	struct kv6_t* leg_right = crouch
		? smoke_ext_outfits_part(p->outfit, id, SMOKE_OUTFIT_LEGRIGHTC, &model_zombie_legrightc, leg_left)
		: smoke_ext_outfits_part(p->outfit, id, SMOKE_OUTFIT_LEGRIGHT, &model_zombie_legright, leg_left);
	float height = player_height(p);
	if(id != local_player_id)
		height -= 0.25F;
	float body_y = p->physics.eye.y + height - (vr ? vrb.drop : 0.0F);
	if(vr) {
		float top[3] = {p->physics.eye.x, body_y, p->physics.eye.z};
		vr_body_lean(&vrb, top, torso->zsiz * 0.1F * (crouch ? 0.6F : 1.0F));
	}

	float len = sqrtf(p->orientation.x * p->orientation.x + p->orientation.z * p->orientation.z);
	float fx = len > 0.0001F ? p->orientation.x / len : 1.0F;
	float fy = len > 0.0001F ? p->orientation.z / len : 0.0F;
	if(vr) {
		fx = vrb.fwd[0];
		fy = vrb.fwd[2];
	}

	/* Project motion onto an orthonormal forward/sideways basis; fx can be 0. */
	float a = (p->physics.velocity.x * fx + p->physics.velocity.z * fy) / 0.25F;
	float b = (-p->physics.velocity.x * fy + p->physics.velocity.z * fx) / 0.25F;

	int render_body = (id != local_player_id || !p->alive || camera_mode != CAMERAMODE_FPS)
		&& !((camera_mode == CAMERAMODE_BODYVIEW || camera_mode == CAMERAMODE_SPECTATOR)
			 && cameracontroller_bodyview_mode && cameracontroller_bodyview_player == id);

	int render_fpv = (id == local_player_id && camera_mode == CAMERAMODE_FPS)
		|| ((camera_mode == CAMERAMODE_BODYVIEW || camera_mode == CAMERAMODE_SPECTATOR)
			&& cameracontroller_bodyview_mode && cameracontroller_bodyview_player == id);

	// For non-local players (like team select preview models), always render full body
	if(id >= PLAYERS_MAX) {
		render_body = 1;
		render_fpv = 0;
	}

	int local_fpv = render_fpv && id == local_player_id && camera_mode == CAMERAMODE_FPS;
	/* The iron-sight image replaces the viewmodel. With it off, hiding is optional. */
	int hide_ads_viewmodel = local_fpv && p->held_item == TOOL_GUN
		&& (settings.iron_sight ? camera_ads_scope_progress > 0.0F
		    : settings.hide_weapon_model_during_ads && camera_ads_progress > 0.0F);
	int render_arms = !hide_ads_viewmodel && (!local_fpv || settings.player_arms);

	// Render body parts (head, torso, legs) only when render_body is true
	// In FPV mode with player_arms setting enabled, only arms will be rendered (see below)
	if(render_body) {
		if(esp_active) {
			if(obscured || !in_view) {
				glColor3ub(0, 0, 0);
			}
			glDisable(GL_DEPTH_TEST);
		}
		if(vr) {
			/* The tracked head, on the leaned torso's top so it stays on
			   the shoulders. */
			matrix_push(matrix_model);
			vr_apply_upright(vrb.f.head.forward, vrb.f.head.up, vrb.top);
			matrix_upload();
			kv6_render(smoke_ext_outfits_part(p->outfit, id, SMOKE_OUTFIT_HEAD,
				&model_zombie_head, &model_playerhead), player_model_team(p, id));
			matrix_pop(matrix_model);
		} else {
		matrix_push(matrix_model);
		matrix_translate(matrix_model, p->physics.eye.x, body_y, p->physics.eye.z);
		float head_scale
			= sqrtf(p->orientation.x * p->orientation.x + p->orientation.y * p->orientation.y
				+ p->orientation.z * p->orientation.z);
		matrix_translate(matrix_model, 0.0F,
						 model_playerhead.zpiv * (head_scale * model_playerhead.scale - model_playerhead.scale), 0.0F);
		matrix_scale3(matrix_model, head_scale);
		matrix_pointAt(matrix_model, ox, oy, oz);
		matrix_rotate(matrix_model, 90.0F, 0.0F, 1.0F, 0.0F);
		matrix_upload();
		kv6_render(smoke_ext_outfits_part(p->outfit, id, SMOKE_OUTFIT_HEAD,
			&model_zombie_head, &model_playerhead), player_model_team(p, id));
		matrix_pop(matrix_model);
		}

		matrix_push(matrix_model);
		if(vr)
			vr_apply_lean(&vrb);
		matrix_translate(matrix_model, p->physics.eye.x, body_y, p->physics.eye.z);
		matrix_pointAt(matrix_model, ox, 0.0F, oz);
		matrix_rotate(matrix_model, 90.0F, 0.0F, 1.0F, 0.0F);
		matrix_upload();
		kv6_render(torso, player_model_team(p, id));
		matrix_pop(matrix_model);

		if(gamestate.gamemode_type == GAMEMODE_CTF
		   && ((TEAM_1_INTEL_HELD(gamestate.gamemode.ctf)
				&& gamestate.gamemode.ctf.team_1_intel_location.held.player_id == id)
			   || (TEAM_2_INTEL_HELD(gamestate.gamemode.ctf)
				   && gamestate.gamemode.ctf.team_2_intel_location.held.player_id == id))) {
			matrix_push(matrix_model);
			if(vr)
				vr_apply_lean(&vrb);
			matrix_translate(matrix_model, p->physics.eye.x, body_y, p->physics.eye.z);
			matrix_pointAt(matrix_model, -oz, 0.0F, ox);
			matrix_translate(
				matrix_model, (torso->xsiz - model_intel.xsiz) * 0.5F * torso->scale,
				-(torso->zpiv - torso->zsiz * 0.5F + model_intel.zsiz * (crouch ? 0.125F : 0.25F))
					* torso->scale,
				(torso->ypiv + model_intel.ypiv) * torso->scale);
			matrix_scale3(matrix_model, torso->scale / model_intel.scale);
			if(crouch) {
				matrix_rotate(matrix_model, -45.0F, 1.0F, 0.0F, 0.0F);
			}
			matrix_upload();
			int t = TEAM_SPECTATOR;
			if(TEAM_1_INTEL_HELD(gamestate.gamemode.ctf) && gamestate.gamemode.ctf.team_1_intel_location.held.player_id == id)
				t = TEAM_1;
			if(TEAM_2_INTEL_HELD(gamestate.gamemode.ctf) && gamestate.gamemode.ctf.team_2_intel_location.held.player_id == id)
				t = TEAM_2;
			kv6_render(&model_intel, t);
			matrix_pop(matrix_model);
		}

		matrix_push(matrix_model);
		matrix_translate(matrix_model, p->physics.eye.x, body_y, p->physics.eye.z);
		matrix_pointAt(matrix_model, ox, 0.0F, oz);
		matrix_rotate(matrix_model, 90.0F, 0.0F, 1.0F, 0.0F);
		matrix_translate(matrix_model, torso->xsiz * 0.1F * 0.5F - leg_left->xsiz * 0.1F * 0.5F,
						 -torso->zsiz * 0.1F * (crouch ? 0.6F : 1.0F),
						 crouch ? (-torso->zsiz * 0.1F * 0.75F) : 0.0F);
		matrix_rotate(matrix_model, 45.0F * foot_function(p) * a, 1.0F, 0.0F, 0.0F);
		matrix_rotate(matrix_model, 45.0F * foot_function(p) * b, 0.0F, 0.0F, 1.0F);
		matrix_upload();
		kv6_render(leg_left, player_model_team(p, id));
		matrix_pop(matrix_model);

		matrix_push(matrix_model);
		matrix_translate(matrix_model, p->physics.eye.x, body_y, p->physics.eye.z);
		matrix_pointAt(matrix_model, ox, 0.0F, oz);
		matrix_rotate(matrix_model, 90.0F, 0.0F, 1.0F, 0.0F);
		matrix_translate(matrix_model, -torso->xsiz * 0.1F * 0.5F + leg_right->xsiz * 0.1F * 0.5F,
						 -torso->zsiz * 0.1F * (crouch ? 0.6F : 1.0F),
						 crouch ? (-torso->zsiz * 0.1F * 0.75F) : 0.0F);
		matrix_rotate(matrix_model, -45.0F * foot_function(p) * a, 1.0F, 0.0F, 0.0F);
		matrix_rotate(matrix_model, -45.0F * foot_function(p) * b, 0.0F, 0.0F, 1.0F);
		matrix_upload();
		kv6_render(leg_right, player_model_team(p, id));
		matrix_pop(matrix_model);
		if(esp_active) {
			glEnable(GL_DEPTH_TEST);
		}
	}

	bool unshadowed_viewmodel = id == local_player_id && camera_mode == CAMERAMODE_FPS;
	if(unshadowed_viewmodel)
		kv6_calclight_viewmodel();

	matrix_push(matrix_model);
	/* A VR player's arms reach the tracked hands, and the tool is in the
	   tool hand; with no tool hand tracked, the usual tool and no arms. */
	bool vr_hand_tool = false;
	if(vr && render_body) {
		if(render_arms)
			vr_render_arms(&vrb, player_model_team(p, id));
		render_arms = 0;
		vr_hand_tool = vr_tool_frame(&vrb, p);
	}
	if(!vr_hand_tool) {
	if(id == local_player_id && camera_mode == CAMERAMODE_FPS) {
		/* Anchor the first-person viewmodel to the RENDERED camera instead
		   of the raw simulated eye. camera_x/y/z already contain the
		   interpolated eye, player_height and every view-only easer
		   (correction smoothing, crouch ease, landing dip); gunlag_y keeps
		   the legacy last_cy vertical gun lag on top. Without this, the gun
		   stayed at the sim position while the camera glided after server
		   corrections -> the viewmodel visibly vibrated on laggy servers. */
		matrix_translate(matrix_model, camera_x, camera_y + cameracontroller_gunlag_y, camera_z);
	} else {
		matrix_translate(matrix_model, p->physics.eye.x, p->physics.eye.y + height, p->physics.eye.z);
	}
	if(!render_fpv)
		matrix_translate(matrix_model, 0.0F, p->input.keys.crouch * 0.1F - 0.1F * 2, 0.0F);
	matrix_pointAt(matrix_model, ox, oy, oz);
	matrix_rotate(matrix_model, 90.0F, 0.0F, 1.0F, 0.0F);
	if(render_fpv)
		matrix_translate(matrix_model, 0.0F, -2 * 0.1F, -2 * 0.1F);

	if(render_fpv) {
		float curTime = game_time();
		float dt = curTime - os_last_time;
		if(os_last_time == 0.0f) dt = 0.016f;
		if(dt < 0) dt = 0.016f;
		if(dt > 0.05f) dt = 0.05f;
		os_last_time = curTime;
		float sprintTarget = (p->input.keys.sprint && !p->input.keys.crouch && p->alive) ? 1.0f : 0.0f;
		float mv = sqrtf(p->physics.velocity.x*p->physics.velocity.x + p->physics.velocity.z*p->physics.velocity.z);
		if(mv < 0.02f) sprintTarget = 0;
		os_sprint_state = sprintTarget;
		float ss = os_sprint_state * os_sprint_state;
		if(ss > os_sprint_smooth) os_sprint_smooth = os_lerp_smooth(os_sprint_smooth, ss, dt, 0.00025f); // faster enter for tactical
		else os_sprint_smooth = os_lerp_smooth(os_sprint_smooth, ss, dt, 0.0006f); // slightly faster exit
		float raiseTarget = 1.0f;
		if(curTime - p->item_showup < 0.15f) { raiseTarget = (curTime - p->item_showup) / 0.15f; if(raiseTarget < 0) raiseTarget = 0; if(raiseTarget > 1) raiseTarget = 1; }
		os_raise_state = os_lerp_smooth(os_raise_state, raiseTarget, dt, 0.0005f);
		/* Crouching takes priority over a stale sprint input (common with the
		   touch joystick), so it must not suppress the ADS animation. */
		float aimTarget = ((!local_fpv || settings.iron_sight)
			&& p->held_item == TOOL_GUN && p->input.buttons.rmb
			&& (!p->input.keys.sprint || p->input.keys.crouch)) ? 1.0f : 0.0f;
		os_aim_state = aimTarget;
		os_aim_smooth = os_lerp_smooth(os_aim_smooth, os_aim_state, dt, 0.0008f);
		float speed = sqrtf(p->physics.velocity.x * p->physics.velocity.x
			+ p->physics.velocity.z * p->physics.velocity.z) / 0.25f;
		if(speed > 2.5f) speed = 2.5f;
		float* f = player_tool_translate_func(p);
		float swayX=0, swayY=0;
		if(p == &players[local_player_id]) {
			if(!os_sway_initialized) {
				os_last_rot_x = camera_rot_x;
				os_last_rot_y = camera_rot_y;
				os_sway_initialized = 1;
			}

			float dX = camera_rot_x - os_last_rot_x;
			float dY = camera_rot_y - os_last_rot_y;
			if(dX > PI) dX -= DOUBLEPI;
			if(dX < -PI) dX += DOUBLEPI;
			os_last_rot_x = camera_rot_x;
			os_last_rot_y = camera_rot_y;

			/* The old code applied the latest mouse-event delta directly to
			   the model. Input events do not arrive evenly between rendered
			   frames, so the arms alternated between a jump and no movement;
			   ADS looked smooth only because it hides the arms. Convert the
			   delta to its 60 Hz equivalent, clamp it, then use a fast
			   frame-rate-independent low-pass filter. This preserves responsive
			   weapon sway without exposing event timing as visible jitter. */
			float frame_scale = 1.0F / fmaxf(dt * 60.0F, 0.25F);
			frame_scale = fminf(frame_scale, 4.0F);
			float target_x = dX * 0.30F * frame_scale;
			float target_y = dY * 0.22F * frame_scale;
			target_x = fmaxf(-0.03F, fminf(0.03F, target_x));
			target_y = fmaxf(-0.03F, fminf(0.03F, target_y));
			float sway_alpha = 1.0F - expf(-30.0F * dt);
			os_sway_x += (target_x - os_sway_x) * sway_alpha;
			os_sway_y += (target_y - os_sway_y) * sway_alpha;
			swayX = os_sway_x;
			swayY = os_sway_y;
		}
		float s = os_sprint_smooth;
		// expose to HUD for tactical sprint crosshair hide and dynamic target gap
		if(p == &players[local_player_id]) {
			tactical_sprint_amount = s;
			weapon_raise_state = os_raise_state;
		}
		// --- TACTICAL SPRINT (Option 2) ---
		// Instead of tiny nudge, we lower weapon completely out of view to bottom-right
		if(p->held_item == TOOL_GUN) {
			// Point gun down and to the side, like carrying at hip
			matrix_rotate(matrix_model, s * -22.0f, 0.0f, 1.0f, 0.0f);
			matrix_rotate(matrix_model, s * 68.0f, 1.0f, 0.0f, 0.0f);
			matrix_rotate(matrix_model, s * -18.0f, 0.0f, 0.0f, 1.0f);
			matrix_translate(matrix_model, s * 0.38f, s * -0.42f, s * -0.18f);
			// heavy bob while sprinting - feels like running
			matrix_translate(matrix_model, sinf(curTime*9.5f)*0.018f*s, fabsf(sinf(curTime*9.5f*0.7f))*-0.015f*s + cosf(curTime*9.5f)*0.008f*s, sinf(curTime*9.5f*0.5f)*0.012f*s);
			matrix_rotate(matrix_model, sinf(curTime*9.5f)*2.0f*s, 0.0f, 0.0f, 1.0f);
		}
		else if(p->held_item == TOOL_SPADE) {
			matrix_rotate(matrix_model, s * 75.0f, 1.0f, 0.0f, 0.0f);
			matrix_rotate(matrix_model, s * 15.0f, 0.0f, 1.0f, 0.0f);
			matrix_translate(matrix_model, s * 0.22f, s * -0.38f, s * -0.12f);
			matrix_translate(matrix_model, sinf(curTime*10.0f)*0.015f*s, 0, 0);
		}
		else if(p->held_item == TOOL_BLOCK) {
			matrix_rotate(matrix_model, s * 55.0f, 1.0f, 0.0f, 0.0f);
			matrix_rotate(matrix_model, s * -20.0f, 0.0f, 0.0f, 1.0f);
			matrix_translate(matrix_model, s * 0.25f, s * -0.32f, s * -0.08f);
			matrix_translate(matrix_model, sinf(curTime*10.0f)*0.012f*s, cosf(curTime*10.0f)*0.008f*s, 0);
		}
		else {
			matrix_rotate(matrix_model, s * 55.0f, 1.0f, 0.0f, 0.0f);
			matrix_translate(matrix_model, s * 0.20f, s * -0.28f, s * -0.08f);
		}
		float putdown = 1.0f - os_raise_state;
		if(putdown > 0.001f) { matrix_rotate(matrix_model, putdown * -35.0f, 0.0f, 0.0f, 1.0f); matrix_translate(matrix_model, putdown * 0.05f, putdown * -0.12f, putdown * 0.04f); }
		if(os_aim_smooth > 0.001f && p->held_item == TOOL_GUN) { float ads = os_aim_smooth; matrix_translate(matrix_model, -0.045f*ads, 0.013f*ads, 0.045f*ads); }
		if(p->held_item == TOOL_GUN) {
			float timeSinceShot = curTime - p->weapon_last_shot;
			if(timeSinceShot >= 0 && timeSinceShot < 0.40f) {
				float delay = weapon_delay(p->weapon);
				float t = 1.0f - timeSinceShot / delay;
				if(t < 0)
					t = 0;
				if(t > 1)
					t = 1;
				float kick = t * t * (3.0f - 2.0f * t);
				float pitch=0, yaw=0, roll=0, back=0, up=0;
				/* Pick recoil variation once per shot, deterministically from the
				   shot timestamp. Calling rand() here every render frame changed
				   yaw and roll throughout one recoil animation, making the gun and
				   arms visibly vibrate until the animation ended. */
				unsigned int recoil_seed = (unsigned int)(p->weapon_last_shot * 1000000.0F)
					^ ((unsigned int)p->weapon * 0x9E3779B9u);
				recoil_seed ^= recoil_seed >> 16;
				recoil_seed *= 0x7FEB352Du;
				recoil_seed ^= recoil_seed >> 15;
				float rnd = (float)(recoil_seed & 0xFFFFu) / 65535.0F - 0.5F;
				recoil_seed = recoil_seed * 1664525u + 1013904223u;
				float rnd2 = (float)(recoil_seed & 0xFFFFu) / 65535.0F - 0.5F;
				if(p->weapon == WEAPON_RIFLE) { pitch = 12.0f; yaw = rnd*4.0f; roll = rnd2*3.0f; back = 0.22f; up = 0.10f; }
				else if(p->weapon == WEAPON_SMG) { pitch = 6.0f; yaw = rnd*5.0f; roll = rnd2*2.5f; back = 0.10f; up = 0.05f; }
				else { pitch = 18.0f; yaw = rnd*6.0f; roll = rnd2*5.0f; back = 0.32f; up = 0.16f; }
				matrix_rotate(matrix_model, pitch*kick, 1.0f, 0.0f, 0.0f);
				matrix_rotate(matrix_model, yaw*kick, 0.0f, 1.0f, 0.0f);
				matrix_rotate(matrix_model, roll*kick, 0.0f, 0.0f, 1.0f);
				matrix_translate(matrix_model, yaw*kick*0.004f, -up*kick, -back*kick);
				float bounce = sinf(kick*3.14f*2.5f) * 0.35f * (1.0f-kick);
				matrix_translate(matrix_model, 0, bounce*0.015f, bounce*0.025f);
			}
		}
		matrix_translate(matrix_model, f[0] + swayX, f[1] + swayY, 0.1F * player_swing_func(time / 1000.0F) * speed + f[2]);
	}

	if(!(p->held_item == TOOL_SPADE && render_fpv && camera_mode == CAMERAMODE_FPS)) {
		float* angles = player_tool_func(p);
		matrix_rotate(matrix_model, angles[0], 1.0F, 0.0F, 0.0F);
		matrix_rotate(matrix_model, angles[1], 0.0F, 1.0F, 0.0F);
	}
	if(render_arms) {
		if(esp_active) {
			if(obscured || !in_view) {
				glColor3ub(0, 0, 0);
			}
			glDisable(GL_DEPTH_TEST);
		}
		matrix_upload();
		kv6_render(smoke_ext_outfits_part(p->outfit, id, SMOKE_OUTFIT_ARMS,
			&model_zombie_arms, &model_playerarms), player_model_team(p, id));
		if(esp_active) {
			glEnable(GL_DEPTH_TEST);
		}
	}

	matrix_translate(matrix_model, -3.5F * 0.1F + 0.01F, 0.0F, 10 * 0.1F);
	if(p->held_item == TOOL_SPADE && render_fpv && game_time() - p->item_showup >= 0.25F) {
		float* angles = player_tool_func(p);
		float swingPower = sqrtf(angles[0]*angles[0] + angles[1]*angles[1]) / 30.0f;
		if(swingPower > 0.05f) { matrix_translate(matrix_model, sinf(swingPower*3.14f)*0.04f, 0, swingPower*0.03f); matrix_rotate(matrix_model, swingPower*15.0f, 0.0f, 1.0f, 0.0f); }
		matrix_translate(matrix_model, 0.0F, (model_spade.zpiv - model_spade.zsiz) * 0.05F, 0.0F);
		matrix_rotate(matrix_model, angles[0]*1.5f, 1.0F, 0.0F, 0.0F);
		matrix_rotate(matrix_model, angles[1]*1.5f, 0.0F, 1.0F, 0.0F);
		matrix_translate(matrix_model, 0.0F, -(model_spade.zpiv - model_spade.zsiz) * 0.05F, 0.0F);
	}
	} /* !vr_hand_tool */

	matrix_upload();
	if(esp_active && render_fpv) {
		if(obscured || !in_view) {
			glColor3ub(0, 0, 0);
		}
		glDisable(GL_DEPTH_TEST);
	}
	switch(p->held_item) {
		/* The zombie outfits dig with their own tools, whatever the
		   store dressed; the tiers the wire says the local player
		   owns dress the guns in their hands, the stock shape until
		   then. */
		case TOOL_SPADE: {
			struct kv6_t* tool = smoke_ext_outfits_tool(p->outfit, id);
			if(!tool && id == local_player_id)
				tool = smoke_ext_store_dress(3);
			kv6_render(tool ? tool : &model_spade, p->team);
		} break;
		case TOOL_BLOCK:
			model_block.red = p->block.red / 255.0F;
			model_block.green = p->block.green / 255.0F;
			model_block.blue = p->block.blue / 255.0F;
			kv6_render(&model_block, p->team);
			break;
		case TOOL_GUN:
			if(!hide_ads_viewmodel) {
				struct kv6_t* gun_model = NULL;
				switch(p->weapon) {
					case WEAPON_RIFLE: {
						struct kv6_t* dress = id == local_player_id
							? smoke_ext_store_dress(0) : NULL;
						gun_model = dress ? dress : &model_semi;
					} break;
					case WEAPON_SMG: {
						struct kv6_t* dress = id == local_player_id
							? smoke_ext_store_dress(1) : NULL;
						gun_model = dress ? dress : &model_smg;
					} break;
					case WEAPON_SHOTGUN: {
						struct kv6_t* dress = id == local_player_id
							? smoke_ext_store_dress(2) : NULL;
						gun_model = dress ? dress : &model_shotgun;
					} break;
				}
				if(gun_model) {
					kv6_render(gun_model, p->team);
					muzzleflash_render(p, id, gun_model);
				}
			}
			break;
		case TOOL_GRENADE: {
			struct kv6_t* dress = id == local_player_id
				? smoke_ext_store_dress(4) : NULL;
			/* The rocket's own model stands backwards in its kv6:
			   the tail the pak points at the eye, the nose at the
			   world, so the hand turns it about its own up before
			   it draws, and the matrix back again, leaving the
			   flash and the casings their own places */
			if(dress) {
				matrix_rotate(matrix_model, 180.0F, 0.0F, 1.0F, 0.0F);
				kv6_render(dress, p->team);
				matrix_rotate(matrix_model, 180.0F, 0.0F, 1.0F, 0.0F);
			} else {
				kv6_render(&model_grenade, p->team);
			}
		} break;
	}
	if(esp_active && render_fpv) {
		glEnable(GL_DEPTH_TEST);
	}

	vec4 v = {0.1F, 0, -0.3F, 1};
	matrix_vector(matrix_model, v);
	vec4 v2 = {1.1F, 0, -0.3F, 1};
	matrix_vector(matrix_model, v2);

	p->gun_pos.x = v[0];
	p->gun_pos.y = v[1];
	p->gun_pos.z = v[2];

	p->casing_dir.x = v[0] - v2[0];
	p->casing_dir.y = v[1] - v2[1];
	p->casing_dir.z = v[2] - v2[2];

	matrix_pop(matrix_model);
	if(unshadowed_viewmodel)
		kv6_calclight(p->pos.x, p->pos.y, p->pos.z);
	/* A bodyview camera is at that player's eyes; don't put its lamp tip
	   directly in front of the spectator's lens. */
	if(!render_fpv)
		player_render_flashlight_tip(id);
}

int player_clipbox(float x, float y, float z) {
	int sz;

	if(x < 0 || x >= map_size_x || y < 0 || y >= map_size_z)
		return 1;
	else if(z < 0)
		return 0;
	sz = (int)z;
	if(sz == map_size_y - 1)
		sz = map_size_y - 2;
	else if(sz >= map_size_y)
		return 1;
	return !map_isair((int)x, map_size_y - 1 - sz, (int)y);
}

void player_reposition(struct Player* p) {
	p->physics.eye.x = p->pos.x;
	p->physics.eye.y = p->pos.y;
	p->physics.eye.z = p->pos.z;
	float f = p->physics.lastclimb - game_time();
	if(f > -0.25F && !p->input.keys.crouch) {
		p->physics.eye.z += (f + 0.25F) / 0.25F;
		if(&players[local_player_id] == p) {
			last_cy = 63.0F - p->physics.eye.z;
		}
	}
}

void player_coordsystem_adjust1(struct Player* p) {
	float tmp;

	tmp = p->pos.z;
	p->pos.z = 63.0F - p->pos.y;
	p->pos.y = tmp;

	tmp = p->physics.eye.z;
	p->physics.eye.z = 63.0F - p->physics.eye.y;
	p->physics.eye.y = tmp;

	tmp = p->physics.velocity.z;
	p->physics.velocity.z = -p->physics.velocity.y;
	p->physics.velocity.y = tmp;

	tmp = p->orientation.z;
	p->orientation.z = -p->orientation.y;
	p->orientation.y = tmp;
}

void player_coordsystem_adjust2(struct Player* p) {
	float tmp;

	tmp = p->pos.y;
	p->pos.y = 63.0F - p->pos.z;
	p->pos.z = tmp;

	tmp = p->physics.eye.y;
	p->physics.eye.y = 63.0F - p->physics.eye.z;
	p->physics.eye.z = tmp;

	tmp = p->physics.velocity.y;
	p->physics.velocity.y = -p->physics.velocity.z;
	p->physics.velocity.z = tmp;

	tmp = p->orientation.y;
	p->orientation.y = -p->orientation.z;
	p->orientation.z = tmp;
}

void player_boxclipmove(struct Player* p, float fsynctics) {
	float offset, m, f, nx, ny, nz, z;
	long climb = 0;

	f = fsynctics * 32.f;
	nx = f * p->physics.velocity.x + p->pos.x;
	ny = f * p->physics.velocity.y + p->pos.y;

	if(p->input.keys.crouch) {
		offset = 0.45f;
		m = 0.9f;
	} else {
		offset = 0.9f;
		m = 1.35f;
	}

	nz = p->pos.z + offset;

	if(p->physics.velocity.x < 0)
		f = -0.45f;
	else
		f = 0.45f;
	z = m;
	while(z >= -1.36f && !player_clipbox(nx + f, p->pos.y - 0.45f, nz + z)
		  && !player_clipbox(nx + f, p->pos.y + 0.45f, nz + z))
		z -= 0.9f;
	if(z < -1.36f)
		p->pos.x = nx;
	else if(!p->input.keys.crouch && p->orientation.z < 0.5f && !p->input.keys.sprint) {
		z = 0.35f;
		while(z >= -2.36f && !player_clipbox(nx + f, p->pos.y - 0.45f, nz + z)
			  && !player_clipbox(nx + f, p->pos.y + 0.45f, nz + z))
			z -= 0.9f;
		if(z < -2.36f) {
			p->pos.x = nx;
			climb = 1;
		} else
			p->physics.velocity.x = 0;
	} else
		p->physics.velocity.x = 0;

	if(p->physics.velocity.y < 0)
		f = -0.45f;
	else
		f = 0.45f;
	z = m;
	while(z >= -1.36f && !player_clipbox(p->pos.x - 0.45f, ny + f, nz + z)
		  && !player_clipbox(p->pos.x + 0.45f, ny + f, nz + z))
		z -= 0.9f;
	if(z < -1.36f)
		p->pos.y = ny;
	else if(!p->input.keys.crouch && p->orientation.z < 0.5f && !p->input.keys.sprint && !climb) {
		z = 0.35f;
		while(z >= -2.36f && !player_clipbox(p->pos.x - 0.45f, ny + f, nz + z)
			  && !player_clipbox(p->pos.x + 0.45f, ny + f, nz + z))
			z -= 0.9f;
		if(z < -2.36f) {
			p->pos.y = ny;
			climb = 1;
		} else
			p->physics.velocity.y = 0;
	} else if(!climb)
		p->physics.velocity.y = 0;

	if(climb) {
		p->physics.velocity.x *= 0.5f;
		p->physics.velocity.y *= 0.5f;
		p->physics.lastclimb = game_time();
		nz--;
		m = -1.35f;
	} else {
		if(p->physics.velocity.z < 0)
			m = -m;
		nz += p->physics.velocity.z * fsynctics * 32.f;
	}

	p->physics.airborne = 1;

	if(player_clipbox(p->pos.x - 0.45f, p->pos.y - 0.45f, nz + m)
	   || player_clipbox(p->pos.x - 0.45f, p->pos.y + 0.45f, nz + m)
	   || player_clipbox(p->pos.x + 0.45f, p->pos.y - 0.45f, nz + m)
	   || player_clipbox(p->pos.x + 0.45f, p->pos.y + 0.45f, nz + m)) {
		if(p->physics.velocity.z >= 0) {
			p->physics.wade = p->pos.z > 61;
			p->physics.airborne = 0;
		}
		p->physics.velocity.z = 0;
	} else
		p->pos.z = nz - offset;

	player_reposition(p);
}

int player_move(struct Player* p, float fsynctics, int id) {
	if(!p->alive) {
		p->physics.velocity.y -= fsynctics;
		AABB dead_bb = {0};
		aabb_set_size(&dead_bb, 0.7F, 0.15F, 0.7F);
		aabb_set_center(&dead_bb, p->pos.x + p->physics.velocity.x * fsynctics * 32.0F,
						p->pos.y + p->physics.velocity.y * fsynctics * 32.0F,
						p->pos.z + p->physics.velocity.z * fsynctics * 32.0F);
		if(!aabb_intersection_terrain(&dead_bb, 0)) {
			p->pos.x += p->physics.velocity.x * fsynctics * 32.0F;
			p->pos.y += p->physics.velocity.y * fsynctics * 32.0F;
			p->pos.z += p->physics.velocity.z * fsynctics * 32.0F;
		} else {
			p->physics.velocity.x *= 0.36F;
			p->physics.velocity.y *= -0.36F;
			p->physics.velocity.z *= 0.36F;
		}
		return 0;
	}

	int local = (id == local_player_id && camera_mode == CAMERAMODE_FPS);

	player_coordsystem_adjust1(p);
	float f, f2;

	// move player and perform simple physics (gravity, momentum, friction)
	if(p->physics.jump) {
		if(settings.player_stats && id == local_player_id) {
			player_stats_jumps++;
		}
		sound_create(local ? SOUND_LOCAL : SOUND_WORLD, p->physics.wade ? &sound_jump_water : &sound_jump, p->pos.x,
					 63.0F - p->pos.z, p->pos.y);
		p->physics.jump = 0;
		p->physics.velocity.z = -0.36f;
	}

	f = fsynctics; // player acceleration scalar
	if(p->physics.airborne)
		f *= 0.1f;
	else if(p->input.keys.crouch)
		f *= 0.3f;
	else if((p->input.buttons.rmb && p->held_item == TOOL_GUN) || p->input.keys.sneak)
		f *= 0.5f;
	else if(p->input.keys.sprint)
		f *= 1.3f;

	if((p->input.keys.up || p->input.keys.down) && (p->input.keys.left || p->input.keys.right))
		f *= SQRT; // if strafe + forward/backwards then limit diagonal velocity

	/* Do not normalize the view vector for idle players.  Most connected
	   players are stationary at any given tick, and this sqrt/divide pair
	   used to run for every one of them regardless of input. */
	if(p->input.keys.up || p->input.keys.down || p->input.keys.left || p->input.keys.right) {
		float len = sqrtf(p->orientation.x * p->orientation.x + p->orientation.y * p->orientation.y);
		/* A malformed/early packet can contain a zero horizontal orientation;
		   retain the old no-movement result instead of producing NaNs. */
		if(len > 0.000001F) {
			float sx = -p->orientation.y / len;
			float sy = p->orientation.x / len;

			if(p->input.keys.up) {
				p->physics.velocity.x += p->orientation.x * f;
				p->physics.velocity.y += p->orientation.y * f;
			} else if(p->input.keys.down) {
				p->physics.velocity.x -= p->orientation.x * f;
				p->physics.velocity.y -= p->orientation.y * f;
			}
			if(p->input.keys.left) {
				p->physics.velocity.x -= sx * f;
				p->physics.velocity.y -= sy * f;
			} else if(p->input.keys.right) {
				p->physics.velocity.x += sx * f;
				p->physics.velocity.y += sy * f;
			}
		}
	}

	f = fsynctics + 1;
	p->physics.velocity.z += fsynctics;
	p->physics.velocity.z /= f; // air friction
	if(p->physics.wade)
		f = fsynctics * 6.0F + 1; // water friction
	else if(!p->physics.airborne)
		f = fsynctics * 4.0F + 1; // ground friction
	p->physics.velocity.x /= f;
	p->physics.velocity.y /= f;
	f2 = p->physics.velocity.z;
	player_boxclipmove(p, fsynctics);
	// hit ground... check if hurt

	int ret = 0;

	if(fabsf(p->physics.velocity.z) < 0.0001F && (f2 > FALL_SLOW_DOWN)) {
		// slow down on landing
		p->physics.velocity.x *= 0.5F;
		p->physics.velocity.y *= 0.5F;

		// view-only landing dip, scaled by fall speed (local player only)
		if(local && settings.land_dip)
			cameracontroller_land_dip(fminf((f2 - FALL_SLOW_DOWN) * 0.65F, 0.34F));

		// return fall damage
		if(f2 > FALL_DAMAGE_VELOCITY) {
			f2 -= FALL_DAMAGE_VELOCITY;
			ret = f2 * f2 * FALL_DAMAGE_SCALAR;
			sound_create(local ? SOUND_LOCAL : SOUND_WORLD, &sound_hurt_fall, p->pos.x, 63.0F - p->pos.z, p->pos.y);
		} else {
			sound_create(local ? SOUND_LOCAL : SOUND_WORLD, p->physics.wade ? &sound_land_water : &sound_land, p->pos.x,
						 63.0F - p->pos.z, p->pos.y);
			ret = -1;
		}
	}

	player_coordsystem_adjust2(p);

	if(p->input.keys.up || p->input.keys.down || p->input.keys.left || p->input.keys.right) {
		/* One clock sample is enough for both footstep timers. Besides being
		   cheaper, this keeps the two decisions consistent within a tick. */
		float now = game_time();
		float footstep_period = p->input.keys.sprint ? (0.5F / 1.3F) : 0.5F;
		if(now - p->sound.feet_started > footstep_period
		   && (!p->input.keys.crouch && !p->input.keys.sneak) && !p->physics.airborne
		   && p->physics.velocity.x * p->physics.velocity.x + p->physics.velocity.z * p->physics.velocity.z
		           > 0.125F * 0.125F) {
			struct Sound_wav* footstep = (struct Sound_wav*[]) {
				&sound_footstep1, &sound_footstep2, &sound_footstep3, &sound_footstep4,
				&sound_wade1,	  &sound_wade2,		&sound_wade3,	&sound_wade4,
			}[(rand() % 4) + (p->physics.wade ? 4 : 0)];

			if(local) {
				sound_create(SOUND_LOCAL, footstep, p->pos.x, p->pos.y, p->pos.z);
			} else if(!aimtrainer_active()) {
				/* Aim-trainer bots must stay completely silent while moving. */
				sound_create_sticky(footstep, p, id);
			}

			p->sound.feet_started = now;
		}
		if(now - p->sound.feet_started_cycle > footstep_period) {
			p->sound.feet_started_cycle = now;
			p->sound.feet_cylce = !p->sound.feet_cylce;
		}
	}

	return ret;
}

int player_uncrouch(struct Player* p) {
	player_coordsystem_adjust1(p);
	float x1 = p->pos.x + 0.45F;
	float x2 = p->pos.x - 0.45F;
	float y1 = p->pos.y + 0.45F;
	float y2 = p->pos.y - 0.45F;
	float z1 = p->pos.z + 2.25F;
	float z2 = p->pos.z - 1.35F;

	// first check if player can lower feet (in midair)
	if(p->physics.airborne
	   && !(player_clipbox(x1, y1, z1) || player_clipbox(x1, y2, z1) || player_clipbox(x2, y1, z1)
			|| player_clipbox(x2, y2, z1))) {
		player_coordsystem_adjust2(p);
		return 1;
		// then check if they can raise their head
	} else if(!(player_clipbox(x1, y1, z2) || player_clipbox(x1, y2, z2) || player_clipbox(x2, y1, z2)
				|| player_clipbox(x2, y2, z2))) {
		p->pos.z -= 0.9F;
		p->physics.eye.z -= 0.9F;
		if(&players[local_player_id] == p) {
			last_cy += 0.9F;
		}
		player_coordsystem_adjust2(p);
		return 1;
	}
	player_coordsystem_adjust2(p);
	return 0;
}
