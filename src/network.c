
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

#include <enet/enet.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <stdint.h>
#include <limits.h>
#include <errno.h>

#include "libdeflate.h"
#include "texture.h"
#include "common.h"
#include "sound.h"
#include "weapon.h"
#include "grenade.h"
#include "camera.h"
#include "cameracontroller.h"
#include "file.h"
#include "hud.h"
#include "map.h"
#include "player.h"
#include "charset.h"
#include "network.h"
#include "teamplay.h"
#include "flashlight_ext.h"
#include "flashlight_glare.h"
#include "edit_mode.h"
#include "duststorm.h"
#include "snowstorm.h"
#include "vr_presence_ext.h"
#include "pie_menu_ext.h"
#include "particle.h"
#include "texture.h"
#include "chunk.h"
#include "skins.h"
#include "config.h"
#include "demo.h"
#include "window.h"
#include "bloodmarks.h"
#include "damagenumbers.h"
#include "client_key.h"
#include "daytime_weather.h"
#include "killfeed.h"
#include "damagefx.h"
#include "lighting.h"
#include "glowing_blocks.h"
#include "smoke_ext.h"
#include "smoke_ext_intro.h"
#ifdef KS_LOCAL_SERVER
#include <ngnet/transport.h>
#include <ngnet/p2p.h>
#endif

#include "netfloat.h"
#include "ngmap.h"

/* A map transfer is bounded on both sides. The compressed stream of a
   512x512x64 VXL map is a couple of megabytes and the decompressed form
   is well under 64 MiB, so these ceilings leave every real map alone
   while stopping a hostile server from making the client hold gigabytes
   or terminate the process outright. */
#define NETWORK_MAP_MAX_COMPRESSED (64u * 1024u * 1024u)
#define NETWORK_MAP_MAX_DECOMPRESSED (128u * 1024u * 1024u)

void (*packets[256])(void* data, int len) = {NULL};

int network_connected = 0;
int network_protocol_version = VERSION_075;
int network_logged_in = 0;
int network_map_transfer = 0;
int network_map_transfer_end = 0;
int network_map_cached = 0;
int network_received_packets = 0;

char network_current_ip[64] = {0};
int  network_current_port = 0;

float network_pos_update = 0.0F;
struct Position network_pos_last;
float network_orient_update = 0.0F;
struct Orientation network_orient_last;
unsigned char network_keys_last = 0;
unsigned char network_buttons_last = 0;
unsigned char network_tool_last = 255;

void* compressed_chunk_data;
int compressed_chunk_data_size;
int compressed_chunk_data_offset = 0;
int compressed_chunk_data_estimate = 0;

struct network_stat network_stats[40];
float network_stats_last = 0.0F;

ENetHost* client;
ENetPeer* peer;

#define NETWORK_CUSTOM_REASON_MAX 252
char network_custom_reason[NETWORK_CUSTOM_REASON_MAX + 1];

void network_init_host(void) {
        if(client) enet_host_destroy(client);
        client = NULL;
        peer = NULL;
        client = enet_host_create(NULL, 1, 1, 0, 0);
        if(client) enet_host_compress_with_range_coder(client);
        else log_error("Unable to create ENet host");
}

static inline char team_color_char(int team) {
        switch(team) {
                case TEAM_1: return '\1'; break;
                case TEAM_2: return '\2'; break;
                case TEAM_SPECTATOR: return '\3'; break;
                default: return '\6'; break;
        }
} 

const char* network_reason_disconnect(int code) {
        if(*network_custom_reason)
                return network_custom_reason;
        switch(code) {
                case 1: return "Banned";
                case 2: return "Connection limit";
                case 3: return "Wrong protocol";
                case 4: return "Server full";
                case 5: return "Server shutdown";
                case 10: return "Kicked";
                case 20: return "Invalid name";
                default: return "Unknown";
        }
}

static void printJoinMsg(int team, char* name) {
        /* Default labels when StateData hasn't populated team names yet (some
           pyspades configs send empty team names, others arrive with the
           join packet ahead of the state packet on weird networks). Without
           the fallback, the format string collapses "%c%s\6 team" into
           "<color>\6 team" and the user sees "joined the   team" with two
           spaces and no name in between - which is the actual bug report. */
        char* t;
        switch(team) {
                case TEAM_1:
                        t = (gamestate.team_1.name[0] != 0) ? gamestate.team_1.name : "Blue";
                        break;
                case TEAM_2:
                        t = (gamestate.team_2.name[0] != 0) ? gamestate.team_2.name : "Green";
                        break;
                default:
                case TEAM_SPECTATOR: t = "Spectator"; break;
        }
        /* Buffer was previously 64 - tight against 16-char names + 10-char
           team names + the format scaffolding. Bumped to 128 so we don't
           silently truncate the closing "\6 team" off the end. */
        char s[128];
        char team_color = team_color_char(team);
        snprintf(s, sizeof(s), "%c%s\6 joined the %c%s\6 team",
                         team_color, name, team_color, t);
        chat_add(0, hud_accent_color(), s);
}

void read_PacketMapChunk(void* data, int len) {
        if(demo_is_seeking() || len <= 0 || !network_map_transfer) return;

        /* Map chunks arrive in network-sized pieces, but the old allocator
           grew by exactly 1 MiB. A chunk larger than the remaining capacity
           could still overflow it, and large maps caused many realloc/copy
           operations. Grow geometrically, while ensuring one unusually large
           packet is always covered in a single allocation. */
        size_t required = (size_t)compressed_chunk_data_offset + (size_t)len;
        if(required > (size_t)compressed_chunk_data_size) {
                if(required > NETWORK_MAP_MAX_COMPRESSED) {
                        log_error("Compressed map is too large: %zu bytes", required);
                        network_map_transfer = 0;
                        network_map_transfer_end = 0;
                        return;
                }
                size_t capacity = compressed_chunk_data_size > 0
                        ? (size_t)compressed_chunk_data_size : 1024u * 1024u;
                while(capacity < required) {
                        size_t next = capacity * 2;
                        if(next < capacity) { /* size_t overflow guard */
                                capacity = required;
                                break;
                        }
                        capacity = next;
                }
                if(capacity > NETWORK_MAP_MAX_COMPRESSED) {
                        capacity = NETWORK_MAP_MAX_COMPRESSED;
                }
                void* grown = realloc(compressed_chunk_data, capacity);
                if(!grown) {
                        /* A failed allocation is not fatal: the transfer is
                           dropped and the session carries on with the map it
                           already has. */
                        log_error("Could not allocate %zu bytes for the map transfer", capacity);
                        network_map_transfer = 0;
                        network_map_transfer_end = 0;
                        return;
                }
                compressed_chunk_data = grown;
                compressed_chunk_data_size = (int)capacity;
        }

        memcpy((unsigned char*)compressed_chunk_data + compressed_chunk_data_offset, data, (size_t)len);
        compressed_chunk_data_offset += len;
}

/* Loads a received map that is an ngmap (deps/ngmap): the same terrain as a VXL
   in fewer bytes. It is turned back into VXL, so the rest (the demo's snapshot,
   the map itself) works as for a deflated one. */
static void network_map_load_ngmap(const void* data, size_t size) {
        uint8_t* vxl = NULL;
        size_t vxl_size = 0;
        int width, height, depth;
        int err = ngmap_decode(data, size, &vxl, &vxl_size, &width, &height, &depth);
        if(err != NGMAP_OK) {
                log_warn("Map decompression failed: %s", ngmap_strerror(err));
                return;
        }
        if(width != 512 || height != 512 || depth != 64) {
                log_error("Unsupported map size: %ix%ix%i", width, height, depth);
        } else {
                log_debug("Map decompressed: %zu bytes", vxl_size);
                demo_playback_save_initial_map(vxl, vxl_size);
                if(!demo_is_seeking()) {
                        if(map_vxl_load(vxl, vxl_size))
                                chunk_rebuild_all();
                        else
                                log_error("The map the server sent could not be loaded");
                }
        }
        free(vxl);
}

void read_PacketChatMessage(void* data, int len) {
        const size_t header = offsetof(struct PacketChatMessage, message);
        if(!data || len < 0 || (size_t)len < header)
                return;
        struct PacketChatMessage* p = (struct PacketChatMessage*)data;
        size_t body_len = (size_t)len - header;
        if(body_len > sizeof(p->message)) body_len = sizeof(p->message);

        /* UTF-8 Chat: a body behind 0xff is UTF-8, everything else is Code
           Page 437. Decode once before popups, kick reasons and chat all use
           the same string. */
        const unsigned char* raw = (const unsigned char*)p->message;
        size_t raw_len = body_len;
        char body[3 * sizeof(p->message) + 1];
        if(raw_len && raw[0] == CHARSET_UTF8_PREFIX) {
                raw++;
                raw_len--;
                if(raw_len > sizeof(body) - 1) raw_len = sizeof(body) - 1;
                memcpy(body, raw, raw_len);
                body[raw_len] = 0;
        } else {
                charset_cp437_to_utf8(body, sizeof body, raw, raw_len);
        }

        char n[32] = {0};
        char m[256] = {0};
        switch(p->chat_type) {
                case CHAT_ERROR: sound_create(SOUND_LOCAL, &sound_beep2, 0.0F, 0.0F, 0.0F);
                case CHAT_BIG: chat_showpopup(body, 5.0F, rgb(255, 0, 0)); return;
                case CHAT_INFO: chat_showpopup(body, 5.0F, rgb(255, 255, 255)); return;
                case CHAT_WARNING:
                        sound_create(SOUND_LOCAL, &sound_beep1, 0.0F, 0.0F, 0.0F);
                        chat_showpopup(body, 5.0F, rgb(255, 255, 0));
                        return;
                case CHAT_SYSTEM:
                        if(p->player_id == PLAYER_ID_SERVER) {
                                /* KickReason carries the human-readable
                                   disconnect reason as a system chat from the
                                   server pseudo-player. It is already decoded
                                   from UTF-8/CP437 above. */
                                size_t reason_len = strlen(body);
                                if(reason_len > NETWORK_CUSTOM_REASON_MAX)
                                        reason_len = NETWORK_CUSTOM_REASON_MAX;
                                memcpy(network_custom_reason, body, reason_len);
                                network_custom_reason[reason_len] = 0;
                        }
                        m[0] = 0;
                        break;
                case CHAT_ALL:
                case CHAT_TEAM:
                        if(p->player_id < PLAYERS_MAX && players[p->player_id].connected) {
                                strncpy(n, players[p->player_id].name, sizeof(n) - 1);
                                n[sizeof(n) - 1] = 0;

                                char color = team_color_char(players[p->player_id].team);

                                if(p->chat_type == CHAT_ALL) {
                                        snprintf(m, sizeof(m), "[Global] %c%s\6: ", color, n);
                                } else {
                                        snprintf(m, sizeof(m), "%c%s\6: ", color, n);
                                }
                        } else {
                                m[0] = 0;
                        }
                        break;
                default: return;
        }

        size_t room = sizeof(m) - 1 - strlen(m);
        strncat(m, body, room);

        unsigned int color;
        switch(p->chat_type) {
                case CHAT_ALL:
                case CHAT_TEAM:
                        switch(players[p->player_id].connected ? players[p->player_id].team : players[local_player_id].team) {
                                case TEAM_1: color = rgb(gamestate.team_1.red, gamestate.team_1.green, gamestate.team_1.blue); break;
                                case TEAM_2: color = rgb(gamestate.team_2.red, gamestate.team_2.green, gamestate.team_2.blue); break;
                                case TEAM_SPECTATOR: color = rgb(255, 255, 255); break;
                                default: color = rgb(0, 0, 0); break;
                        }
                        break;
                default: color = 0xFFFFFF; break;
        }

        chat_add(0, color, m);
}

/* Damage Markers (aosprotocol extension 0x20, packet 0x60): the server sends
   the player who dealt the damage the amount it applied, one packet per hit.
   The length picks the width of the amount; anything else is dropped. */
void read_PacketDamageMarker(void* data, int len) {
        if(!data || len < 2)
                return;
        const unsigned char* packet = (const unsigned char*)data;
        int amount;
        switch(len) {
                case 2: /* UByte */
                        amount = packet[1];
                        break;
                case 3: /* LE Short, signed: a negative value is a heal */
                        amount = (int)(int16_t)(uint16_t)(packet[1] | (packet[2] << 8));
                        break;
                case 5: /* LE Int, signed */
                        amount = (int)(int32_t)((uint32_t)packet[1] | ((uint32_t)packet[2] << 8)
                                                | ((uint32_t)packet[3] << 16) | ((uint32_t)packet[4] << 24));
                        break;
                default:
                        log_warn("Ignoring a Damage Markers packet of length %d", len + 1);
                        return;
        }
        damagenumbers_add_server(packet[0], amount);
}

void read_PacketBlockAction(void* data, int len) {
        if(len < (int)sizeof(struct PacketBlockAction)) {
                log_warn("Short PacketBlockAction: %d < %zu", len, sizeof(struct PacketBlockAction));
                return;
        }
        struct PacketBlockAction* p = (struct PacketBlockAction*)data;
        /* Bound coordinates before neighbor arithmetic and map access. */
        if(p->x < 0 || p->x >= map_size_x || p->y < 0 || p->y >= map_size_z ||
           p->z < 0 || p->z >= map_size_y) return;
        switch(p->action_type) {
                case ACTION_DESTROY: {
                        int gy = 63 - (int)p->z;
                        bool editing = edit_mode_player(p->player_id);
                        if(gy >= (editing ? 1 : 2) && gy < map_size_y) {
                                int col = map_get(p->x, gy, p->y);
                                map_set(p->x, gy, p->y, 0xFFFFFFFF);
                                if(!edit_mode_any()) map_update_physics(p->x, gy, p->y);
                                if(!demo_mute_effects()) particle_create_block(col, p->x + 0.5F, gy + 0.5F, p->y + 0.5F, 2.5F, 1.0F, 8, 0.1F, 0.25F);
                        }
                        break;
                }
                case ACTION_GRENADE:
                        {
                                int gy = 63 - (int)p->z;
                                for(int y = gy - 1; y <= gy + 1; y++) {
                                        if(y < 2 || y >= map_size_y) continue;
                                        for(int z = (int)p->y - 1; z <= (int)p->y + 1; z++) {
                                                if(z < 0 || z >= map_size_z) continue;
                                                for(int x = (int)p->x - 1; x <= (int)p->x + 1; x++) {
                                                        if(x < 0 || x >= map_size_x) continue;
                                                        map_set(x, y, z, 0xFFFFFFFF);
                                                        if(!edit_mode_any()) map_update_physics(x, y, z);
                                                }
                                        }
                                }
                        }
                        break;
                case ACTION_SPADE:
                        {
                                int gy = 63 - (int)p->z;
                                int min_y = edit_mode_player(p->player_id) ? 1 : 2;
                                for(int d = -1; d <= 1; d++) {
                                        int yy = gy + d;
                                        if(yy < min_y || yy >= map_size_y) continue;
                                        int col = map_get(p->x, yy, p->y);
                                        map_set(p->x, yy, p->y, 0xFFFFFFFF);
                                        if(!edit_mode_any()) map_update_physics(p->x, yy, p->y);
                                        if(d == 0 && !demo_mute_effects())
                                                particle_create_block(col, p->x + 0.5F, yy + 0.5F, p->y + 0.5F, 2.5F, 1.0F, 8, 0.1F, 0.25F);
                                }
                        }
                        break;
                case ACTION_BUILD:
                        if(p->player_id < PLAYERS_MAX) {
                                int gy = 63 - (int)p->z;
                                bool editing = edit_mode_player(p->player_id);
                                if(gy < (editing ? 1 : 2) || gy >= map_size_y) break;
                                if(settings.player_stats && p->player_id == local_player_id) {
                                        player_stats_blocks_placed++;
                                }
                                bool play_sound = map_isair(p->x, gy, p->y);
                                uint32_t color = players[p->player_id].block.red
                                        | (players[p->player_id].block.green << 8)
                                        | (players[p->player_id].block.blue << 16);

                                map_set(p->x, gy, p->y, color);
                                if(p->player_id == local_player_id)
                                        glowing_blocks_confirm_local_build(p->x, gy, p->y);

                                if(play_sound)
                                        if(!demo_mute_effects()) sound_create(SOUND_WORLD, &sound_build, p->x + 0.5F, gy + 0.5F, p->y + 0.5F);
                        }
                        break;
        }
}

