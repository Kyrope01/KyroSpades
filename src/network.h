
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

#ifndef NETWORK_H
#define NETWORK_H
#include <stddef.h>
#include <stdint.h>

#if defined(__amd64__) || defined(__x86_64__)
#define BS_VER_ARCH "x86_64"
#elif defined(__i386__)
#define BS_VER_ARCH "i686"
#elif defined(__aarch64__)
#define BS_VER_ARCH "aarch64"
#elif defined(__arm__)
#define BS_VER_ARCH "armv7"
#else
#define BS_VER_ARCH "unknown"
#endif

#ifdef JENKINS_BUILD
#define BS_VER_INFO BS_VER_ARCH " jenkins/" JENKINS_BUILD
#else
#define BS_VER_INFO BS_VER_ARCH " git/" GIT_COMMIT_HASH
#endif

const char* network_reason_disconnect(int code);

unsigned int network_ping(void);
void network_send(int id, void* data, int len);
void network_sync_build_state(void);
/* Sends a Chat Message carrying `text` as UTF-8: the line goes out as it is
   when it is all printable ASCII and otherwise behind the 0xff prefix of the
   UTF-8 Chat extension, so a server reads the bytes the player typed. */
void network_send_chat(unsigned char chat_type, const char* text);
void network_updateColor(void);
void network_disconnect(void);
int network_identifier_split(const char* addr, char* ip_out, int* port_out);
int network_connect(char* ip, int port);
int network_connect_string(const char* addr);
/* A friend's match by its room code (Atyha); 1 when joined. Needs KS_LOCAL_SERVER. */
int network_connect_room(const char* code, const char* password);
int network_room_parse(const char* text, char* code_out, char* password_out, size_t password_size);
/* the last join failed because the room has another password */
int network_room_needs_password(void);
int network_update(void);
void network_service(void); /* process pending incoming ENet events (frame-start service) */
float network_correction_rate(void); /* adaptive correction-blend decay rate */
int network_status(void);
void network_init(void);

void read_PacketMapChunk(void* data, int len);
void read_PacketChatMessage(void* data, int len);
void read_PacketDamageMarker(void* data, int len);
void read_PacketClientKey(void* data, int len);
void read_PacketBlockAction(void* data, int len);
void read_PacketBlockLine(void* data, int len);
void read_PacketStateData(void* data, int len);
void read_PacketFogColor(void* data, int len);
void read_PacketExistingPlayer(void* data, int len);
void read_PacketCreatePlayer(void* data, int len);
void read_PacketPlayerLeft(void* data, int len);
void read_PacketMapStart(void* data, int len);
void read_PacketWorldUpdate(void* data, int len);
void read_PacketPositionData(void* data, int len);
void read_PacketOrientationData(void* data, int len);
void read_PacketSetColor(void* data, int len);
void read_PacketInputData(void* data, int len);
void read_PacketWeaponInput(void* data, int len);
void read_PacketSetTool(void* data, int len);
void read_PacketKillAction(void* data, int len);
void read_PacketShortPlayerData(void* data, int len);
void read_PacketGrenade(void* data, int len);
void read_PacketSetHP(void* data, int len);
void read_PacketRestock(void* data, int len);
void read_PacketChangeWeapon(void* data, int len);
void read_PacketWeaponReload(void* data, int len);
void read_PacketMoveObject(void* data, int len);
void read_PacketIntelCapture(void* data, int len);
void read_PacketIntelDrop(void* data, int len);
void read_PacketIntelPickup(void* data, int len);
void read_PacketTerritoryCapture(void* data, int len);
void read_PacketProgressBar(void* data, int len);
void read_PacketHandshakeInit(void* data, int len);
void read_PacketVersionGet(void* data, int len);

extern void (*packets[256])(void* data, int len);
extern int network_connected;
/* Protocol version the current connection negotiated: VERSION_075 or
   VERSION_076. Set when the connect attempt succeeds; used to pick the
   WorldUpdate layout and stamped into the demo header. */