void read_PacketBlockLine(void* data, int len) {
        if(len < (int)sizeof(struct PacketBlockLine)) {
                log_warn("Short PacketBlockLine: %d < %zu", len, sizeof(struct PacketBlockLine));
                return;
        }
        struct PacketBlockLine* p = (struct PacketBlockLine*)data;
        if(p->sx < 0 || p->sx >= map_size_x || p->ex < 0 || p->ex >= map_size_x ||
           p->sy < 0 || p->sy >= map_size_z || p->ey < 0 || p->ey >= map_size_z ||
           p->sz < 0 || p->sz >= map_size_y || p->ez < 0 || p->ez >= map_size_y) return;
        if(p->player_id >= PLAYERS_MAX) {
                return;
        }
        bool editing = edit_mode_player(p->player_id);
        uint32_t color = players[p->player_id].block.red
                | (players[p->player_id].block.green << 8)
                | (players[p->player_id].block.blue << 16);
        if(p->sx == p->ex && p->sy == p->ey && p->sz == p->ez) {
                int yy = 63 - (int)p->sz;
                if(yy >= (editing ? 1 : 2) && yy < map_size_y) {
                        if(settings.player_stats && p->player_id == local_player_id)
                                player_stats_blocks_placed++;
                        map_set(p->sx, yy, p->sy, color);
                        if(p->player_id == local_player_id)
                                glowing_blocks_confirm_local_build(p->sx, yy, p->sy);
                }
        } else {
                /* Edit Mode Block Lines may be any length; the full map line
                   has at most 512 steps, well below the buffer. */
                struct Point blocks[1200];
                int blen = map_cube_line_full(p->sx, p->sy, p->sz, p->ex, p->ey, p->ez, blocks);
                if(settings.player_stats && p->player_id == local_player_id)
                        player_stats_blocks_placed += blen;
                while(blen > 0) {
                        int x = blocks[blen - 1].x;
                        int y = 63 - blocks[blen - 1].z;
                        int z = blocks[blen - 1].y;
                        if(y >= (editing ? 1 : 2) && y < map_size_y && map_isair(x, y, z)) {
                                map_set(x, y, z, color);
                                if(p->player_id == local_player_id)
                                        glowing_blocks_confirm_local_build(x, y, z);
                        }
                        blen--;
                }
        }
        if(!demo_mute_effects()) sound_create(SOUND_WORLD, &sound_build, (p->sx + p->ex) * 0.5F + 0.5F, (63 - p->sz + 63 - p->ez) * 0.5F + 0.5F,
                                 (p->sy + p->ey) * 0.5F + 0.5F);
}

void read_PacketStateData(void* data, int len) {
        /* PacketStateData has a variable on-wire size: it ends with a union
           that is sizeof(GM_CTF)=52 bytes for CTF servers or sizeof(GM_TC)=209
           bytes for TC servers (with #pragma pack(1) from network.h). The C
           struct always pads the union to the larger member (209), so
           sizeof(struct PacketStateData)=240 — but a CTF server only sends
           ~83 bytes. A naive "len < sizeof(struct)" check would reject every
           CTF server and leave the client stuck on the loading screen with
           random sounds playing.

           Validate against the *header* size (everything before the gamemode
           union) first, then re-validate against the gamemode-specific size
           once we know which one it is. */
        const size_t header_size = offsetof(struct PacketStateData, gamemode_data);
        if(len < (int)header_size) {
                log_warn("Short PacketStateData: %d < %zu (header)", len, header_size);
                return;
        }
        struct PacketStateData* p = (struct PacketStateData*)data;

        /* Now peek at p->gamemode to determine the expected full size. */
        size_t expected_size;
        switch(p->gamemode) {
                case GAMEMODE_CTF: expected_size = header_size + sizeof(struct GM_CTF); break;
                case GAMEMODE_TC:
                        /* Territory Count, then only that many territories:
                           a server with fewer than 16 (Expedition's capture
                           bar has none) sends a shorter packet. */
                        if(len < (int)header_size + 1) {
                                log_warn("Short PacketStateData for gamemode %d: %d", p->gamemode, len);
                                return;
                        }
                        if(p->gamemode_data.tc.territory_count
                           > sizeof(p->gamemode_data.tc.territory) / sizeof(p->gamemode_data.tc.territory[0])) {
                                log_warn("PacketStateData: invalid territory count %u",
                                         p->gamemode_data.tc.territory_count);
                                return;
                        }
                        expected_size = header_size + 1
                                + p->gamemode_data.tc.territory_count * sizeof(p->gamemode_data.tc.territory[0]);
                        break;
                default:
                        log_warn("PacketStateData: unknown gamemode %d", p->gamemode);
                        return;
        }
        if((size_t)len < expected_size) {
                log_warn("Short PacketStateData for gamemode %d: %d < %zu",
                                 p->gamemode, len, expected_size);
                return;
        }

        if(!demo_is_playing() && p->player_id >= PLAYER_COUNT_MAX) {
                log_warn("PacketStateData: invalid local player id %u", p->player_id);
                return;
        }
        if(p->gamemode == GAMEMODE_TC && p->gamemode_data.tc.territory_count >
           sizeof(p->gamemode_data.tc.territory) / sizeof(p->gamemode_data.tc.territory[0])) {
                log_warn("PacketStateData: invalid territory count %u", p->gamemode_data.tc.territory_count);
                return;
        }

        memcpy(gamestate.team_1.name, p->team_1_name, sizeof(p->team_1_name));
        gamestate.team_1.name[sizeof(p->team_1_name)] = 0;

        gamestate.team_1.red = p->team_1_red;
        gamestate.team_1.green = p->team_1_green;
        gamestate.team_1.blue = p->team_1_blue;

        memcpy(gamestate.team_2.name, p->team_2_name, sizeof(p->team_2_name));
        gamestate.team_2.name[sizeof(p->team_2_name)] = 0;

        gamestate.team_2.red = p->team_2_red;
        gamestate.team_2.green = p->team_2_green;
        gamestate.team_2.blue = p->team_2_blue;

        gamestate.gamemode_type = p->gamemode;

        /* Unknown modes were rejected before copying any team/fog/state fields. */
        switch(p->gamemode) {
                case GAMEMODE_CTF: memcpy(&gamestate.gamemode, &p->gamemode_data, sizeof(struct GM_CTF)); break;
                case GAMEMODE_TC:
                        /* Only the bytes that came: the rest of the territories stay empty. */
                        memset(&gamestate.gamemode, 0, sizeof(struct GM_TC));
                        memcpy(&gamestate.gamemode, &p->gamemode_data, expected_size - header_size);
                        break;
                default: return; /* Guarded by the validation above. */
        }

        if(!demo_mute_effects())
                sound_create(SOUND_LOCAL, &sound_intro, 0.0F, 0.0F, 0.0F);

        fog_color[0] = p->fog_red / 255.0F;
        fog_color[1] = p->fog_green / 255.0F;
        fog_color[2] = p->fog_blue / 255.0F;

        damagefx_reset();

        if(demo_is_playing()) {
                if(!demo_is_seeking()) {
                        local_player_id = PLAYERS_MAX - 1;
                        player_reset(&players[local_player_id]);
                        players[local_player_id].connected = 0;
                        players[local_player_id].alive = 0;
                        players[local_player_id].team = TEAM_SPECTATOR;
                        local_player_health = 100;
                        local_player_blocks = 50;
                        local_player_grenades = 3;
                        weapon_set(false);
                        camera_mode = CAMERAMODE_SPECTATOR;
                        screen_current = SCREEN_NONE;
                        cameracontroller_reset_spectator_velocity();
                }
        } else {
                local_player_id = p->player_id;
                local_player_health = 100;
                local_player_blocks = 50;
                local_player_grenades = 3;
                weapon_set(false);

                players[local_player_id].block.red = 111;
                players[local_player_id].block.green = 111;
                players[local_player_id].block.blue = 111;

                camera_mode = CAMERAMODE_SELECTION;
                screen_current = SCREEN_TEAM_SELECT;
        }
        network_map_transfer_end = 1;
        chat_popup_duration = 0;

        log_info("map data was %i bytes", compressed_chunk_data_offset);
        if(!network_map_cached && compressed_chunk_data && compressed_chunk_data_offset > 0
           && ngmap_version(compressed_chunk_data, compressed_chunk_data_offset) == NGMAP_VERSION_ZSTD) {
                network_map_load_ngmap(compressed_chunk_data, compressed_chunk_data_offset);
        } else if(!network_map_cached && compressed_chunk_data && compressed_chunk_data_offset > 0) {
                size_t avail_size = 1024 * 1024;
                void* decompressed = malloc(avail_size);
                if(!decompressed) {
                        log_error("Unable to allocate the map decompression buffer");
                } else {
                size_t decompressed_size = 0;
                struct libdeflate_decompressor* d = libdeflate_alloc_decompressor();
                if(!d) log_error("Unable to allocate map decompressor");
                while(d) {
                        int r = libdeflate_zlib_decompress(d, compressed_chunk_data, compressed_chunk_data_offset, decompressed,
                                                                                           avail_size, &decompressed_size);
                        // switch not fancy enough here, breaking out of the loop is not aesthetic
                        if(r == LIBDEFLATE_INSUFFICIENT_SPACE) {
                                if(avail_size >= NETWORK_MAP_MAX_DECOMPRESSED) {
                                        log_error("Decompressed map exceeds supported size");
                                        break;
                                }
                                size_t next = avail_size * 2;
                                if(next > NETWORK_MAP_MAX_DECOMPRESSED)
                                        next = NETWORK_MAP_MAX_DECOMPRESSED;
                                void* grown = realloc(decompressed, next);
                                if(!grown) {
                                        log_error("Unable to grow the map decompression buffer");
                                        break;
                                }
                                decompressed = grown;
                                avail_size = next;
                                continue;
                        }
                        if(r == LIBDEFLATE_SUCCESS) {
                                log_debug("Map decompressed: %zu bytes", decompressed_size);
                                demo_playback_save_initial_map(decompressed, decompressed_size);
                                if(!demo_is_seeking() && map_vxl_load(decompressed, decompressed_size)) {
                                        chunk_rebuild_all();
                                } else if(!demo_is_seeking()) {
                                        log_error("The map the server sent could not be loaded");
                                }
                                break;
                        }
                        log_warn("Map decompression failed: r=%i", r);
                        break;
                }
                free(decompressed);
                libdeflate_free_decompressor(d);
                }
        }
        compressed_chunk_data_offset = 0;
        skins_apply_all(0);
        /* Demo timestamps advance during the half-second loading-screen delay.
           Apply marks queued before StateData now so they age from the correct
           point in the recording, rather than starting their timer late. */
        if(demo_is_playing() && !demo_is_seeking()) teamplay_apply_pending();
}
void read_PacketFogColor(void* data, int len) {
        if(len < (int)sizeof(struct PacketFogColor)) {
                log_warn("Short PacketFogColor: %d < %zu", len, sizeof(struct PacketFogColor));
                return;
        }
        struct PacketFogColor* p = (struct PacketFogColor*)data;
        fog_color[0] = p->red / 255.0F;
        fog_color[1] = p->green / 255.0F;
        fog_color[2] = p->blue / 255.0F;
}

void read_PacketExistingPlayer(void* data, int len) {
        /* PacketExistingPlayer has a variable on-wire size: the trailing
           name[17] field is sent as a null-terminated string, so a 5-char
           name produces a 17-byte packet (11-byte header + 6 bytes name)
           instead of the full sizeof(struct)=28. The client itself sends
           this packet variable-length (see hud.c), and pyspades servers
           echo it back the same way. A naive "len < sizeof(struct)" check
           would reject every short-name response and prevent team join. */
        const size_t header_size = offsetof(struct PacketExistingPlayer, name);
        if(len < (int)header_size + 1) {
                log_warn("Short PacketExistingPlayer: %d < %zu", len, header_size + 1);
                return;
        }
        struct PacketExistingPlayer* p = (struct PacketExistingPlayer*)data;
        if(p->weapon > WEAPON_SHOTGUN || p->held_item > TOOL_GRENADE) return;
        /* Cap the name at the bytes actually received and force null-term
           so the strcpy below cannot read past the packet buffer. */
        size_t name_bytes = (size_t)len - header_size;
        if(name_bytes > sizeof(p->name)) name_bytes = sizeof(p->name);
        ((char*)p->name)[name_bytes - 1] = 0;
        if(p->player_id < PLAYER_COUNT_MAX) {
                edit_mode_clear_player(p->player_id);
                if(!players[p->player_id].connected)
                        printJoinMsg(p->team, p->name);
                if(players[p->player_id].connected && players[p->player_id].alive)
                        player_save_corpse(p->player_id);
                flashlight_ext_reset_player(p->player_id, false);
                vr_presence_ext_reset_player(p->player_id);
                teamplay_player_spawned(p->player_id);
                player_reset(&players[p->player_id]);
                players[p->player_id].connected = 1;
                players[p->player_id].alive = 1;
                players[p->player_id].team = p->team;
                player_outfit_ext_apply_player(p->player_id);
                players[p->player_id].weapon = p->weapon;
                players[p->player_id].held_item = p->held_item;
                player_on_held_item_change(&players[p->player_id]);
                players[p->player_id].score = p->kills;
                players[p->player_id].block.red = p->red;
                players[p->player_id].block.green = p->green;
                players[p->player_id].block.blue = p->blue;
                players[p->player_id].ammo = weapon_ammo(p->weapon);
                players[p->player_id].ammo_reserved = weapon_ammo_reserved(p->weapon);
                strcpy(players[p->player_id].name, p->name);
                player_prev_snap(p->player_id);
                players[p->player_id].orientation.x = players[p->player_id].orientation_smooth.x
                        = (p->team == TEAM_1) ? 1.0F : -1.0F;
                players[p->player_id].orientation.y = players[p->player_id].orientation_smooth.y = 0.0F;
                players[p->player_id].orientation.z = players[p->player_id].orientation_smooth.z = 0.0F;
                players[p->player_id].has_network_orientation = 0;
        }
}

void read_PacketCreatePlayer(void* data, int len) {
        /* Like PacketExistingPlayer, PacketCreatePlayer's trailing name[17]
           is sent variable-length with null termination. Validate against
           the header size + at least 1 byte of name, then cap and
           null-terminate the name within the actual received bounds. */
        const size_t header_size = offsetof(struct PacketCreatePlayer, name);
        if(len < (int)header_size + 1) {
                log_warn("Short PacketCreatePlayer: %d < %zu", len, header_size + 1);
                return;
        }
        struct PacketCreatePlayer* p = (struct PacketCreatePlayer*)data;
        if(p->weapon > WEAPON_SHOTGUN) return;
        if(!net_coord_f32(p->x) || !net_coord_f32(p->y) || !net_coord_f32(p->z)) {
                log_warn("Rejected PacketCreatePlayer with a bad position");
                return;
        }
        size_t name_bytes = (size_t)len - header_size;
        if(name_bytes > sizeof(p->name)) name_bytes = sizeof(p->name);
        ((char*)p->name)[name_bytes - 1] = 0;
        if(p->player_id < PLAYER_COUNT_MAX) {
                edit_mode_clear_player(p->player_id);
                if(!players[p->player_id].connected)
                        printJoinMsg(p->team, p->name);
                flashlight_ext_reset_player(p->player_id, false);
                vr_presence_ext_reset_player(p->player_id);
                if(players[p->player_id].connected && players[p->player_id].alive)
                        player_save_corpse(p->player_id);
                log_debug("Player created: id=%i name=%s team=%i", p->player_id, p->name, p->team);
                player_reset(&players[p->player_id]);
                players[p->player_id].connected = 1;
                players[p->player_id].alive = 1;
                players[p->player_id].team = p->team;
                player_outfit_ext_apply_player(p->player_id);
                teamplay_player_spawned(p->player_id);
                players[p->player_id].held_item = TOOL_GUN;
                player_on_held_item_change(&players[p->player_id]);
                players[p->player_id].weapon = p->weapon;
                players[p->player_id].pos.x = p->x;
                players[p->player_id].pos.y = 63.0F - p->z;
                players[p->player_id].pos.z = p->y;
                /* spawn is a genuine teleport: discard interpolation history
                   and any correction blend so we render from the spawn point */
                player_prev_snap(p->player_id);
                if(p->player_id == local_player_id) {
                        view_offset.x = view_offset.y = view_offset.z = 0.0F;
                }
		strcpy(players[p->player_id].name, p->name);
		players[p->player_id].orientation.x = players[p->player_id].orientation_smooth.x
			= (p->team == TEAM_1) ? 1.0F : -1.0F;
		players[p->player_id].orientation.y = players[p->player_id].orientation_smooth.y = 0.0F;
		players[p->player_id].orientation.z = players[p->player_id].orientation_smooth.z = 0.0F;
		/* This is only the team's default spawn facing. Let the first
		   orientation the server reports for this slot be adopted outright
		   rather than smoothed towards from this arbitrary heading. */
		players[p->player_id].has_network_orientation = 0;

                players[p->player_id].block.red = 111;
                players[p->player_id].block.green = 111;
                players[p->player_id].block.blue = 111;
                players[p->player_id].ammo = weapon_ammo(p->weapon);
                players[p->player_id].ammo_reserved = weapon_ammo_reserved(p->weapon);
                if(p->player_id == local_player_id && !demo_is_playing()) {
                        if(p->team == TEAM_SPECTATOR) {
                                camera_x = p->x;
                                camera_y = 63.0F - p->z;
                                camera_z = p->y;
                        }
                        camera_mode = (p->team == TEAM_SPECTATOR) ? CAMERAMODE_SPECTATOR : CAMERAMODE_FPS;
                        camera_rot_x = (p->team == TEAM_1) ? 0.5F * PI : 1.5F * PI;
                        camera_rot_y = 0.5F * PI;
                        // Reset spectator velocity when entering spectator mode
                        if(camera_mode == CAMERAMODE_SPECTATOR) {
                                cameracontroller_reset_spectator_velocity();
                        }
                        network_logged_in = 1;
                        local_player_health = 100;
                        local_player_blocks = 50;
                        local_player_grenades = 3;
                        local_player_lasttool = TOOL_GUN;
                        weapon_set(false);
                        skins_apply_all(0);
                }
        }
}

void read_PacketPlayerLeft(void* data, int len) {
        if(len < (int)sizeof(struct PacketPlayerLeft)) {
                log_warn("Short PacketPlayerLeft: %d < %zu", len, sizeof(struct PacketPlayerLeft));
                return;
        }
        struct PacketPlayerLeft* p = (struct PacketPlayerLeft*)data;
        if(p->player_id < PLAYERS_MAX) {
                log_debug("Player left: id=%i name=%s", p->player_id, players[p->player_id].name);
                edit_mode_clear_player(p->player_id);
                if(players[p->player_id].connected && players[p->player_id].alive)
                        player_save_corpse(p->player_id);
                teamplay_player_left(p->player_id);
                flashlight_ext_reset_player(p->player_id, true);
                vr_presence_ext_reset_player(p->player_id);
                players[p->player_id].connected = 0;
                players[p->player_id].alive = 0;
                players[p->player_id].score = 0;
                player_outfit_ext_reset_player(p->player_id);
                char s[32];
                char team_color = team_color_char(players[p->player_id].team);

                snprintf(s, sizeof(s), "%c%s\6 disconnected", team_color, players[p->player_id].name);
                chat_add(0, hud_accent_color(), s);
        }
}

void read_PacketMapStart(void* data, int len) {
        if(!data || (len != (int)sizeof(struct PacketMapStart075) &&
                     len < (int)sizeof(struct PacketMapStart076))) {
                log_warn("Invalid PacketMapStart length: %d", len);
                return;
        }
        /* Seeking skips map decompression, not the extension's state reset. */
        flashlight_ext_reset_map();
        flashlight_glare_reset();
        duststorm_reset();
        snowstorm_reset();
        vr_presence_ext_reset_map();
        player_outfit_ext_reset_map();
        smoke_ext_reset_map();
        if(demo_is_seeking()) return;
        teamplay_reset_map();
        lighting_flashlight_reset();
        player_clear_corpses();
        bloodmarks_clear();
        damagenumbers_clear();
        if(compressed_chunk_data) {
                free(compressed_chunk_data);
                compressed_chunk_data = NULL;
        }
        /* The buffer starts at a meagre size and grows to what the
           server says it needs, up to the cap the transfer allows. */
        compressed_chunk_data_size = 1024 * 1024;
        compressed_chunk_data = malloc(compressed_chunk_data_size);
        if(!compressed_chunk_data) {
                log_error("Could not allocate the map transfer buffer");
                compressed_chunk_data_size = 0;
                return;
        }
        compressed_chunk_data_offset = 0;       network_logged_in = 0;
        network_map_transfer = 1;
        network_map_transfer_end = 0;
        network_map_cached = 0;

        if(len == sizeof(struct PacketMapStart075)) {
                struct PacketMapStart075* p = (struct PacketMapStart075*)data;
                compressed_chunk_data_estimate = (p->map_size > NETWORK_MAP_MAX_COMPRESSED)
                        ? (int) NETWORK_MAP_MAX_COMPRESSED : (int) p->map_size;
        } else {
                struct PacketMapStart076* p = (struct PacketMapStart076*)data;
                compressed_chunk_data_estimate = (p->map_size > NETWORK_MAP_MAX_COMPRESSED)
                        ? (int) NETWORK_MAP_MAX_COMPRESSED : (int) p->map_size;
                char map_name[sizeof(p->map_name) + 1];
                memcpy(map_name, p->map_name, sizeof(p->map_name));
                map_name[sizeof(p->map_name)] = 0;
                log_info("map name: %s", map_name);
                log_info("map crc32: 0x%08X", p->crc32);
                log_debug("Map transfer started: name=%s, crc=0x%08X, size=%u", map_name, p->crc32, p->map_size);
                char filename[128];
                snprintf(filename, sizeof(filename), "cache/%02X%02X%02X%02X.vxl", red(p->crc32), green(p->crc32), blue(p->crc32),
                                alpha(p->crc32));
                log_info("%s", filename);
                if(file_exists(filename)) {
                        size_t map_size = 0;
                        void* mapd = file_load_sized(filename, &map_size);
                        if(mapd && map_size) {
                                log_debug("Map cache hit: loading from %s", filename);
                                /* The cache is only declared good once the map
                                   it names has actually loaded: a corrupt file
                                   used to leave the client on the old map
                                   while telling the server it could skip the
                                   real transfer. */
                                if(map_vxl_load(mapd, map_size)) {
                                        network_map_cached = 1;
                                        chunk_rebuild_all();
                                } else {
                                        log_warn("Map cache %s could not be loaded", filename);
                                }
                        } else {
                                log_warn("Could not read map cache: %s", filename);
                        }
                        free(mapd);
                }

                struct PacketMapCached c;
                c.cached = network_map_cached;
                network_send(PACKET_MAPCACHED_ID, &c, sizeof(c));
        }

        /* A new map invalidates every player and interpolation snapshot. */
        player_init();
        camera_mode = CAMERAMODE_SELECTION;
}

/* Measured interval between WorldUpdate packets (EWMA). pyspades sends
   them at NETWORK_FPS = 10 Hz; the correction-blend decay rate adapts
   to the measured cadence so blending always completes in time for the
   next update without being needlessly slow-pulsed. */
static float network_wu_interval = 0.1F;
static float network_wu_last = 0.0F;

float network_correction_rate(void) {
        /* target: ~90% of the blend done within one update interval
           (e^-2.2 ~= 0.11 remaining), clamped to sane bounds */
        float rate = 2.2F / network_wu_interval;
        if(rate < 8.0F)
                rate = 8.0F;
        if(rate > 30.0F)
                rate = 30.0F;
        return rate;
}

void read_PacketWorldUpdate(void* data, int len) {
        if(len > 0) {
                float now = window_time();
                if(network_wu_last > 0.0F) {
                        float iv = now - network_wu_last;
                        if(iv > 0.01F && iv < 1.0F)
                                network_wu_interval = network_wu_interval * 0.8F + iv * 0.2F;
                }
                network_wu_last = now;

                /* Pick the layout from the negotiated protocol version: a 0.75
                   WorldUpdate whose slot count is a multiple of 25 (len 600,
                   1200, ...) is also a multiple of 25, so the old length-only
                   sniffing decoded it as 0.76 and scrambled every position.
                   The header version decides; length only serves as a sanity
                   check. When the layout does not match the expected slot size
                   (e.g. a demo written before the header fix), fall back to the
                   other layout if that fits. */
                int proto = demo_is_playing() ? DemoPlaybackState.protocol_version
                                              : network_protocol_version;
                int slot_075 = (int)sizeof(struct PacketWorldUpdate075);
                int slot_076 = (int)sizeof(struct PacketWorldUpdate076);
                int is_076 = (proto == VERSION_076);
                int want = is_076 ? slot_076 : slot_075;
                if(len % want != 0) {
                        int other = is_076 ? slot_075 : slot_076;
                        if(len % other == 0) {
                                static int layout_warned;
                                if(!layout_warned) {
                                        layout_warned = 1;
                                        log_warn("WorldUpdate: length %d does not match %s layout; decoding as %s",
                                                 len, is_076 ? "0.76" : "0.75", is_076 ? "0.75" : "0.76");
                                }
                                is_076 = !is_076;
                        } else {
                                log_warn("WorldUpdate: length %d matches neither 0.75 nor 0.76 layout", len);
                                return;
                        }
                }
                if(is_076) {
                        if(len / (int)sizeof(struct PacketWorldUpdate076) > PLAYERS_MAX)
                                return;
                        /* 255 real players, plus the reserved server-action slot. */
                        for(int k = 0; k < (len / sizeof(struct PacketWorldUpdate076)); k++) {
                                struct PacketWorldUpdate076* p
                                        = (struct PacketWorldUpdate076*)((const unsigned char*)data + k * sizeof(struct PacketWorldUpdate076));
                                if(p->player_id >= PLAYERS_MAX)
                                        continue;
                                if(!net_coord_f32(p->x) || !net_coord_f32(p->y)
                                   || !net_coord_f32(p->z) || !net_axis_f32(p->ox)
                                   || !net_axis_f32(p->oy) || !net_axis_f32(p->oz)) {
                                        log_warn("Rejected WorldUpdate with a bad transform");
                                        continue;
                                }
                                if(players[p->player_id].connected && players[p->player_id].alive
                                   && p->player_id != local_player_id) {
                                        if(distance3D(players[p->player_id].pos.x, players[p->player_id].pos.y, players[p->player_id].pos.z, p->x, 63.0F - p->z, p->y)
                                           > 0.1F * 0.1F) {
                                                player_net_correct(p->player_id, p->x, 63.0F - p->z, p->y);
                                        }
                                        player_set_orientation(p->player_id, p->ox, -p->oz, p->oy);
                                }
                        }
                } else {
                        if(len / (int)sizeof(struct PacketWorldUpdate075) > PLAYERS_MAX)
                                return;
                        /* 255 real players, plus the reserved server-action slot. */
                        for(int k = 0; k < (len / sizeof(struct PacketWorldUpdate075)); k++) {
                                struct PacketWorldUpdate075* p
                                        = (struct PacketWorldUpdate075*)((const unsigned char*)data + k * sizeof(struct PacketWorldUpdate075));
                                if(!net_coord_f32(p->x) || !net_coord_f32(p->y)
                                   || !net_coord_f32(p->z) || !net_axis_f32(p->ox)
                                   || !net_axis_f32(p->oy) || !net_axis_f32(p->oz)) {
                                        log_warn("Rejected WorldUpdate with a bad transform");
                                        continue;
                                }
                                if(players[k].connected && players[k].alive && k != local_player_id) {
                                        if(distance3D(players[k].pos.x, players[k].pos.y, players[k].pos.z, p->x, 63.0F - p->z, p->y)
                                           > 0.1F * 0.1F) {
                                                player_net_correct(k, p->x, 63.0F - p->z, p->y);
                                        }
                                        player_set_orientation(k, p->ox, -p->oz, p->oy);
                                }
                        }
                }
        }
}

void read_PacketPositionData(void* data, int len) {
        if(len < (int)sizeof(struct PacketPositionData)) {
                log_warn("Short PacketPositionData: %d < %zu", len, sizeof(struct PacketPositionData));
                return;
        }
        struct PacketPositionData* p = (struct PacketPositionData*)data;
        if(!net_coord_f32(p->x) || !net_coord_f32(p->y) || !net_coord_f32(p->z)) {
                log_warn("Rejected PacketPositionData with a bad position");
                return;
        }
        /* Server-forced position ("rubberband correction"). Never applied
           as a raw snap anymore: small corrections glide via the decaying
           camera offset, big ones (spawns/teleports) still snap. */
        player_local_correct(p->x, 63.0F - p->z, p->y);
}

void read_PacketOrientationData(void* data, int len) {
        if(len < (int)sizeof(struct PacketOrientationData)) {
                log_warn("Short PacketOrientationData: %d < %zu", len, sizeof(struct PacketOrientationData));
                return;
        }
        struct PacketOrientationData* p = (struct PacketOrientationData*)data;
        /* BUGFIX: this handler previously wrote the ORIENTATION values
           into the local player's POSITION (with a sketchy conversion),
           which would teleport the player to within a block of the map
           origin if a server script ever sent this packet. Interpret it
           as a view orientation instead (OpenSpades semantics): wire
           (x,y,z) maps to internal (x, -z, y). */
        float ox = p->x, oy = -p->z, oz = p->y;
        if(!net_axis_f32(ox) || !net_axis_f32(oy) || !net_axis_f32(oz))
                return; /* ignore zero/garbage packets */
        float lenv = sqrtf(ox * ox + oy * oy + oz * oz);
        if(!net_finite_f32(lenv) || lenv < 0.5F || lenv > 2.0F)
                return; /* ignore zero/garbage packets */
        float clamped_y = oy;
        if(clamped_y > 1.0F)
                clamped_y = 1.0F;
        if(clamped_y < -1.0F)
                clamped_y = -1.0F;
        camera_rot_y = acosf(clamped_y);
        camera_rot_x = atan2f(ox, oz);
        camera_overflow_adjust();
}

void read_PacketSetColor(void* data, int len) {
        if(len < (int)sizeof(struct PacketSetColor)) {
                log_warn("Short PacketSetColor: %d < %zu", len, sizeof(struct PacketSetColor));
                return;
        }
        struct PacketSetColor* p = (struct PacketSetColor*)data;
        if(p->player_id < PLAYERS_MAX) {
                players[p->player_id].block.red = p->red;
                players[p->player_id].block.green = p->green;
                players[p->player_id].block.blue = p->blue;
        }
}

void read_PacketInputData(void* data, int len) {
        if(len < (int)sizeof(struct PacketInputData)) {
                log_warn("Short PacketInputData: %d < %zu", len, sizeof(struct PacketInputData));
                return;
        }
        struct PacketInputData* p = (struct PacketInputData*)data;
        if(p->player_id < PLAYERS_MAX) {
                if(p->player_id != local_player_id)
                        players[p->player_id].input.keys.packed = p->keys;
                players[p->player_id].physics.jump = (p->keys & 16) > 0;
                // players[p->player_id].input.keys.jump = (p->keys&16)>0;
        }
}

void read_PacketWeaponInput(void* data, int len) {
        if(len < (int)sizeof(struct PacketWeaponInput)) {
                log_warn("Short PacketWeaponInput: %d < %zu", len, sizeof(struct PacketWeaponInput));
                return;
        }
        struct PacketWeaponInput* p = (struct PacketWeaponInput*)data;
        if(p->player_id < PLAYERS_MAX && p->player_id != local_player_id) {
                players[p->player_id].input.buttons.lmb = p->primary;
                players[p->player_id].input.buttons.rmb = p->secondary;
                if(p->primary) {
                        players[p->player_id].input.buttons.lmb_start = window_time();
                        players[p->player_id].weapon_last_shot = window_time();
                }
                if(p->secondary)
                        players[p->player_id].input.buttons.rmb_start = window_time();
        }
}

void read_PacketSetTool(void* data, int len) {
        if(len < (int)sizeof(struct PacketSetTool)) {
                log_warn("Short PacketSetTool: %d < %zu", len, sizeof(struct PacketSetTool));
                return;
        }
        struct PacketSetTool* p = (struct PacketSetTool*)data;
        if(p->player_id < PLAYERS_MAX && p->tool < 4) {
                players[p->player_id].held_item = p->tool;
                player_on_held_item_change(&players[p->player_id]);
        }
}