extern int network_protocol_version;
extern int network_logged_in;
extern char network_current_ip[64];
extern int  network_current_port;
extern int network_map_transfer;
extern int network_map_transfer_end;
extern int network_received_packets;

extern float network_pos_update;
extern float network_orient_update;
extern unsigned char network_keys_last;
extern unsigned char network_buttons_last;
extern unsigned char network_tool_last;

#define VERSION_075 3
#define VERSION_076 4

extern void* compressed_chunk_data;
extern int compressed_chunk_data_size;
extern int compressed_chunk_data_offset;
extern int compressed_chunk_data_estimate;

extern struct network_stat {
	int outgoing;
	int ingoing;
	int avg_ping;
} network_stats[40];

extern float network_stats_last;

#pragma pack(push, 1)

#define PACKET_HANDSHAKEINIT_ID 31
struct PacketHandshakeInit {
	int challenge;
};

#define PACKET_HANDSHAKERETURN_ID 32
struct PacketHandshakeReturn {
	int challenge;
};

#define PACKET_VERSIONGET_ID 33

#define PACKET_VERSIONSEND_ID 34
struct PacketVersionSend {
	unsigned char client;
	unsigned char major, minor, revision;
	char operatingsystem[64];
};

#define PACKET_MAPCHUNK_ID 19

#define PACKET_POSITIONDATA_ID 0
struct PacketPositionData {
	float x, y, z;
};

#define PACKET_ORIENTATIONDATA_ID 1
struct PacketOrientationData {
	float x, y, z;
};

#define PACKET_WORLDUPDATE_ID 2
struct PacketWorldUpdate075 {
	float x, y, z;
	float ox, oy, oz;
};

struct PacketWorldUpdate076 {
	unsigned char player_id;
	float x, y, z;
	float ox, oy, oz;
};

#define PACKET_INPUTDATA_ID 3
struct PacketInputData {
	unsigned char player_id;
	unsigned char keys;
};

#define PACKET_WEAPONINPUT_ID 4
struct PacketWeaponInput {
	unsigned char player_id;
	unsigned char primary : 1;
	unsigned char secondary : 1;
};

#define PACKET_MOVEOBJECT_ID 11
struct PacketMoveObject {
	unsigned char object_id;
	unsigned char team;
	float x, y, z;
};
#define TEAM_1_FLAG 0
#define TEAM_2_FLAG 1
#define TEAM_1_BASE 2
#define TEAM_2_BASE 3

#define PACKET_INTELPICKUP_ID 24
struct PacketIntelPickup {
	unsigned char player_id;
};

#define PACKET_INTELCAPTURE_ID 23
struct PacketIntelCapture {
	unsigned char player_id;
	unsigned char winning;
};

#define PACKET_INTELDROP_ID 25
struct PacketIntelDrop {
	unsigned char player_id;
	float x, y, z;
};

#define PACKET_WEAPONRELOAD_ID 28
struct PacketWeaponReload {
	unsigned char player_id;
	unsigned char ammo;
	unsigned char reserved;
};

#define PACKET_SETHP_ID 5
struct PacketSetHP {
	unsigned char hp;
	unsigned char type;
	float x, y, z;
};
#define DAMAGE_SOURCE_FALL 0
#define DAMAGE_SOURCE_GUN 1

#define PACKET_HIT_ID 5
struct PacketHit {
	unsigned char player_id;
	unsigned char hit_type;
};
#define HITTYPE_TORSO 0
#define HITTYPE_HEAD 1
#define HITTYPE_ARMS 2
#define HITTYPE_LEGS 3
#define HITTYPE_SPADE 4

#define PACKET_KILLACTION_ID 16
struct PacketKillAction {
	unsigned char player_id;
	unsigned char killer_id;
	unsigned char kill_type;
	unsigned char respawn_time;
};
#define KILLTYPE_WEAPON 0
#define KILLTYPE_HEADSHOT 1
#define KILLTYPE_MELEE 2
#define KILLTYPE_GRENADE 3
#define KILLTYPE_FALL 4
#define KILLTYPE_TEAMCHANGE 5
#define KILLTYPE_CLASSCHANGE 6