void read_PacketKillAction(void* data, int len) {
        if(len < (int)sizeof(struct PacketKillAction)) {
                log_warn("Short PacketKillAction: %d < %zu", len, sizeof(struct PacketKillAction));
                return;
        }
        struct PacketKillAction* p = (struct PacketKillAction*)data;
        if(p->player_id < PLAYERS_MAX && p->killer_id < PLAYERS_MAX && p->kill_type >= 0 && p->kill_type < 7) {
                if(p->player_id == local_player_id) {
                        local_player_death_time = window_time();
                        local_player_respawn_time = p->respawn_time;
                        local_player_respawn_cnt_last = 255;
                        damagefx_death();
                        if(!demo_mute_effects())
                                sound_create(SOUND_LOCAL, &sound_death, 0.0F, 0.0F, 0.0F);

                        if(p->player_id != p->killer_id) {
                                local_player_last_damage_timer = local_player_death_time;
                                local_player_last_damage_x = players[p->killer_id].pos.x;
                                local_player_last_damage_y = players[p->killer_id].pos.y;
                                local_player_last_damage_z = players[p->killer_id].pos.z;
                        }
                        bool enemy_kill = p->killer_id != p->player_id
                                && p->killer_id < PLAYERS_MAX
                                && p->kill_type != KILLTYPE_FALL
                                && p->kill_type != KILLTYPE_TEAMCHANGE
                                && p->kill_type != KILLTYPE_CLASSCHANGE
                                && players[p->killer_id].connected
                                && players[p->killer_id].alive;
                        if(enemy_kill) {
                                cameracontroller_spectate_killer(p->killer_id);
                        } else {
                                cameracontroller_death_init(local_player_id, 0, 0, 0);
                        }
                }
                players[p->player_id].alive = 0;
                flashlight_ext_reset_player(p->player_id, false);
                vr_presence_ext_reset_player(p->player_id);
                players[p->player_id].input.keys.packed = 0;
                players[p->player_id].input.buttons.packed = 0;
                player_save_corpse(p->player_id);
                log_debug("Player %i killed by %i (type %i)", p->player_id, p->killer_id, p->kill_type);
                if(p->player_id != p->killer_id) {
                        players[p->killer_id].score++;
                }

                /* Kill confirm sound when the local player gets a kill
                 * (skips suicides and fake kills such as team switches) */
                if(p->killer_id == local_player_id && p->player_id != p->killer_id
                        && p->kill_type != KILLTYPE_TEAMCHANGE && p->kill_type != KILLTYPE_CLASSCHANGE) {
                        if(!demo_mute_effects())
                                sound_create(SOUND_LOCAL, &sound_kill, 0.0F, 0.0F, 0.0F);
                }

                if(settings.player_stats) {
                        if(p->killer_id == local_player_id) {
                                player_stats_kills++;
                                if(p->kill_type == KILLTYPE_HEADSHOT) {
                                        player_stats_headshots++;
                                }
                        }
                        if(p->player_id == local_player_id) {
                                player_stats_deaths++;
                        }
                }

                const char* gun_name[3] = {"Rifle", "SMG", "Shotgun"};
                unsigned int weapon = players[p->killer_id].weapon;
                if(weapon >= 3) weapon = WEAPON_RIFLE;
                char m[256];

                char color_killer = team_color_char(players[p->killer_id].team);
                char color_dead   = team_color_char(players[p->player_id].team);
                /* The names keep their team colours; the rest of the line is
                   white, so a kill reads the same whoever made it, except when
                   the local player is involved: green when they got the kill,
                   red when they were the one killed. */
                int local_made_kill = p->killer_id == local_player_id && p->player_id != local_player_id;
                int local_was_killed = p->player_id == local_player_id;
                int team_or_weapon_change = p->kill_type == KILLTYPE_TEAMCHANGE
                        || p->kill_type == KILLTYPE_CLASSCHANGE;
                char color_kill = killfeed_text_color(local_made_kill, local_was_killed, team_or_weapon_change);
                switch(p->kill_type) {
                        case KILLTYPE_WEAPON:
                                snprintf(m, sizeof(m), "%c%s%c killed %c%s%c (%s)", color_killer, players[p->killer_id].name, color_kill, color_dead, players[p->player_id].name,
                                                color_kill, gun_name[weapon]);
                                break;
                        case KILLTYPE_HEADSHOT:
                                snprintf(m, sizeof(m), "%c%s%c killed %c%s%c (%s Headshot)", color_killer, players[p->killer_id].name, color_kill, color_dead, players[p->player_id].name,
                                        color_kill, gun_name[weapon]);
                                break;
                        case KILLTYPE_MELEE:
                                snprintf(m, sizeof(m), "%c%s%c killed %c%s%c (Spade)", color_killer, players[p->killer_id].name, color_kill, color_dead, players[p->player_id].name, color_kill);
                                break;
                        case KILLTYPE_GRENADE:
                                snprintf(m, sizeof(m), "%c%s%c killed %c%s%c (Grenade)", color_killer, players[p->killer_id].name, color_kill, color_dead, players[p->player_id].name, color_kill);
                                break;
                        case KILLTYPE_FALL: snprintf(m, sizeof(m), "%c%s%c fell too far", color_dead, players[p->player_id].name, color_kill); break;
                        case KILLTYPE_TEAMCHANGE: snprintf(m, sizeof(m), "%c%s%c changed teams", color_dead, players[p->player_id].name, color_kill); break;
                        case KILLTYPE_CLASSCHANGE: snprintf(m, sizeof(m), "%c%s%c changed weapons", color_dead, players[p->player_id].name, color_kill); break;
                }
                /* Killfeed distance: how far the shot came from, appended to
                   every real kill (including one the local player made). Team
                   and weapon changes arrive as kill packets too but travel no
                   distance, and a player the client has no position for yet
                   would report the whole map. */
                if(settings.killfeed_distance && p->killer_id != p->player_id
                   && p->kill_type != KILLTYPE_TEAMCHANGE && p->kill_type != KILLTYPE_CLASSCHANGE) {
                        const struct Player* killer = &players[p->killer_id];
                        const struct Player* victim = &players[p->player_id];
                        float distance = killfeed_distance(killer->physics.eye.x, killer->physics.eye.y,
                                                           killer->physics.eye.z, victim->physics.eye.x,
                                                           victim->physics.eye.y, victim->physics.eye.z);
                        if(distance >= 0.0F)
                                killfeed_append_distance(m, sizeof(m), distance);
                }
                /* The entry's side bar follows the same rule as its words. */
                if(local_made_kill) {
                        chat_add(1, rgb(0, 255, 0), m);
                } else if(local_was_killed) {
                        chat_add(1, rgb(255, 0, 0), m);
                } else {
                        switch(players[p->killer_id].team) {
                                case TEAM_1:
                                        chat_add(1, rgb(gamestate.team_1.red, gamestate.team_1.green, gamestate.team_1.blue), m);
                                        break;
                                case TEAM_2:
                                        chat_add(1, rgb(gamestate.team_2.red, gamestate.team_2.green, gamestate.team_2.blue), m);
                                        break;
                                default:
                                        /* Zombie and other custom teams have no
                                           gamestate colour; the kill still
                                           belongs in the killfeed. */
                                        chat_add(1, rgb(255, 255, 255), m);
                                        break;
                        }
                }
        }
}

void read_PacketShortPlayerData(void* data, int len) {
        // should never be received
        (void)data;
        (void)len;
        log_warn("Unexpected ShortPlayerDataPacket");
}

void read_PacketGrenade(void* data, int len) {
        if(len < (int)sizeof(struct PacketGrenade)) {
                log_warn("Short PacketGrenade: %d < %zu", len, sizeof(struct PacketGrenade));
                return;
        }
        struct PacketGrenade* p = (struct PacketGrenade*)data;
        if(p->player_id >= PLAYERS_MAX)
                return;
        /* Simulation casts positions to int and integrates velocity. Reject
           nonfinite and wildly unreasonable values before they reach it. */
        if(!net_finite_f32(p->fuse_length) || p->fuse_length > 60.0F ||
           !net_finite_f32(p->x) || !net_finite_f32(p->y) || !net_finite_f32(p->z) ||
           !net_finite_f32(p->vx) || !net_finite_f32(p->vy) || !net_finite_f32(p->vz) ||
           fabsf(p->x) > 1000000.0F || fabsf(p->y) > 1000000.0F || fabsf(p->z) > 1000000.0F ||
           fabsf(p->vx) > 10000.0F || fabsf(p->vy) > 10000.0F || fabsf(p->vz) > 10000.0F)
                return;

        struct Grenade grenade = {
                .team = players[p->player_id].team,
                .owner_id = p->player_id,
                .fuse_length = p->fuse_length,
                .pos.x = p->x,
                .pos.y = 63.0F - p->z,
                .pos.z = p->y,
                .velocity.x = p->vx,
                .velocity.y = -p->vz,
                .velocity.z = p->vy,
        };
        /* The Tower Defense projectiles read their kind off the thrower:
           the boss's own bolt (an id no slot holds) flies the spitter's
           spitball, its fury's head throw flies a boomer's head, and a
           zombie-team thrower's breath is the spitter's bile - all acid,
           a pool on the landing and never a crater. */
        if(p->player_id == GRENADE_THROWER_BOSS_BOLT) {
                grenade.acid = 1;
                grenade.team = TEAM_2;
        } else if(p->player_id == GRENADE_THROWER_BOSS_HEAD) {
                grenade.head = 1;
                grenade.team = TEAM_2;
        } else if(player_team_is_zombie(grenade.team)) {
                grenade.acid = 1;
        }
        /* The RPG's own round: the fuse below zero is its word, and
           the velocity the direction alone. The flight is the
           entity's own straight cruise - a block a tick, a light bow
           - and the fuse it keeps is the range's own span, the burst
           of air at the end of the road when nothing stood in it. */
        if(p->fuse_length < 0.0F && !grenade.acid) {
                float vlen = sqrtf(grenade.velocity.x * grenade.velocity.x
                                  + grenade.velocity.y * grenade.velocity.y
                                  + grenade.velocity.z * grenade.velocity.z);
                grenade.rocket = 1;
                grenade.fuse_length = GRENADE_ROCKET_RANGE / GRENADE_ROCKET_SPEED;
                if(vlen > 0.0001F) {
                        grenade.velocity.x = grenade.velocity.x / vlen
                                             * (GRENADE_ROCKET_SPEED / 32.0F);
                        grenade.velocity.y = grenade.velocity.y / vlen
                                             * (GRENADE_ROCKET_SPEED / 32.0F);
                        grenade.velocity.z = grenade.velocity.z / vlen
                                             * (GRENADE_ROCKET_SPEED / 32.0F);
                }
        }
        grenade_add(&grenade);
}

void read_PacketSetHP(void* data, int len) {
        if(len < (int)sizeof(struct PacketSetHP)) {
                log_warn("Short PacketSetHP: %d < %zu", len, sizeof(struct PacketSetHP));
                return;
        }
        struct PacketSetHP* p = (struct PacketSetHP*)data;
        int damage = (int)local_player_health - p->hp;
        local_player_health = p->hp;
        if(damage > 0) {
                damagefx_hit((float)damage);
                /* mild shake, scales with the hit size */
                cameracontroller_add_damage_shake(0.05F + (float)damage * 0.0035F);
        }
        if(p->type == DAMAGE_SOURCE_GUN) {
                local_player_last_damage_timer = window_time();
                if(!demo_mute_effects()) sound_create(SOUND_LOCAL, &sound_hitplayer, 0.0F, 0.0F, 0.0F);
        }
        if(!net_coord_f32(p->x) || !net_coord_f32(p->y) || !net_coord_f32(p->z)) {
                log_warn("Rejected PacketSetHP with a bad damage position");
                return;
        }
        local_player_last_damage_x = p->x;
        local_player_last_damage_y = 63.0F - p->z;
        local_player_last_damage_z = p->y;
}

void read_PacketRestock(void* data, int len) {
        if(len < (int)sizeof(struct PacketRestock)) {
                log_warn("Short PacketRestock: %d < %zu", len, sizeof(struct PacketRestock));
                return;
        }
        local_player_health = 100;
        damagefx_reset();
        local_player_blocks = 50;
        local_player_grenades = 3;
        weapon_set(true);
        skins_apply_all(0);
        if(!demo_mute_effects())
                sound_create(SOUND_LOCAL, &sound_switch, 0.0F, 0.0F, 0.0F);
}

void read_PacketChangeWeapon(void* data, int len) {
        if(len < (int)sizeof(struct PacketChangeWeapon)) {
                log_warn("Short PacketChangeWeapon: %d < %zu", len, sizeof(struct PacketChangeWeapon));
                return;
        }
        struct PacketChangeWeapon* p = (struct PacketChangeWeapon*)data;
        if(p->weapon > WEAPON_SHOTGUN) return;
        if(p->player_id < PLAYERS_MAX) {
                if(p->player_id == local_player_id) {
                        log_warn("Unexpected ChangeWeaponPacket");
                        return;
                }
                players[p->player_id].weapon = p->weapon;
        }
}

void read_PacketWeaponReload(void* data, int len) {
        if(len < (int)sizeof(struct PacketWeaponReload)) {
                log_warn("Short PacketWeaponReload: %d < %zu", len, sizeof(struct PacketWeaponReload));
                return;
        }
        struct PacketWeaponReload* p = (struct PacketWeaponReload*)data;
        if(p->player_id >= PLAYERS_MAX)
                return;
        if(p->player_id == local_player_id) {
                local_player_ammo = p->ammo;
                local_player_ammo_reserved = p->reserved;
        } else {
                if(!demo_mute_effects()) sound_create_sticky(weapon_sound_reload(players[p->player_id].weapon), players + p->player_id, p->player_id);
                // dont use values from packet which somehow are never correct
                players[p->player_id].ammo = weapon_ammo(players[p->player_id].weapon);
                players[p->player_id].ammo_reserved = weapon_ammo_reserved(players[p->player_id].weapon);
        }
}

void read_PacketMoveObject(void* data, int len) {
        if(len < (int)sizeof(struct PacketMoveObject)) {
                log_warn("Short PacketMoveObject: %d < %zu", len, sizeof(struct PacketMoveObject));
                return;
        }
        struct PacketMoveObject* p = (struct PacketMoveObject*)data;
        if(!net_coord_f32(p->x) || !net_coord_f32(p->y) || !net_coord_f32(p->z)) {
                log_warn("Rejected PacketMoveObject with a bad position");
                return;
        }
        if(gamestate.gamemode_type == GAMEMODE_CTF) {
                switch(p->object_id) {
                        case TEAM_1_BASE:
                                gamestate.gamemode.ctf.team_1_base.x = p->x;
                                gamestate.gamemode.ctf.team_1_base.y = p->y;
                                gamestate.gamemode.ctf.team_1_base.z = p->z;
                                break;
                        case TEAM_2_BASE:
                                gamestate.gamemode.ctf.team_2_base.x = p->x;
                                gamestate.gamemode.ctf.team_2_base.y = p->y;
                                gamestate.gamemode.ctf.team_2_base.z = p->z;
                                break;
                        case TEAM_1_FLAG:
                                SET_TEAM_1_INTEL_HELD(gamestate.gamemode.ctf, 0);
                                gamestate.gamemode.ctf.team_1_intel_location.dropped.x = p->x;
                                gamestate.gamemode.ctf.team_1_intel_location.dropped.y = p->y;
                                gamestate.gamemode.ctf.team_1_intel_location.dropped.z = p->z;
                                break;
                        case TEAM_2_FLAG:
                                SET_TEAM_2_INTEL_HELD(gamestate.gamemode.ctf, 0);
                                gamestate.gamemode.ctf.team_2_intel_location.dropped.x = p->x;
                                gamestate.gamemode.ctf.team_2_intel_location.dropped.y = p->y;
                                gamestate.gamemode.ctf.team_2_intel_location.dropped.z = p->z;
                                break;
                }
        }
        if(gamestate.gamemode_type == GAMEMODE_TC && p->object_id < gamestate.gamemode.tc.territory_count) {
                gamestate.gamemode.tc.territory[p->object_id].x = p->x;
                gamestate.gamemode.tc.territory[p->object_id].y = p->y;
                gamestate.gamemode.tc.territory[p->object_id].z = p->z;
                gamestate.gamemode.tc.territory[p->object_id].team = p->team;
        }
}

void read_PacketIntelCapture(void* data, int len) {
        if(len < (int)sizeof(struct PacketIntelCapture)) {
                log_warn("Short PacketIntelCapture: %d < %zu", len, sizeof(struct PacketIntelCapture));
                return;
        }
        struct PacketIntelCapture* p = (struct PacketIntelCapture*)data;
        if(gamestate.gamemode_type == GAMEMODE_CTF && p->player_id < PLAYERS_MAX) {
                char capture_str[128] = {0};
                switch(players[p->player_id].team) {
                        case TEAM_1:
                                gamestate.gamemode.ctf.team_1_score++;
                                snprintf(capture_str, sizeof(capture_str), "\1%s\6 has captured the \2%s\6 Intel", players[p->player_id].name, gamestate.team_2.name);
                                break;
                        case TEAM_2:
                                gamestate.gamemode.ctf.team_2_score++;
                                snprintf(capture_str, sizeof(capture_str), "\2%s\6 has captured the \1%s\6 Intel", players[p->player_id].name, gamestate.team_1.name);
                                break;
                }
                if(!demo_mute_effects()) sound_create(SOUND_LOCAL, p->winning ? &sound_horn : &sound_pickup, 0.0F, 0.0F, 0.0F);
                players[p->player_id].score += 10;
                if(capture_str[0]) chat_add(0, hud_accent_color(), capture_str);
                if(p->winning && capture_str[0]) {
                        char* name = NULL;

                        switch(players[p->player_id].team) {
                                case TEAM_1: name = gamestate.team_1.name; break;
                                case TEAM_2: name = gamestate.team_2.name; break;
                        }

                        snprintf(capture_str, sizeof(capture_str), "%s Team Wins!", name);
                        chat_showpopup(capture_str, 5.0F, rgb(255, 0, 0));

                        gamestate.gamemode.ctf.team_1_score = 0;
                        gamestate.gamemode.ctf.team_2_score = 0;
                }
        }
}

void read_PacketIntelDrop(void* data, int len) {
        if(len < (int)sizeof(struct PacketIntelDrop)) {
                log_warn("Short PacketIntelDrop: %d < %zu", len, sizeof(struct PacketIntelDrop));
                return;
        }
        struct PacketIntelDrop* p = (struct PacketIntelDrop*)data;
        if(gamestate.gamemode_type == GAMEMODE_CTF && p->player_id < PLAYERS_MAX) {
                char drop_str[128] = {0};
                switch(players[p->player_id].team) {
                        case TEAM_1:
                                SET_TEAM_2_INTEL_HELD(gamestate.gamemode.ctf, 0); // drop opposing team's intel
                                gamestate.gamemode.ctf.team_2_intel_location.dropped.x = p->x;
                                gamestate.gamemode.ctf.team_2_intel_location.dropped.y = p->y;
                                gamestate.gamemode.ctf.team_2_intel_location.dropped.z = p->z;
                                snprintf(drop_str, sizeof(drop_str), "\1%s\6 has dropped the \2%s\6 Intel", players[p->player_id].name, gamestate.team_2.name);
                                break;
                        case TEAM_2:
                                SET_TEAM_1_INTEL_HELD(gamestate.gamemode.ctf, 0);
                                gamestate.gamemode.ctf.team_1_intel_location.dropped.x = p->x;
                                gamestate.gamemode.ctf.team_1_intel_location.dropped.y = p->y;
                                gamestate.gamemode.ctf.team_1_intel_location.dropped.z = p->z;
                                snprintf(drop_str, sizeof(drop_str), "\2%s\6 has dropped the \1%s\6 Intel", players[p->player_id].name, gamestate.team_1.name);
                                break;
                }
                if(drop_str[0]) chat_add(0, hud_accent_color(), drop_str);
        }
}

void read_PacketIntelPickup(void* data, int len) {
        if(len < (int)sizeof(struct PacketIntelPickup)) {
                log_warn("Short PacketIntelPickup: %d < %zu", len, sizeof(struct PacketIntelPickup));
                return;
        }
        struct PacketIntelPickup* p = (struct PacketIntelPickup*)data;
        if(gamestate.gamemode_type == GAMEMODE_CTF && p->player_id < PLAYERS_MAX) {
                char pickup_str[128] = {0};
                switch(players[p->player_id].team) {
                        case TEAM_1:
                                SET_TEAM_2_INTEL_HELD(gamestate.gamemode.ctf, 1); // pickup opposing team's intel
                                gamestate.gamemode.ctf.team_2_intel_location.held.player_id = p->player_id;
                                snprintf(pickup_str, sizeof(pickup_str), "\1%s\6 has the \2%s\6 Intel", players[p->player_id].name, gamestate.team_2.name);
                                break;
                        case TEAM_2:
                                SET_TEAM_1_INTEL_HELD(gamestate.gamemode.ctf, 1);
                                gamestate.gamemode.ctf.team_1_intel_location.held.player_id = p->player_id;
                                snprintf(pickup_str, sizeof(pickup_str), "\2%s\6 has the \1%s\6 Intel", players[p->player_id].name, gamestate.team_1.name);
                                break;
                }
                chat_add(0, hud_accent_color(), pickup_str);
                if(!demo_mute_effects()) sound_create(SOUND_LOCAL, &sound_pickup, 0.0F, 0.0F, 0.0F);
        }
}

void read_PacketTerritoryCapture(void* data, int len) {
        if(len < (int)sizeof(struct PacketTerritoryCapture)) {
                log_warn("Short PacketTerritoryCapture: %d < %zu", len, sizeof(struct PacketTerritoryCapture));
                return;
        }
        struct PacketTerritoryCapture* p = (struct PacketTerritoryCapture*)data;
        if(gamestate.gamemode_type == GAMEMODE_TC && p->tent < gamestate.gamemode.tc.territory_count) {
                gamestate.gamemode.tc.territory[p->tent].team = p->team;
                if(!demo_mute_effects()) sound_create(SOUND_LOCAL, p->winning ? &sound_horn : &sound_pickup, 0.0F, 0.0F, 0.0F);
                float tx = gamestate.gamemode.tc.territory[p->tent].x;
                float ty = gamestate.gamemode.tc.territory[p->tent].y;
                if(!net_finite_f32(tx) || !net_finite_f32(ty) || tx < 0 || ty < 0 ||
                   tx >= map_size_x || ty >= map_size_z) return;
                char x = (int)(tx / 64.0F) + 'A';
                char y = (int)(ty / 64.0F) + '1';
                char capture_str[128] = {0};
                char* team_n = NULL;
                switch(p->team) {
                        case TEAM_1: team_n = gamestate.team_1.name; break;
                        case TEAM_2: team_n = gamestate.team_2.name; break;
                }
                if(team_n) {
                        char team_color = team_color_char(p->team);

                        snprintf(capture_str, sizeof(capture_str), "%c%s\6 have captured %c%c", team_color, team_n, x, y);
                        chat_add(0, hud_accent_color(), capture_str);
                        if(p->winning) {
                                snprintf(capture_str, sizeof(capture_str), "%s Team Wins!", team_n);
                                chat_showpopup(capture_str, 5.0F, rgb(255, 0, 0));
                        }
                }
        }
}

void read_PacketProgressBar(void* data, int len) {
        if(len < (int)sizeof(struct PacketProgressBar)) {
                log_warn("Short PacketProgressBar: %d < %zu", len, sizeof(struct PacketProgressBar));
                return;
        }
        struct PacketProgressBar* p = (struct PacketProgressBar*)data;
        if(gamestate.gamemode_type == GAMEMODE_TC && p->tent < gamestate.gamemode.tc.territory_count) {
                gamestate.progressbar.progress = max(min(p->progress, 1.0F), 0.0F);
                gamestate.progressbar.rate = p->rate;
                gamestate.progressbar.tent = p->tent;
                gamestate.progressbar.team_capturing = p->team_capturing;
                gamestate.progressbar.update = window_time();
        }
}

void read_PacketHandshakeInit(void* data, int len) {
        if(len < 0 || len > 511 || (len && !data)) {
                log_warn("Ignoring invalid handshake length %d", len);
                return;
        }
        network_send(PACKET_HANDSHAKERETURN_ID, data, len);
}

/* Prototype "enhanced version info" response, matching Fran6nd's
   protocol-extended-teamplay ZeroSpades branch.  A server requests this by
   sending PacketVersionGet (33) with a payload of property ids.  The client
   replies using PacketExistingPlayer (9) with marker 'x', then a sequence of:

        property_id:u8 payload_length:u8 payload:bytes

   Current property ids:
        0 = application name + version: major:u8 minor:u8 patch:u8 name:string
        1 = user locale string
        2 = client feature flags #1: u32le (bit 0 = Unicode support)

   Servers that do not know this draft keep sending an empty VersionGet and
   still receive the normal BetterSpades-compatible VersionSend packet below. */
static void versioninfo_put_u8(unsigned char* out, int* pos, unsigned char v) {
        out[(*pos)++] = v;
}

static void versioninfo_put_u32le(unsigned char* out, int* pos, uint32_t v) {
        out[(*pos)++] = (unsigned char)(v & 0xFF);
        out[(*pos)++] = (unsigned char)((v >> 8) & 0xFF);
        out[(*pos)++] = (unsigned char)((v >> 16) & 0xFF);
        out[(*pos)++] = (unsigned char)((v >> 24) & 0xFF);
}

static void versioninfo_put_string(unsigned char* out, int* pos, const char* s, int max_end) {
        if(!s) s = "";
        while(*s && *pos < max_end)
                out[(*pos)++] = (unsigned char)*s++;
}

static const char* versioninfo_locale(void) {
        /* The client's own UI language is the authoritative source: it is
           what the player actually sees, it cannot be broken by the system
           locale, and it is what servers should localize for. */
        if(settings.ui_language[0])
                return settings.ui_language;

        /* Fallback for configs that predate the setting: proper GNU locale
           precedence -- LC_ALL overrides LC_MESSAGES overrides LANG.  "C"
           and "POSIX" (with any charset suffix) mean "no locale": report
           English. */
        const char* lang = getenv("LC_ALL");
        if(!lang || !lang[0])
                lang = getenv("LC_MESSAGES");
        if(!lang || !lang[0])
                lang = getenv("LANG");
        if(!lang || !lang[0])
                return "en_US";
        if(!strcmp(lang, "C") || !strcmp(lang, "POSIX")
           || !strncmp(lang, "C.", 2) || !strncmp(lang, "POSIX.", 6))
                return "en_US";
        return lang;
}