#define PACKET_RESTOCK_ID 26
struct PacketRestock {
	unsigned char player_id;
};

#define PACKET_GRENADE_ID 6
struct PacketGrenade {
	unsigned char player_id;
	float fuse_length;
	float x, y, z;
	float vx, vy, vz;
};

#define PACKET_MAPSTART_ID 18
struct PacketMapStart075 {
	unsigned int map_size;
};
struct PacketMapStart076 {
	unsigned int map_size;
	unsigned int crc32;
	char map_name[64];
};

#define PACKET_MAPCACHED_ID 31
struct PacketMapCached {
	unsigned char cached;
};

#define PACKET_PLAYERLEFT_ID 20
struct PacketPlayerLeft {
	unsigned char player_id;
};

#define PACKET_EXISTINGPLAYER_ID 9
struct PacketExistingPlayer {
	unsigned char player_id;
	unsigned char team;
	unsigned char weapon;
	unsigned char held_item;
	unsigned int kills;
	unsigned char blue, green, red;
	char name[17];
};
#define WEAPON_RIFLE 0
#define WEAPON_SMG 1
#define WEAPON_SHOTGUN 2

#define PACKET_CREATEPLAYER_ID 12
struct PacketCreatePlayer {
	unsigned char player_id;
	unsigned char weapon;
	unsigned char team;
	float x, y, z;
	char name[17];
};

#define PACKET_BLOCKACTION_ID 13
struct PacketBlockAction {
	unsigned char player_id;
	unsigned char action_type;
	int x, y, z;
};
#define ACTION_BUILD 0
#define ACTION_DESTROY 1
#define ACTION_SPADE 2
#define ACTION_GRENADE 3

#define PACKET_BLOCKLINE_ID 14
struct PacketBlockLine {
	unsigned char player_id;
	int sx, sy, sz;
	int ex, ey, ez;
};

#define PACKET_SETCOLOR_ID 8
struct PacketSetColor {
	unsigned char player_id;
	unsigned char blue, green, red;
};

#define PACKET_SHORTPLAYERDATA_ID 10
struct PacketShortPlayerData {
	unsigned char player_id;
	unsigned char team;
	unsigned char weapon;
};

#define PACKET_SETTOOL_ID 7
struct PacketSetTool {
	unsigned char player_id;
	unsigned char tool;
};
#define TOOL_SPADE 0
#define TOOL_BLOCK 1
#define TOOL_GUN 2
#define TOOL_GRENADE 3

#define PACKET_CHATMESSAGE_ID 17
struct PacketChatMessage {
	unsigned char player_id;
	unsigned char chat_type;
	char message[255];
};
#define CHAT_ALL 0
#define CHAT_TEAM 1
#define CHAT_SYSTEM 2
#define CHAT_BIG 3
#define CHAT_INFO 4
#define CHAT_WARNING 5
#define CHAT_ERROR 6

#define PACKET_FOGCOLOR_ID 27
struct PacketFogColor {
	unsigned char alpha, blue, green, red;
};

#define PACKET_CHANGETEAM_ID 29
struct PacketChangeTeam {
	unsigned char player_id;
	unsigned char team;
};

#define PACKET_CHANGEWEAPON_ID 30
struct PacketChangeWeapon {
	unsigned char player_id;
	unsigned char weapon;
};

#define PACKET_STATEDATA_ID 15
struct PacketStateData {
	unsigned char player_id;
	unsigned char fog_blue, fog_green, fog_red;
	unsigned char team_1_blue, team_1_green, team_1_red;
	unsigned char team_2_blue, team_2_green, team_2_red;
	char team_1_name[10];
	char team_2_name[10];
	unsigned char gamemode;