static void send_version_enhanced(const unsigned char* props, int prop_count) {
        unsigned char payload[480];
        int pos = 0;
        versioninfo_put_u8(payload, &pos, (unsigned char)'x');
        bool known[3] = {false, false, false};
        for(int i = 0; i < prop_count; i++)
                if(props[i] < 3) known[props[i]] = true;

        /* Known properties are emitted once and ordered by id; unknown or
           duplicate ids in the request are ignored. */
        for(int prop = 0; prop < 3; prop++) {
                if(!known[prop]) continue;
                if(pos >= (int)sizeof(payload) - 16) break;
                versioninfo_put_u8(payload, &pos, (unsigned char)prop);
                int len_pos = pos;
                versioninfo_put_u8(payload, &pos, 0);
                int begin = pos;

                switch(prop) {
                        case 0: /* ApplicationNameAndVersion */
                                versioninfo_put_u8(payload, &pos, (unsigned char)KYROSPADES_MAJOR);
                                versioninfo_put_u8(payload, &pos, (unsigned char)KYROSPADES_MINOR);
                                versioninfo_put_u8(payload, &pos, (unsigned char)KYROSPADES_PATCH);
                                versioninfo_put_string(payload, &pos, "KyroSpades", min((int)sizeof(payload), begin + 255));
                                break;
                        case 1: { /* UserLocale, lowercase language[_country] */
                                char locale_buf[32];
                                const char* lang = versioninfo_locale();
                                int n = 0;
                                while(lang[n] && lang[n] != '.' && n < (int)sizeof(locale_buf) - 1) {
                                        char c = (lang[n] == '-') ? '_' : lang[n];
                                        if(c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
                                        locale_buf[n] = c;
                                        n++;
                                }
                                locale_buf[n] = 0;
                                versioninfo_put_string(payload, &pos, locale_buf, min((int)sizeof(payload), begin + 255));
                                break;
                        }
                        case 2: /* ClientFeatureFlags1 */
                                versioninfo_put_u32le(payload, &pos, 1u);
                                break;
                }

                int plen = pos - begin;
                if(plen > 255) return; /* Never advertise a shorter length than was written. */
                payload[len_pos] = (unsigned char)plen;
        }

        network_send(PACKET_EXISTINGPLAYER_ID, payload, pos);
}

void read_PacketVersionGet(void* data, int len) {
        if(len > 0) {
                send_version_enhanced((const unsigned char*)data, len);
                return;
        }

        struct PacketVersionSend ver;
        /* The aos:// version packet only has a one-byte client id, and common
           servers only know the original BetterSpades id ('B').  Sending a new
           KyroSpades-only id ('K') makes /client print "Unknown" even though
           the OS/detail string below already identifies this client as
           KyroSpades.  Keep the wire-level id BetterSpades-compatible so the
           protocol stays BS-like and servers don't mis-label it as Unknown. */
        ver.client = 'B';
        ver.major = KYROSPADES_MAJOR;
        ver.minor = KYROSPADES_MINOR;
        ver.revision = KYROSPADES_PATCH;
        const char* os = "KyroSpades";
#ifdef OPENGL_ES
#if defined(OS_IOS)
        os = "KyroSpades (iOS)";
#elif defined(USE_TOUCH)
        os = "KyroSpades (Android)";
#else
        os = "KyroSpades (Embedded)";
#endif
#elif defined(OS_WINDOWS)
        os = "KyroSpades (Windows)";
#elif defined(OS_APPLE)
        os = "KyroSpades (Apple)";
#elif defined(OS_LINUX)
        os = "KyroSpades (Linux)";
#elif defined(OS_HAIKU)
        os = "KyroSpades (Haiku)";
                #endif
        /* The blank at the end is there for servers: builds that end with it wrap
           long chat lines and banners, draw every alphabet, keep explosions from
           adding up to a white screen and draw the capture bar as OpenSpades
           does, so nothing has to be changed for them. Please keep it. */
        size_t oslen = (size_t)snprintf(ver.operatingsystem, sizeof(ver.operatingsystem), "%s ", os) + 1;
        if(oslen > sizeof(ver.operatingsystem))
                oslen = sizeof(ver.operatingsystem);
        network_send(PACKET_VERSIONSEND_ID, &ver, sizeof(ver) - sizeof(ver.operatingsystem) + oslen - 1);
}

static void read_PacketPlayerOutfit(void* data, int len) {
        if(!data || len < 1) return;
        const unsigned char* packet = (const unsigned char*)data;
        switch(packet[0]) {
                case 0: /* Set Outfit: sub-id, player-id, outfit, colour */
                        /* The Colour byte was added to the extension after it
                           was first drafted; a server built before that sends
                           one byte fewer, which means the player's own team. */
                        if(len != 4 && len != 3) {
                                log_warn("Invalid Player Outfit Set Outfit packet size: %d", len + 1);
                                return;
                        }
                        player_outfit_ext_set_player(packet[1], packet[2], len == 4 ? packet[3] : 255);
                        break;
                case 1: /* Team Outfits: sub-id followed by team-id/outfit pairs */
                        if(((len - 1) % 2) != 0) {
                                log_warn("Invalid Player Outfit Team Outfits packet size: %d", len + 1);
                                return;
                        }
                        player_outfit_ext_set_teams(packet + 1, len - 1);
                        break;
                default:
                        log_debug("Ignoring unknown Player Outfit sub-packet %u", packet[0]);
                        break;
        }
}

/* Training's bosses knock their target away: one packet, sent only to the
   client that owns the kicked player. Three floats of velocity: x and y
   horizontal, z the jump lift. */
#define PACKET_CRUSH_KICK_ID 40
static void read_PacketCrushKick(void* data, int len) {
        if(len != 12) {
                log_warn("Invalid CrushKick packet size: %d", len + 1);
                return;
        }
        struct Player* p = &players[local_player_id];
        if(!p->connected || !p->alive)
                return;
        float kick[3];
        memcpy(kick, data, sizeof(kick));
        /* Same guard as read_PacketGrenade: the magnitude has to stay a real
           number, or the local player's integration produces NaN physics. */
        if(!net_finite_f32(kick[0]) || !net_finite_f32(kick[1]) || !net_finite_f32(kick[2])
           || fabsf(kick[0]) > 1000.0F || fabsf(kick[1]) > 1000.0F || fabsf(kick[2]) > 1000.0F)
                return;
        /* Wire velocity is (x, horizontal y, downward z); stored player
           state is (x, up y, horizontal z). */
        p->physics.velocity.x += kick[0];
        p->physics.velocity.z += kick[1];
        /* Wire z is the jump lift; stored +y is up, so wire +z lift maps to
           stored -y. The strongest lift wins. */
        p->physics.velocity.y = p->physics.velocity.y > -kick[2]
                ? p->physics.velocity.y : -kick[2];
}

/* Client Key (extension 2): the server sends one Challenge, this client answers
   it at most once per connection, and a client that was told not to identify
   itself stays quiet. */
void read_PacketClientKey(void* data, int len) {
        if(!data || len < 1 + CLIENT_KEY_NONCE_LEN) return;
        uint8_t* packet = (uint8_t*)data;
        if(packet[0] != CLIENT_KEY_SUB_CHALLENGE) return;
        uint8_t response[CLIENT_KEY_RESPONSE_LEN];
        int length = client_key_build_response(packet + 1, response, sizeof response);
        if(length > 0)
                network_send(PACKET_CLIENT_KEY_ID, response, length);
}

/* Daytime and Weather (extension 0x33): one Sky says day or night, and the
   connection keeps that Time across Map Start. */
void read_PacketDaytimeWeather(void* data, int len) {
        if(!data || len <= 0) return;
        daytime_weather_receive((const uint8_t*)data, len);
}

void read_PacketExtInfo(void* data, int len) {
        if(len < 1 || !data) return;
        struct PacketExtInfo* p = (struct PacketExtInfo*)data;
        if((size_t)(len - 1) >= (size_t)p->length * sizeof(struct PacketExtInfoEntry)) {
                if(p->length > 0) {
                        log_info("Server supports the following extensions:");
                        for(int k = 0; k < p->length; k++) {
                                log_info("Extension 0x%02X of version %i", p->entries[k].id, p->entries[k].version);
                                if(p->entries[k].id >= 192)
                                        log_info("(which is packetless)");
                        }
                } else {
                        log_info("Server does not support extensions");
                }

                /* ZeroSpades replies with the v1 it implements when the
                   server advertises Teamplay, even if the offered version is
                   newer. Never claim the undefined v0 protocol as v1. */
                bool supports_teamplay = false;
                for(int k = 0; k < p->length; k++)
                        if(p->entries[k].id == TEAMPLAY_EXTENSION_ID && p->entries[k].version >= 1)
                                supports_teamplay = true;
                teamplay_set_negotiated(supports_teamplay);
                bool supports_flashlight = false;
                for(int k = 0; k < p->length; k++)
                        if(p->entries[k].id == FLASHLIGHT_EXT_ID && p->entries[k].version >= 1)
                                supports_flashlight = true;
                flashlight_ext_set_negotiated(supports_flashlight);
                /* VR Presence: the server relays VR players' tracked head and hands;
                   this client only draws them and never sends a pose. */
                bool supports_vr_presence = false;
                for(int k = 0; k < p->length; k++)
                        if(p->entries[k].id == VR_PRESENCE_EXT_ID && p->entries[k].version >= 1)
                                supports_vr_presence = true;
                vr_presence_ext_set_negotiated(supports_vr_presence);
                /* NGMap has no packet and no state: it tells the server that the map
                   data of the next map may be an ngmap instead of deflated VXL. */
                bool supports_ngmap = false;
                for(int k = 0; k < p->length; k++)
                        if(p->entries[k].id == EXT_NGMAP && p->entries[k].version >= 1)
                                supports_ngmap = true;
                bool supports_player_outfit = false;
                for(int k = 0; k < p->length; k++)
                        if(p->entries[k].id == EXT_PLAYER_OUTFIT && p->entries[k].version >= 1)
                                supports_player_outfit = true;
                player_outfit_ext_set_negotiated(supports_player_outfit);
                bool supports_pie_menu = false;
                for(int k = 0; k < p->length; k++)
                        if(p->entries[k].id == PIE_MENU_EXT_ID && p->entries[k].version >= 1)
                                supports_pie_menu = true;
                bool supports_edit_mode = false;
                for(int k = 0; k < p->length; k++)
                        if(p->entries[k].id == EDIT_MODE_EXT_ID && p->entries[k].version >= 1)
                                supports_edit_mode = true;
                edit_mode_set_negotiated(supports_edit_mode);
                /* Damage Markers: the server reports the damage it applied, so
                   the client stops estimating it from the weapon table. */
                bool supports_damage_markers = false;
                for(int k = 0; k < p->length; k++)
                        if(p->entries[k].id == EXT_DAMAGE_MARKERS && p->entries[k].version >= 1)
                                supports_damage_markers = true;
                damagenumbers_set_server_authoritative(supports_damage_markers);
                pie_menu_ext_set_negotiated(supports_pie_menu);
                /* Client Key: only claim it when the player allows it, so a
                   server that logs the extension sees the truth. */
                bool supports_client_key = false;
                for(int k = 0; k < p->length; k++)
                        if(p->entries[k].id == EXT_CLIENT_KEY && p->entries[k].version >= 1)
                                supports_client_key = client_key_enabled();
                client_key_set_negotiated(supports_client_key);
                bool supports_daytime_weather = false;
                for(int k = 0; k < p->length; k++)
                        if(p->entries[k].id == EXT_DAYTIME_WEATHER
                           && p->entries[k].version >= DAYTIME_WEATHER_VERSION)
                                supports_daytime_weather = true;
                daytime_weather_set_negotiated(supports_daytime_weather);
                /* Smoke: claim only what this module parses, and only
                   when the player turns the extension on. */
                bool supports_smoke = false;
                for(int k = 0; k < p->length; k++)
                        if(p->entries[k].id == SMOKE_EXT_ID
                           && p->entries[k].version >= SMOKE_MINIMUM_VERSION)
                                supports_smoke = settings.smoke_extension != 0;
                smoke_ext_set_negotiated(supports_smoke);
                struct PacketExtInfo reply;
                reply.length = 4 + (supports_teamplay ? 1 : 0) + (supports_flashlight ? 1 : 0)
                        + (supports_player_outfit ? 1 : 0) + (supports_pie_menu ? 1 : 0)
                        + (supports_edit_mode ? 1 : 0) + (supports_ngmap ? 1 : 0)
                        + (supports_damage_markers ? 1 : 0) + (supports_client_key ? 1 : 0)
                        + (supports_daytime_weather ? 1 : 0) + (supports_smoke ? 1 : 0) + (supports_vr_presence ? 1 : 0);
                reply.entries[0] = (struct PacketExtInfoEntry) {
                        .id = EXT_PLAYER_PROPERTIES,
                        .version = 1,
                };
                reply.entries[1] = (struct PacketExtInfoEntry) {
                        .id = EXT_256PLAYERS,
                        .version = 1,
                };
                reply.entries[2] = (struct PacketExtInfoEntry) {
                        .id = EXT_MESSAGES,
                        .version = 1,
                };
                reply.entries[3] = (struct PacketExtInfoEntry) {
                        .id = EXT_KICKREASON,
                        .version = 1,
                };
                int next_entry = 4;
                if(supports_teamplay)
                        reply.entries[next_entry++] = (struct PacketExtInfoEntry){ TEAMPLAY_EXTENSION_ID, 1 };
                if(supports_flashlight)
                        reply.entries[next_entry++] = (struct PacketExtInfoEntry){ FLASHLIGHT_EXT_ID, 1 };
                if(supports_player_outfit)
                        reply.entries[next_entry++] = (struct PacketExtInfoEntry){ EXT_PLAYER_OUTFIT, 1 };
                /* Pie Menu v1: the client implements the head of the still-open
                   PR #11, so it answers with the v1 it implements. */
                if(supports_pie_menu)
                        reply.entries[next_entry++] = (struct PacketExtInfoEntry){ PIE_MENU_EXT_ID, 1 };
                if(supports_edit_mode)
                        reply.entries[next_entry++] = (struct PacketExtInfoEntry){ EDIT_MODE_EXT_ID, EDIT_MODE_VERSION };
                if(supports_damage_markers)
                        reply.entries[next_entry++] = (struct PacketExtInfoEntry){ EXT_DAMAGE_MARKERS, 1 };
                if(supports_client_key)
                        reply.entries[next_entry++] = (struct PacketExtInfoEntry){ EXT_CLIENT_KEY, 1 };
                if(supports_daytime_weather)
                        reply.entries[next_entry++] =
                                (struct PacketExtInfoEntry){ EXT_DAYTIME_WEATHER, DAYTIME_WEATHER_VERSION };
                if(supports_smoke)
                        reply.entries[next_entry++] =
                                (struct PacketExtInfoEntry){ SMOKE_EXT_ID, SMOKE_IMPLEMENTED_VERSION };
                if(supports_vr_presence)
                        reply.entries[next_entry++] = (struct PacketExtInfoEntry){ VR_PRESENCE_EXT_ID, 1 };
                if(supports_ngmap)
                        reply.entries[next_entry++] = (struct PacketExtInfoEntry){ EXT_NGMAP, 1 };
                network_send(PACKET_EXTINFO_ID, &reply, reply.length * sizeof(struct PacketExtInfoEntry) + 1);
        }
}

void read_PacketPlayerProperties(void* data, int len) {
        if(!data || len < 1) return;
        struct PacketPlayerProperties* p = (struct PacketPlayerProperties*)data;

        if(p->player_id >= PLAYERS_MAX) return;

        if(len >= (int)sizeof(struct PacketPlayerProperties) && p->subID == 0) {
                players[p->player_id].ammo = p->ammo_clip;
                players[p->player_id].ammo_reserved = p->ammo_reserved;
                players[p->player_id].score = p->score;

                if(p->player_id == local_player_id) {
                        local_player_health = p->health;
                        local_player_blocks = p->blocks;
                        local_player_grenades = p->grenades;
                        local_player_ammo = p->ammo_clip;
                        local_player_ammo_reserved = p->ammo_reserved;
                }
        }
}

void network_updateColor() {
        struct PacketSetColor c;
        c.player_id = local_player_id;
        c.red = players[local_player_id].block.red;
        c.green = players[local_player_id].block.green;
        c.blue = players[local_player_id].block.blue;
        network_send(PACKET_SETCOLOR_ID, &c, sizeof(c));
}

/* A match joined by its room code (Atyha: WebRTC DataChannels through public Nostr
   relays) instead of an ENet address. The rest of this file does not care: sending,
   receiving and ping go through the three helpers below. */
static int network_room = 0;
static int network_room_wrong_password = 0;

int network_room_needs_password(void) {
        return network_room_wrong_password;
}

#ifdef KS_LOCAL_SERVER
/* The next event of either carrier, in ENet's terms. For a room, a received packet is
   copied into an ENet packet (the callers destroy it) and `peer` of the event is NULL. */
static int network_poll_event(ENetEvent* event) {
        if(!network_room)
                return enet_host_service(client, event, 0) > 0;
        struct transport_event te;
        memset(&te, 0, sizeof te);
        int got_te = transport_service(&te, 0);
        if(got_te <= 0 || te.type == TRANSPORT_EVENT_NONE)
                return 0;
        memset(event, 0, sizeof *event);
        switch(te.type) {
                case TRANSPORT_EVENT_CONNECT: event->type = ENET_EVENT_TYPE_CONNECT; break;
                case TRANSPORT_EVENT_RECEIVE:
                        event->type = ENET_EVENT_TYPE_RECEIVE;
                        event->packet = enet_packet_create(te.data, te.length, ENET_PACKET_FLAG_RELIABLE);
                        break;
                default:
                        event->type = ENET_EVENT_TYPE_DISCONNECT;
                        event->data = te.reason;
                        break;
        }
        transport_event_done(&te);
        if(event->type == ENET_EVENT_TYPE_RECEIVE && !event->packet)
                return 0;
        return 1;
}
#else
static int network_poll_event(ENetEvent* event) {
        return enet_host_service(client, event, 0) > 0;
}
#endif

#define NETWORK_SEND_MAX_BODY 511
static void network_send_flags(int id, void* data, int len, enet_uint32 flags) {
        if(len < 0 || len > NETWORK_SEND_MAX_BODY || (len && !data) || id < 0 || id > 255) {
                log_warn("Refusing packet id %d with length %d", id, len);
                return;
        }
        if(demo_is_playing() || !network_connected || (!peer && !network_room)) return;
        unsigned char tmp[NETWORK_SEND_MAX_BODY + 1];
        tmp[0] = (unsigned char)id;
        if(len) memcpy(tmp + 1, data, (size_t)len);
#ifdef KS_LOCAL_SERVER
        if(network_room) {
                int reliable = (flags & ENET_PACKET_FLAG_RELIABLE) != 0;
                /* channel 0 is reliable and ordered, channel 1 unreliable */
                transport_send(reliable ? 0 : 1, tmp, (size_t)len + 1, reliable);
                if(network_stats[0].outgoing > INT_MAX - (len + 1))
                        network_stats[0].outgoing = INT_MAX;
                else
                        network_stats[0].outgoing += len + 1;
                return;
        }
#endif
        ENetPacket* packet = enet_packet_create(tmp, (size_t)len + 1, flags);
        if(!packet) {
                log_error("Unable to allocate outgoing packet");
                return;
        }
        if(enet_peer_send(peer, 0, packet) < 0) {
                enet_packet_destroy(packet);
                return;
        }
        if(network_stats[0].outgoing > INT_MAX - (len + 1))
                network_stats[0].outgoing = INT_MAX;
        else
                network_stats[0].outgoing += len + 1;
}

static void network_note_glowing_build(int id, const void* data, int len) {
        if(!network_connected || demo_is_playing() || !glowing_blocks_placement_enabled())
                return;

        uint32_t color = players[local_player_id].block.red
                | (players[local_player_id].block.green << 8)
                | (players[local_player_id].block.blue << 16);
        if(id == PACKET_BLOCKACTION_ID && len >= (int)sizeof(struct PacketBlockAction)) {
                const struct PacketBlockAction* action = data;
                if(action->player_id == local_player_id && action->action_type == ACTION_BUILD)
                        glowing_blocks_note_local_build(action->x, 63 - action->z, action->y, color);
        } else if(id == PACKET_BLOCKLINE_ID && len >= (int)sizeof(struct PacketBlockLine)) {
                const struct PacketBlockLine* line = data;
                if(line->player_id != local_player_id)
                        return;
                struct Point blocks[64];
                int count = map_cube_line(line->sx, line->sy, line->sz,
                                          line->ex, line->ey, line->ez, blocks);
                for(int i = 0; i < count; i++)
                        glowing_blocks_note_local_build(blocks[i].x, 63 - blocks[i].z, blocks[i].y, color);
        }
}

/* Queue the current input and selected tool before a block packet. All are
   reliable on the same channel, so jump/tool changes cannot be overtaken by
   the immediate build flush. Do not alter position-report rate limits. */
void network_sync_build_state(void) {
        if(!network_connected || !network_logged_in || demo_is_playing() || local_player_id == PLAYER_ID_SERVER) return;
        struct Player* p = &players[local_player_id];
        if(p->input.keys.packed != network_keys_last) {
                struct PacketInputData in = {0};
                in.player_id = local_player_id;
                in.keys = p->input.keys.packed;
                network_send_flags(PACKET_INPUTDATA_ID, &in, sizeof(in), ENET_PACKET_FLAG_RELIABLE);
                network_keys_last = p->input.keys.packed;
        }
        if(p->held_item != network_tool_last) {
                struct PacketSetTool t = {0};
                t.player_id = local_player_id;
                t.tool = p->held_item;
                network_send_flags(PACKET_SETTOOL_ID, &t, sizeof(t), ENET_PACKET_FLAG_RELIABLE);
                network_tool_last = p->held_item;
        }
}

void network_send(int id, void* data, int len) {
        if(len < 0 || len > NETWORK_SEND_MAX_BODY || (len && !data) || id < 0 || id > 255) {
                log_warn("Refusing packet id %d with length %d", id, len);
                return;
        }
        network_note_glowing_build(id, data, len);
        network_send_flags(id, data, len, ENET_PACKET_FLAG_RELIABLE);
        /* A mouse press is dispatched after the frame's normal network_update.
           Send builds now instead of holding them for another frame; the
           server remains authoritative over whether the block was accepted. */
        if(network_connected && !demo_is_playing()
           && id == PACKET_BLOCKACTION_ID && len >= (int)sizeof(struct PacketBlockAction)
           && ((const struct PacketBlockAction*)data)->action_type == ACTION_BUILD)
                if(client) enet_host_flush(client); /* a room has no ENet host */
}

/* UTF-8 Chat (aosprotocol extensions/utf-8-chat.md): a Chat Message whose body
   starts with 0xff is UTF-8, and one without the prefix is Code Page 437. Only
   printable ASCII means the same in both, so a line that is all printable ASCII
   goes out bare and anything else carries the prefix; that keeps a plain
   "/command arg" exactly as the server's command parser expects it. */
void network_send_chat(unsigned char chat_type, const char* text) {
        unsigned char packet[2 + sizeof(((struct PacketChatMessage*)0)->message)];
        if(!text) text = "";
        /* The Tower Defense presentation: /tips raises the mode's page
           and never reaches the wire. */
        if(smoke_ext_intro_intercept_chat(text)) return;
        size_t length = strlen(text);
        /* The message field holds the prefix, the body and its terminator. */
        const size_t capacity = sizeof(((struct PacketChatMessage*)0)->message) - 1;
        if(length > capacity) length = capacity;
        bool prefix = !charset_is_printable_ascii(text, length);
        if(prefix && length == capacity) length = capacity - 1;
        size_t offset = 0;
        packet[offset++] = local_player_id;
        packet[offset++] = chat_type;
        if(prefix)
                packet[offset++] = CHARSET_UTF8_PREFIX;
        memcpy(packet + offset, text, length);
        offset += length;
        packet[offset++] = 0;
        network_send(PACKET_CHATMESSAGE_ID, packet, (int)offset);
}

unsigned int network_ping() {
#ifdef KS_LOCAL_SERVER
        if(network_room)
                return network_connected ? transport_rtt() : 0;
#endif
        return network_connected && peer ? peer->roundTripTime : 0;
}

static void network_free_map_transfer(void) {
        if(compressed_chunk_data) {
                free(compressed_chunk_data);
                compressed_chunk_data = NULL;
        }
        compressed_chunk_data_size = 0;
        compressed_chunk_data_offset = 0;
        compressed_chunk_data_estimate = 0;
        network_map_transfer = 0;
        network_map_transfer_end = 0;
}

void network_disconnect() {
        player_cancel_pending_block();
        if(compressed_chunk_data) {
                free(compressed_chunk_data);
                compressed_chunk_data = NULL;
        }
        compressed_chunk_data_size = 0;
        compressed_chunk_data_offset = 0;
        compressed_chunk_data_estimate = 0;
        network_map_transfer = 0;
        network_map_transfer_end = 0;
        teamplay_reset_connection();
        daytime_weather_reset_connection();
        flashlight_ext_reset_connection();
        flashlight_glare_reset();
        edit_mode_reset_connection();
        duststorm_reset();
        snowstorm_reset();
        vr_presence_ext_reset_connection();
        pie_menu_ext_reset_connection();
        smoke_ext_reset_connection();
        damagenumbers_set_server_authoritative(false);
        player_outfit_ext_set_negotiated(false);
        player_outfit_ext_reset_map();
        client_key_reset_connection();
        lighting_flashlight_reset();
        glowing_blocks_clear();
        if(demo_is_playing()) {
                demo_playback_close();
                return;
        }
        /* A recording belongs to the connection being torn down; close it so
           the tail is flushed and the handle doesn't leak. network_connect
           would otherwise truncate it on the next recording. */
        demo_stop_record();
        player_stats_reset();
        if(network_connected) {
                if(peer) enet_peer_disconnect(peer, 0);
#ifdef KS_LOCAL_SERVER
                if(network_room) {
                        transport_disconnect_now(0);
                        transport_reset();
                        network_room = 0;
                }
#endif
                network_connected = 0;
                network_logged_in = 0;
                network_map_transfer_end = 0;
                /* REMARK - A DISCONNECTED CLIENT IS NEVER IN A MAP
                   TRANSFER (read this before changing it):
                   The map-transfer flag drives the loading screen, and the
                   loading screen is what the map load is drawn on. If the
                   flag outlives the connection, the client keeps wearing
                   the loading screen with no server behind it - and the
                   backdrop that goes with it - and the world is never
                   drawn again. A join that was cancelled with Escape, and
                   a transfer that raced a disconnect, both ended here with
                   the flag still set. Clear it with the connection. */
                network_map_transfer = 0;
                player_clear_corpses();
                bloodmarks_clear();
                damagenumbers_clear();
                /* Belt-and-braces: the live chat ring belongs to the just-closed
                   session. server_c also calls chat_clear on the next connect,
                   but clearing here too prevents any UI that runs in the
                   disconnected interval (or a reconnect that bypasses server_c)
                   from showing the previous server's messages. */
                chat_clear(0);
                chat_clear(1);

                ENetEvent event;
                while(client && peer && enet_host_service(client, &event, 3000) > 0) {
                        switch(event.type) {
                                case ENET_EVENT_TYPE_RECEIVE: enet_packet_destroy(event.packet); break;
                                case ENET_EVENT_TYPE_DISCONNECT:
                                        enet_host_destroy(client);
                                        client = NULL;
                                        peer = NULL;
                                        return;
                        }
                }

        }
        if(peer) enet_peer_reset(peer);
        if(client) enet_host_destroy(client);
        client = NULL;
        peer = NULL;
}

int network_connect_sub(char* ip, int port, int version) {
        ENetAddress address;
        ENetEvent event;
        network_init_host();
        if(!client) return 0;
        enet_address_set_host(&address, ip);
        address.port = port;
        peer = enet_host_connect(client, &address, 1, version);
        network_logged_in = 0;
        *network_custom_reason = 0;
        memset(network_stats, 0, sizeof(struct network_stat) * 40);
        if(peer == NULL)
                return 0;
        if(enet_host_service(client, &event, 2500) > 0 && event.type == ENET_EVENT_TYPE_CONNECT) {
                network_received_packets = 0;
                network_connected = 1;
                network_protocol_version = version;
                /* The demo header was written before the version was known;
                   stamp it now so external tools decode WorldUpdates right. */
                demo_set_protocol_version(version);
                strncpy(network_current_ip, ip, sizeof(network_current_ip) - 1);
                network_current_ip[sizeof(network_current_ip) - 1] = 0;
                network_current_port = port;
                /* Client keys are per server address so two servers cannot
                   recognise the same player by comparing public keys. */
                char client_key_address[CLIENT_KEY_ADDRESS_LEN + 16];
                snprintf(client_key_address, sizeof client_key_address, "%s:%i", ip, port);
                client_key_set_server(client_key_address);
                log_debug("Connected to %s:%i (version %i)", ip, port, version);

                float start = window_time();
                while(window_time() - start < 1.0F) { // listen connection for 1s, check if server disconnects
                        if(settings.net_early_opt) network_service();
                        if(!network_connected || !network_update()) {
                                if(peer) enet_peer_reset(peer);
                                return 0;
                        }
                }
                return 1;
        }
        chat_showpopup("No response", 3.0F, rgb(255, 0, 0));
        log_debug("Connection to %s:%i failed: no response from server", ip, port);
        enet_peer_reset(peer);
        return 0;
}

int network_connect(char* ip, int port) {
        if(!network_connected) network_free_map_transfer();
        teamplay_reset_connection();
        daytime_weather_reset_connection();
        flashlight_ext_reset_connection();
        flashlight_glare_reset();
        edit_mode_reset_connection();
        duststorm_reset();
        snowstorm_reset();
        vr_presence_ext_reset_connection();
        pie_menu_ext_reset_connection();
        smoke_ext_reset_connection();
        damagenumbers_set_server_authoritative(false);
        player_outfit_ext_set_negotiated(false);
        player_outfit_ext_reset_map();
        client_key_reset_connection();
        log_info("Connecting to %s at port %i", ip, port);
        if(network_connected) {
                network_disconnect();
        }
        /* A new attempt starts from a clean slate: a previous attempt may
           have left a map transfer running (the flag is set when the
           server's map starts and is cleared when the connection goes),
           and a stale flag would put the loading screen up over a
           connection that has not even started yet. */
        network_map_transfer = 0;
        network_map_transfer_end = 0;
        /* A connection attempt begins a fresh client-side lighting session,
           including retries that never get far enough to receive a map. */
        glowing_blocks_clear();
        if(settings.auto_demo_recording) {
                demo_start_record();
        }
        if(network_connect_sub(ip, port, VERSION_075)) {
                return 1;
        }
        if(network_connect_sub(ip, port, VERSION_076)) {
                return 1;
        }
        network_connected = 0;
        if(settings.auto_demo_recording) {
                demo_stop_record();
        }
        return 0;
}

#ifdef KS_LOCAL_SERVER
static int network_connect_room_sub(const char* code, const char* password, int version) {
        ngnet_endpoint_t endpoint;
        memset(&endpoint, 0, sizeof endpoint);
        endpoint.join_code = code;
        endpoint.password = password;
        network_logged_in = 0;
        *network_custom_reason = 0;
        memset(network_stats, 0, sizeof(struct network_stat) * 40);
        network_room_wrong_password = 0;

        transport_init();
        if(!transport_use_webrtc()) {
                chat_showpopup("This build cannot join rooms by code", 4.0F, rgb(255, 0, 0));
                return 0;
        }
        if(transport_connect_endpoint(&endpoint, NGNET_CHANNELS, (uint32_t)version) <= 0) {
                chat_showpopup(transport_error(), 4.0F, rgb(255, 0, 0));
                log_info("Room %s: %s", code, transport_error());
                return 0;
        }
        /* WebRTC walks the relays, ICE and DTLS: seconds, not ENet's handshake */
        float start = window_time();
        float wait = transport_connect_wait();
        int connected = 0;
        while(window_time() - start < wait) {
                struct transport_event te;
                memset(&te, 0, sizeof te);
                int got = transport_service(&te, 50);
                int type = got > 0 ? te.type : TRANSPORT_EVENT_NONE;
                if(got > 0)
                        transport_event_done(&te);
                if(type == TRANSPORT_EVENT_CONNECT) {
                        connected = 1;
                        break;
                }
                if(type == TRANSPORT_EVENT_DISCONNECT)
                        break;
                if(transport_error_code() != NGNET_ERR_NONE)
                        break;
        }
        if(!connected) {
                network_room_wrong_password = transport_error_code() == NGNET_ERR_WRONG_PASSWORD;
                if(!network_room_wrong_password)
                        chat_showpopup(transport_error()[0] ? transport_error() : "No response", 4.0F, rgb(255, 0, 0));
                log_info("Room %s failed: %s", code, transport_error());
                transport_reset();
                return 0;
        }

        network_room = 1;
        network_received_packets = 0;
        network_connected = 1;
        network_protocol_version = version;
        demo_set_protocol_version(version);
        snprintf(network_current_ip, sizeof(network_current_ip), "%s", code);
        network_current_port = 0;
        char client_key_address[CLIENT_KEY_ADDRESS_LEN + 16];
        snprintf(client_key_address, sizeof client_key_address, "room:%s", code);
        client_key_set_server(client_key_address);
        log_info("Joined room %s (version %i)", code, version);

        float listen_start = window_time();
        while(window_time() - listen_start < 1.0F) { /* a server that refuses the version says so at once */
                if(settings.net_early_opt) network_service();
                if(!network_connected || !network_update()) {
                        network_room = 0;
                        transport_reset();
                        return 0;
                }
        }
        return 1;
}

/* A friend's match by its room code ("HK4M-7TRW"), with the room's password when it has
   one. network_room_needs_password() says the password was missing or wrong. */
int network_connect_room(const char* code, const char* password) {
        if(!network_connected) network_free_map_transfer();
        teamplay_reset_connection();
        daytime_weather_reset_connection();
        flashlight_ext_reset_connection();
        flashlight_glare_reset();
        edit_mode_reset_connection();
        duststorm_reset();
        snowstorm_reset();
        vr_presence_ext_reset_connection();
        pie_menu_ext_reset_connection();
        smoke_ext_reset_connection();
        damagenumbers_set_server_authoritative(false);
        player_outfit_ext_set_negotiated(false);
        player_outfit_ext_reset_map();
        client_key_reset_connection();
        log_info("Joining room %s", code);
        if(network_connected)
                network_disconnect();
        glowing_blocks_clear();
        if(settings.auto_demo_recording)
                demo_start_record();
        if(network_connect_room_sub(code, password, VERSION_075))
                return 1;
        if(!network_room_wrong_password && network_connect_room_sub(code, password, VERSION_076))
                return 1;
        network_connected = 0;
        if(settings.auto_demo_recording)
                demo_stop_record();
        return 0;
}

/* "HK4M-7TRW" or "HK4M-7TRW/password"; the code in code_out (9 bytes), the password in
   password_out (password_size bytes, "" when none). */
int network_room_parse(const char* text, char* code_out, char* password_out, size_t password_size) {
        if(!text) return 0;
        char head[64];
        const char* slash = strchr(text, '/');
        size_t n = slash ? (size_t)(slash - text) : strlen(text);
        if(n == 0 || n >= sizeof head) return 0;
        memcpy(head, text, n);
        head[n] = 0;
        if(strncmp(head, "aos://", 6) == 0) return 0;
        char canon[16];
        if(!p2p_code_norm(head, canon, sizeof canon)) return 0;
        snprintf(code_out, 9 + 1, "%.4s-%.4s", canon, canon + 4);
        snprintf(password_out, password_size, "%s", slash ? slash + 1 : "");
        return 1;
}
#endif

#ifndef KS_LOCAL_SERVER
/* a build without the local server has no rooms either */
int network_connect_room(const char* code, const char* password) { (void)code; (void)password; return 0; }
int network_room_parse(const char* text, char* code_out, char* password_out, size_t password_size) {
        (void)text; (void)code_out; (void)password_out; (void)password_size;
        return 0;
}
#endif

int network_identifier_split(const char* addr, char* ip_out, int* port_out) {
        if(!addr || strncmp(addr, "aos://", 6) != 0 || !ip_out || !port_out)
                return 0;
        const char* ip_start = addr + 6;
        const char* port_start = strchr(ip_start, ':');
        if(port_start) {
                char* end;
                unsigned long port = strtoul(port_start + 1, &end, 10);
                if(end == port_start + 1 || *end || port == 0 || port > 65535)
                        return 0;
                *port_out = (int)port;
        } else {
                *port_out = 32887;
        }

        /* Determine the raw IP substring length (without port suffix) so we
           can bound the copy into ip_out. Callers pass a 32-byte buffer; a
           malicious server-list entry with a long dotted string used to
           overflow it via strcpy. */
        size_t ip_len = port_start ? (size_t)(port_start - ip_start) : strlen(ip_start);
        if(ip_len == 0 || ip_len >= 32)
                return 0;

        if(memchr(ip_start, '.', ip_len)) {
                memcpy(ip_out, ip_start, ip_len);
                ip_out[ip_len] = 0;
        } else {
                char number[32];
                memcpy(number, ip_start, ip_len);
                number[ip_len] = 0;
                char* end;
                errno = 0;
                unsigned long value = strtoul(number, &end, 10);
                if(errno == ERANGE || end == number || *end || number[0] == '-' || value > UINT32_MAX)
                        return 0;
                uint32_t ip = (uint32_t)value;
                snprintf(ip_out, 32, "%u.%u.%u.%u", ip & 255, (ip >> 8) & 255, (ip >> 16) & 255, (ip >> 24) & 255);
        }

        return 1;
}

int network_connect_string(const char* addr) {
        char ip[32];
        int port;
        if(!network_identifier_split(addr, ip, &port))
                return 0;
        return network_connect(ip, port);
}

/* Processes all pending incoming ENet events. Extracted so the main loop
   can service the network at frame start (before physics/input) in
   addition to the regular end-of-frame network_update call. No-op when
   not connected or while a demo replays (demo feeds packets itself). */
void network_service(void) {
        if(!network_connected || demo_is_playing())
                return;

        ENetEvent event;
        while(network_poll_event(&event)) {
                switch(event.type) {
                        case ENET_EVENT_TYPE_RECEIVE: {
                                /* Defensive: enet should never deliver a 0-length packet,
                                   but if it does, dataLength-1 underflows to SIZE_MAX
                                   and the handler thinks it has a huge buffer. */
                                if(event.packet->dataLength < 1 || event.packet->dataLength - 1 > INT_MAX) {
                                        enet_packet_destroy(event.packet);
                                        break;
                                }
                                if(event.packet->dataLength > (size_t)(INT_MAX - network_stats[0].ingoing))
                                        network_stats[0].ingoing = INT_MAX;
                                else
                                        network_stats[0].ingoing += (int)event.packet->dataLength;
                                int id = event.packet->data[0];
                                if(packets[id]) {
                                        log_debug("Packet id %i", id);
                                        packets[id](event.packet->data + 1, (int)(event.packet->dataLength - 1));
                                } else {
                                        log_error("Invalid packet id %i, length: %i", id, (int)event.packet->dataLength - 1);
                                }
                                register_demo_packet(event.packet);
                                /* A just-recorded StateData means ExtInfo has
                                   been processed: deliver the synthesized
                                   initial-state packets right after it. */
                                if (id == PACKET_STATEDATA_ID)
                                        demo_record_initial_state();
                                network_received_packets++;
                                enet_packet_destroy(event.packet);
                                break;
                        }
                        case ENET_EVENT_TYPE_DISCONNECT:
                                // In case we're disconnected for using the wrong protocol, don't return to HUD just yet
                                // unless a KickReason message already supplied a readable reason.
                                if(event.data != 3 || *network_custom_reason) {
                                        hud_change(&hud_serverlist);
                                        chat_showpopup(network_reason_disconnect(event.data), 10.0F, rgb(255, 0, 0));
                                }

                                log_error("server disconnected! reason: %s", network_reason_disconnect(event.data));
                                if(event.peer) event.peer->data = NULL;
#ifdef KS_LOCAL_SERVER
                                if(network_room) {
                                        /* the room's own words: wrong password, the host refused... */
                                        transport_reset();
                                        network_room = 0;
                                }
#endif
                                network_connected = 0;
                                network_logged_in = 0;
                                network_map_transfer_end = 0;
                                /* The loading screen belongs to the map
                                   transfer, and the transfer belongs to
                                   this connection: with the connection
                                   gone, the flag goes with it. */
                                if(compressed_chunk_data) {
                                        free(compressed_chunk_data);
                                        compressed_chunk_data = NULL;
                                }
                                compressed_chunk_data_size = 0;
                                compressed_chunk_data_offset = 0;
                                compressed_chunk_data_estimate = 0;
                                network_map_transfer = 0;
                                demo_stop_record();
                                teamplay_reset_connection();
                                daytime_weather_reset_connection();
                                flashlight_ext_reset_connection();
                                flashlight_glare_reset();
                                edit_mode_reset_connection();
                                duststorm_reset();
                                snowstorm_reset();
                                vr_presence_ext_reset_connection();
                                pie_menu_ext_reset_connection();
                                smoke_ext_reset_connection();
        damagenumbers_set_server_authoritative(false);
                                player_outfit_ext_set_negotiated(false);
                                player_outfit_ext_reset_map();
                                client_key_reset_connection();
                                lighting_flashlight_reset();
                                glowing_blocks_clear();
                                player_clear_corpses();
                                bloodmarks_clear();
                                damagenumbers_clear();
                                return;
                }
        }
}

int network_update() {
        if(demo_is_playing()) {
                demo_playback_update();
                chunk_queue_blocks();
                return 1;
        }
        if(network_connected) {
                if(window_time() - network_stats_last >= 1.0F) {
                        for(int k = 39; k > 0; k--)
                                network_stats[k] = network_stats[k - 1];
                        network_stats[0].ingoing = 0;
                        network_stats[0].outgoing = 0;
                        network_stats[0].avg_ping = network_ping();
                        network_stats_last = window_time();
                }

                /* If the frame already serviced ENet at the start (the
                   low-latency path in main.c), don't immediately poll the
                   socket a second time at the end of the same frame.  At very
                   high FPS that double zero-timeout enet_host_service() call
                   showed up as pure overhead compared with BetterSpades while
                   adding almost no latency benefit. */
                if(!settings.net_early_opt)
                        network_service();
                /* a disconnect processed above clears network_connected;
                   preserve the old early-exit behavior */
                if(!network_connected)
                        return 0;

                if(network_logged_in && local_player_id != PLAYER_ID_SERVER && players[local_player_id].team != TEAM_SPECTATOR && players[local_player_id].alive) {
                        if(players[local_player_id].input.keys.packed != network_keys_last) {
                                struct PacketInputData in;
                                in.player_id = local_player_id;
                                in.keys = players[local_player_id].input.keys.packed;
                                network_send(PACKET_INPUTDATA_ID, &in, sizeof(in));

                                network_keys_last = players[local_player_id].input.keys.packed;
                        }
                        if(players[local_player_id].input.buttons.packed != network_buttons_last
                           && players[local_player_id].input.keys.sprint == 0) {
                                struct PacketWeaponInput in = {0};
                                in.player_id = local_player_id;
                                in.primary = players[local_player_id].input.buttons.lmb;
                                in.secondary = players[local_player_id].input.buttons.rmb;
                                network_send(PACKET_WEAPONINPUT_ID, &in, sizeof(in));

                                network_buttons_last = players[local_player_id].input.buttons.packed;
                        }
                        if(players[local_player_id].held_item != network_tool_last) {
                                struct PacketSetTool t;
                                t.player_id = local_player_id;
                                t.tool = players[local_player_id].held_item;
                                network_send(PACKET_SETTOOL_ID, &t, sizeof(t));

                                network_tool_last = players[local_player_id].held_item;
                        }

                        /* IMPORTANT (verified in pyspades/piqueserver source,
                           MAX_POSITION_RATE = 0.7): PositionData arriving less
                           than 0.7 s after the previous one is rejected by the
                           server AND punished with a rubberband correction,
                           with the rate window restarting on every arrival.
                           The report interval therefore must never go near
                           that floor: ~0.85-0.90 s with jitter (enough margin
                           above 0.7 s even with network timing noise). */
                        static float network_pos_interval = 0.9F;
                        float pos_threshold = settings.net_fast_position ? network_pos_interval : 1.0F;
                        if(window_time() - network_pos_update > pos_threshold
                           && distance3D(network_pos_last.x, network_pos_last.y, network_pos_last.z, players[local_player_id].pos.x,
                                                         players[local_player_id].pos.y, players[local_player_id].pos.z)
                                   > 0.01F) {
                                network_pos_update = window_time();
                                /* 0.85..0.90 s, re-randomized per report */
                                network_pos_interval = 0.85F + 0.05F * ((float)rand() / (float)RAND_MAX);
                                memcpy(&network_pos_last, &players[local_player_id].pos, sizeof(struct Position));
                                struct PacketPositionData pos;
                                pos.x = players[local_player_id].pos.x;
                                pos.y = players[local_player_id].pos.z;
                                pos.z = 63.0F - players[local_player_id].pos.y;
                                network_send(PACKET_POSITIONDATA_ID, &pos, sizeof(pos));
                        }
                        if(window_time() - network_orient_update > (1.0F / 120.0F)
                           && angle3D(network_orient_last.x, network_orient_last.y, network_orient_last.z,
                                                  players[local_player_id].orientation.x, players[local_player_id].orientation.y,
                                                  players[local_player_id].orientation.z)
                                   > 0.5F / 180.0F * PI) {
                                network_orient_update = window_time();
                                memcpy(&network_orient_last, &players[local_player_id].orientation, sizeof(struct Orientation));
                                struct PacketOrientationData orient;
                                orient.x = players[local_player_id].orientation.x;
                                orient.y = players[local_player_id].orientation.z;
                                orient.z = -players[local_player_id].orientation.y;
                                /* Orientation is latest-wins data: sending it
                                   unsequenced (unreliable, drop-old) avoids
                                   reliable-stream stalls on lossy links. The
                                   server itself uses UNSEQUENCED for its
                                   WorldUpdates, so this is fully compatible.
                                   ENET_PACKET_FLAG_UNSEQUENCED is an enum
                                   constant (not a macro) in every ENet since
                                   1.2, so it is always available here. */
                                network_send_flags(PACKET_ORIENTATIONDATA_ID, &orient, sizeof(orient),
                                                   settings.net_unsequenced_orient ? ENET_PACKET_FLAG_UNSEQUENCED
                                                                                   : ENET_PACKET_FLAG_RELIABLE);
                        }
                }

                /* Push outgoing packets onto the socket immediately instead
                   of letting them sit queued until the next frame's service
                   call (up to one full frame of self-inflicted latency on
                   every input/position/orientation change). */
                if(settings.net_early_opt)
                        if(client) enet_host_flush(client); /* a room has no ENet host */
        }

        chunk_queue_blocks();

        return 1;
}

int network_status() {
        return network_connected;
}

static int32_t edit_mode_le32(const uint8_t* p) {
        uint32_t v = (uint32_t)p[0] | ((uint32_t)p[1] << 8)
                   | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
        return (int32_t)v;
}

static void read_PacketBlockBatch(const uint8_t* data, size_t len) {
        if(len < 3 + 12 || data[0] != EDIT_MODE_SUB_BATCH) return;
        size_t blocks_bytes = len - 3;
        if(blocks_bytes % 12 != 0) return;
        int player_id = data[1];
        int action = data[2];
        if(player_id < 0 || player_id >= PLAYER_COUNT_MAX) return;
        if(action != EDIT_MODE_BLOCK_BUILD && action != EDIT_MODE_BLOCK_DESTROY) return;
        bool editing = edit_mode_player(player_id);
        uint32_t color = players[player_id].block.red
                | (players[player_id].block.green << 8)
                | (players[player_id].block.blue << 16);
        for(size_t off = 3; off <= len - 12; off += 12) {
                int x = edit_mode_le32(data + off);
                int y = edit_mode_le32(data + off + 4);
                int z = edit_mode_le32(data + off + 8);
                if(x < 0 || x >= map_size_x || y < 0 || y >= map_size_z
                   || z < 0 || z >= map_size_y) continue;
                int gy = 63 - z;
                if(gy < 1 || gy >= map_size_y) continue; /* z 63 never changes */
                if(action == EDIT_MODE_BLOCK_BUILD) {
                        if(gy == 1 && !editing) continue;
                        if(map_isair(x, gy, y)) {
                                map_set(x, gy, y, color);
                                if(player_id == local_player_id)
                                        glowing_blocks_confirm_local_build(x, gy, y);
                        }
                } else {
                        if(gy == 1 && !editing) continue;
                        map_set(x, gy, y, 0xFFFFFFFF);
                        if(!edit_mode_any()) map_update_physics(x, gy, y);
                }
        }
}

static void read_PacketEditMode(void* data, int len) {
        if(!data || len <= 0 || !edit_mode_negotiated()) return;
        const uint8_t* packet = (const uint8_t*)data;
        if(packet[0] == EDIT_MODE_SUB_STATE)
                edit_mode_receive_state(packet, (size_t)len);
        else if(packet[0] == EDIT_MODE_SUB_BATCH)
                read_PacketBlockBatch(packet, (size_t)len);
}

static void read_PacketFlashlight(void* data, int len) {
        if(len > 0 && data) flashlight_ext_receive(data, (size_t)len);
}

/* VR Presence v1: server to client only. A demo started after the handshake
   has no ExtInfo in it, so playback takes the poses regardless. */
static void read_PacketVRPresence(void* data, int len) {
        if(len > 0 && data)
                vr_presence_ext_receive(data, (size_t)len, game_time(), demo_is_playing());
}

/* Pie Menu v1: server to client only, so this client never sends one. */
static void read_PacketPieMenu(void* data, int len) {
        if(len > 0 && data) pie_menu_ext_receive((const uint8_t*)data, (size_t)len);
}

static void read_PacketSmoke(void* data, int len) {
        if(len > 0 && data) smoke_ext_receive((const uint8_t*)data, (size_t)len);
}

static void read_PacketTeamplay(void* data, int len) {
        if(len <= 0 || !data) return;
        teamplay_receive(data, (size_t)len, demo_is_seeking(),
                         (network_map_transfer && (!demo_is_playing() || !network_map_transfer_end))
                         || (!network_logged_in && !demo_is_playing()));
}

void network_init() {
        daytime_weather_reset_connection();
        player_outfit_ext_set_negotiated(false);
        player_outfit_ext_reset_map();
        enet_initialize();
        network_init_host();

        packets[PACKET_POSITIONDATA_ID] = read_PacketPositionData;
        packets[PACKET_ORIENTATIONDATA_ID] = read_PacketOrientationData;
        packets[PACKET_WORLDUPDATE_ID] = read_PacketWorldUpdate;
        packets[PACKET_INPUTDATA_ID] = read_PacketInputData;
        packets[PACKET_WEAPONINPUT_ID] = read_PacketWeaponInput;
        packets[PACKET_SETHP_ID] = read_PacketSetHP;
        packets[PACKET_GRENADE_ID] = read_PacketGrenade;
        packets[PACKET_SETTOOL_ID] = read_PacketSetTool;
        packets[PACKET_SETCOLOR_ID] = read_PacketSetColor;
        packets[PACKET_EXISTINGPLAYER_ID] = read_PacketExistingPlayer;
        packets[PACKET_SHORTPLAYERDATA_ID] = read_PacketShortPlayerData;
        packets[PACKET_MOVEOBJECT_ID] = read_PacketMoveObject;
        packets[PACKET_CREATEPLAYER_ID] = read_PacketCreatePlayer;
        packets[PACKET_BLOCKACTION_ID] = read_PacketBlockAction;
        packets[PACKET_BLOCKLINE_ID] = read_PacketBlockLine;
        packets[PACKET_STATEDATA_ID] = read_PacketStateData;
        packets[PACKET_KILLACTION_ID] = read_PacketKillAction;
        packets[PACKET_CHATMESSAGE_ID] = read_PacketChatMessage;
        packets[PACKET_DAMAGEMARKER_ID] = read_PacketDamageMarker;
        packets[PACKET_MAPSTART_ID] = read_PacketMapStart;
        packets[PACKET_MAPCHUNK_ID] = read_PacketMapChunk;
        packets[PACKET_PLAYERLEFT_ID] = read_PacketPlayerLeft;
        packets[PACKET_TERRITORYCAPTURE_ID] = read_PacketTerritoryCapture;
        packets[PACKET_PROGRESSBAR_ID] = read_PacketProgressBar;
        packets[PACKET_INTELCAPTURE_ID] = read_PacketIntelCapture;
        packets[PACKET_INTELPICKUP_ID] = read_PacketIntelPickup;
        packets[PACKET_INTELDROP_ID] = read_PacketIntelDrop;
        packets[PACKET_RESTOCK_ID] = read_PacketRestock;
        packets[PACKET_FOGCOLOR_ID] = read_PacketFogColor;
        packets[PACKET_WEAPONRELOAD_ID] = read_PacketWeaponReload;
        // 29
        packets[PACKET_CHANGEWEAPON_ID] = read_PacketChangeWeapon;
        packets[PACKET_HANDSHAKEINIT_ID] = read_PacketHandshakeInit;
        packets[PACKET_VERSIONGET_ID] = read_PacketVersionGet;
        packets[PACKET_EXTINFO_ID] = read_PacketExtInfo;
        packets[TEAMPLAY_PACKET_ID] = read_PacketTeamplay;
        packets[FLASHLIGHT_PACKET_ID] = read_PacketFlashlight;
        packets[PIE_MENU_PACKET_ID] = read_PacketPieMenu;
        packets[EDIT_MODE_PACKET_ID] = read_PacketEditMode;
        packets[VR_PRESENCE_PACKET_ID] = read_PacketVRPresence;
        packets[PACKET_EXT_BASE + EXT_PLAYER_PROPERTIES] = read_PacketPlayerProperties;
        packets[PACKET_EXT_BASE + EXT_PLAYER_OUTFIT] = read_PacketPlayerOutfit;
        packets[PACKET_CLIENT_KEY_ID] = read_PacketClientKey;
        packets[DAYTIME_WEATHER_PACKET_ID] = read_PacketDaytimeWeather;
        packets[SMOKE_PACKET_ID] = read_PacketSmoke;
        packets[PACKET_CRUSH_KICK_ID] = read_PacketCrushKick;
}