	union Gamemodes {
		struct GM_CTF {
			unsigned char team_1_score;
			unsigned char team_2_score;
			unsigned char capture_limit;
			/* GameState intel flags, aosprotocol 0.75: bit 0 is set when
			   team 1 is holding an intel, bit 1 when team 2 is. That is the
			   inverse of this client's naming, where team_N_intel means
			   team N's own intel is the one being carried. Reading the raw
			   byte directly is how the client came to draw the intel on the
			   wrong player after joining a game already in progress, so go
			   through the TEAM_n_INTEL_HELD accessors below. */
			unsigned char intels;
			union intel_location {
				struct {
					unsigned char player_id;
					unsigned char padding[11];
				} held;
				struct {
					float x, y, z;
				} dropped;
			} team_1_intel_location;
			union intel_location team_2_intel_location;
			struct {
				float x, y, z;
			} team_1_base;
			struct {
				float x, y, z;
			} team_2_base;
		} ctf;

		struct GM_TC {
			unsigned char territory_count;
			struct {
				float x, y, z;
				unsigned char team;
			} territory[16];
		} tc;
	} gamemode_data;
};

#define HASBIT(value, bit) (((value) >> (bit)) & 1)
#define SETBIT(value, bit) ((value) = (unsigned char)((value) | (1u << (bit))))
#define CLEARBIT(value, bit) ((value) = (unsigned char)((value) & ~(1u << (bit))))

/* Which team is carrying an intel, as the wire encodes it. */
#define TEAM1_HAS_INTEL 0
#define TEAM2_HAS_INTEL 1

/* True while team N's *own* intel is being carried by the enemy -- the
   inverse of the wire bits above, because team 1 carrying an intel means it
   is team 2's intel that is gone. */
#define TEAM_1_INTEL_HELD(ctf) HASBIT((ctf).intels, TEAM2_HAS_INTEL)
#define TEAM_2_INTEL_HELD(ctf) HASBIT((ctf).intels, TEAM1_HAS_INTEL)
#define SET_TEAM_1_INTEL_HELD(ctf, held)                                              \
	do {                                                                              \
		if(held)                                                                      \
			SETBIT((ctf).intels, TEAM2_HAS_INTEL);                                    \
		else                                                                          \
			CLEARBIT((ctf).intels, TEAM2_HAS_INTEL);                                  \
	} while(0)
#define SET_TEAM_2_INTEL_HELD(ctf, held)                                              \
	do {                                                                              \
		if(held)                                                                      \
			SETBIT((ctf).intels, TEAM1_HAS_INTEL);                                    \
		else                                                                          \
			CLEARBIT((ctf).intels, TEAM1_HAS_INTEL);                                  \
	} while(0)

#define PACKET_TERRITORYCAPTURE_ID 21
struct PacketTerritoryCapture {
	unsigned char tent, winning, team;
};

#define PACKET_PROGRESSBAR_ID 22
struct PacketProgressBar {
	unsigned char tent;
	unsigned char team_capturing;
	char rate;
	float progress;
};

/* Damage Markers (aosprotocol extension 0x20): the server sends the player who
   dealt the damage the amount it applied, one packet per hit. The length picks
   the width of the amount: UByte, LE Int16 (a negative value is a heal) or
   LE Int32. */
#define PACKET_DAMAGEMARKER_ID 0x60
#define PACKET_EXTINFO_ID 60
struct PacketExtInfo {
	unsigned char length;
	struct PacketExtInfoEntry {
		unsigned char id;
		unsigned char version;
	} entries[256];
};

struct PacketPlayerProperties {
	uint8_t subID;
	uint8_t player_id;
	uint8_t health;
	uint8_t blocks;
	uint8_t grenades;
	uint8_t ammo_clip;
	uint8_t ammo_reserved;
	uint32_t score;
};

#define PACKET_EXT_BASE 0x40

enum Extension {
	EXT_PLAYER_PROPERTIES = 0x00,
	EXT_256PLAYERS = 0xC0,
	EXT_MESSAGES = 0xC1,
	EXT_KICKREASON = 0xC2,
	EXT_NGMAP = 0xC3,
	EXT_DAMAGE_MARKERS = 0x20,
	EXT_DAYTIME_WEATHER = 0x33,
	EXT_PLAYER_OUTFIT = 0x35,
};

#pragma pack(pop)

#endif
