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

/* The embedded tower defense server, first stone: an in-process host that
   answers the client's own 0.75 parsers, so the Tower Defense screen can
   play its maps without an external XRspades build.

   What it does today: it accepts the loopback join on 127.0.0.1:32890,
   walks the client through the handshake (HandshakeInit, VersionGet), the
   map transfer (MapStart, the zlib stream in MapChunk slices, StateData),
   and the spawn (SetColor + CreatePlayer on the join packet), then stands
   by: the player's own builds come back as the echo the client waits for
   (its local prediction paints nothing on its own), and every other
   packet it sends is read and gracefully shelved. What it does not do
   yet - the core, the horde, the waves, the store, the smoke extension -
   arrives in the next stones, on the wire the XRspades server already
   speaks (Sources/Training at xrs_td), so the client needs no second
   dialect for this one. */

#include <enet/enet.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libdeflate.h"
#include "log.h"
#include "file.h"
#include "player.h"
#include "td_server.h"

#define TD_SERVER_PORT 32890
#define TD_SERVER_MAP_CHUNK 1024
#define TD_SERVER_MAX_NAME 16

/* The one player the mode hosts for now. The field stays a solitaire
   until the coop plumbing fills the second seat. */
static struct {
	unsigned char team;
	unsigned char weapon;
	unsigned char blue, green, red;
	char name[TD_SERVER_MAX_NAME + 1];
	int spawned;
} td_player;

static ENetHost* td_host = NULL;
static ENetPeer* td_peer = NULL;
static pthread_t td_thread;
static volatile int td_running = 0;

/* The hosted map, twice: the raw voxels for the horde's future physics,
   and the zlib stream the client's own loader expects on the wire. */
static unsigned char* td_map_vxl = NULL;
static size_t td_map_vxl_size = 0;
static unsigned char* td_map_zlib = NULL;
static size_t td_map_zlib_size = 0;
static char td_map_path_current[512] = "";

static void td_put_u32le(unsigned char* out, uint32_t v) {
	out[0] = (unsigned char)(v & 0xFF);
	out[1] = (unsigned char)((v >> 8) & 0xFF);
	out[2] = (unsigned char)((v >> 16) & 0xFF);
	out[3] = (unsigned char)((v >> 24) & 0xFF);
}

/* Every packet rides reliable: the handshake and the map cannot stand a
   gap, and the echo packets are few enough that head-of-line blocking is
   a price the mode gladly pays for order. */
static void td_send_raw(const unsigned char* data, size_t len) {
	if(!td_peer || !data || !len)
		return;
	ENetPacket* packet = enet_packet_create(data, len, ENET_PACKET_FLAG_RELIABLE);
	if(packet)
		enet_peer_send(td_peer, 0, packet);
}

/* The map name the client hears at spawn: the file's own name, without
   its folder or its suffix, the same short name the picker shows. */
static void td_send_chat(const char* message) {
	size_t len = message ? strlen(message) : 0;
	if(len > 200)
		len = 200;
	unsigned char buf[256];
	size_t pos = 0;
	buf[pos++] = PACKET_CHATMESSAGE_ID;
	buf[pos++] = PLAYER_ID_SERVER;
	buf[pos++] = CHAT_SYSTEM;
	if(len) {
		memcpy(buf + pos, message, len);
		pos += len;
	}
	td_send_raw(buf, pos);
}

/* The whole map transfer plus the state that ends it, in the order the
   client's readers accept: the start names the stream's size, the
   chunks carry it, and StateData - with the team book and the fog -
   is the packet the client takes as "the map is whole, pick a team". */
static void td_send_map_and_state(void) {
	unsigned char handshake[5];
	handshake[0] = PACKET_HANDSHAKEINIT_ID;
	td_put_u32le(handshake + 1, 0);
	td_send_raw(handshake, sizeof(handshake));

	unsigned char version_get[1] = {PACKET_VERSIONGET_ID};
	td_send_raw(version_get, sizeof(version_get));

	unsigned char map_start[5];
	map_start[0] = PACKET_MAPSTART_ID;
	td_put_u32le(map_start + 1, (uint32_t)td_map_zlib_size);
	td_send_raw(map_start, sizeof(map_start));

	unsigned char chunk[1 + TD_SERVER_MAP_CHUNK];
	size_t offset = 0;
	while(offset < td_map_zlib_size) {
		size_t take = td_map_zlib_size - offset;
		if(take > TD_SERVER_MAP_CHUNK)
			take = TD_SERVER_MAP_CHUNK;
		chunk[0] = PACKET_MAPCHUNK_ID;
		memcpy(chunk + 1, td_map_zlib + offset, take);
		td_send_raw(chunk, 1 + take);
		offset += take;
	}

	/* StateData, CTF flavour: fog, two team book plates, and the union
	   of intel places all zero - the mode's own telling rides the chat,
	   not the intel flags. The header is 31 bytes and the CTF union 52,
	   exactly what the client's size check asks of a CTF server; the
	   buffer counts the packet id byte as well. */
	unsigned char state[1 + 31 + 52];
	size_t pos = 0;
	state[pos++] = PACKET_STATEDATA_ID;
	state[pos++] = 0; /* the local player's id */
	state[pos++] = 157; /* fog: blue, green, red */
	state[pos++] = 194;
	state[pos++] = 239;
	state[pos++] = 0x4F; /* team 1: blue, green, red - the builders' green */
	state[pos++] = 0x9B;
	state[pos++] = 0x30;
	state[pos++] = 0x99; /* team 2: the horde's red */
	state[pos++] = 0x33;
	state[pos++] = 0x33;
	memset(state + pos, 0, 10);
	memcpy(state + pos, "Builders", 8);
	pos += 10;
	memset(state + pos, 0, 10);
	memcpy(state + pos, "Horde", 5);
	pos += 10;
	state[pos++] = GAMEMODE_CTF;
	memset(state + pos, 0, 52); /* scores, intels, bases: nothing held */
	pos += 52;
	td_send_raw(state, pos);

	if(td_host)
		enet_host_flush(td_host);
}

/* The join packet answered: the colour first (the client paints the
   player's own blocks from the server's word, never from its own), then
   the spawn. The spawn stands high in the sky at the map's heart and
   lets gravity seat it: the wire's z is the height flipped, so z=3 is
   four blocks below the top of the sky, above whatever the arena built. */
static void td_spawn(void) {
	unsigned char color[5];
	color[0] = PACKET_SETCOLOR_ID;
	color[1] = 0;
	color[2] = td_player.blue;
	color[3] = td_player.green;
	color[4] = td_player.red;
	td_send_raw(color, sizeof(color));

	unsigned char create[1 + 3 + 12 + TD_SERVER_MAX_NAME + 1];
	size_t pos = 0;
	create[pos++] = PACKET_CREATEPLAYER_ID;
	create[pos++] = 0;
	create[pos++] = td_player.weapon;
	create[pos++] = td_player.team;
	float spawn_x = 256.0F, spawn_y = 256.0F, spawn_z = 3.0F;
	memcpy(create + pos, &spawn_x, sizeof(float));
	pos += sizeof(float);
	memcpy(create + pos, &spawn_y, sizeof(float));
	pos += sizeof(float);
	memcpy(create + pos, &spawn_z, sizeof(float));
	pos += sizeof(float);
	size_t name_len = strlen(td_player.name);
	memcpy(create + pos, td_player.name, name_len);
	pos += name_len;
	create[pos++] = 0;
	td_send_raw(create, pos);

	td_player.spawned = 1;
	if(td_host)
		enet_host_flush(td_host);
}

/* One packet from the client, read and answered. Most of what the client
   says on this wire is its own state - position, aim, input, breathing -
   and the server of this stone keeps it without spending it yet; the
   answers that matter today are the join, the team swap, and the echo
   of every block the player touches, for the client paints its own
   builds only when the server repeats them. */
static void td_handle_packet(const unsigned char* data, size_t len) {
	if(!data || len < 1)
		return;
	switch(data[0]) {
		case PACKET_HANDSHAKERETURN_ID:
		case PACKET_VERSIONSEND_ID:
		case PACKET_MAPCACHED_ID:
		case PACKET_KILLACTION_ID:
			break;
		case PACKET_EXISTINGPLAYER_ID: {
			/* the join (or the respawn): id, team, weapon, held, kills,
			   then the colour, then the variable-length name */
			const size_t header = 1 + 1 + 1 + 1 + 4 + 1 + 1 + 1;
			if(len < 1 + header + 1)
				break;
			const unsigned char* body = data + 1;
			td_player.team = body[1];
			td_player.weapon = body[2] > WEAPON_SHOTGUN ? (unsigned char)WEAPON_RIFLE : body[2];
			/* past the kills (a u32 the stone does not spend yet): the
			   colour the client picked for its own blocks */
			td_player.blue = body[8];
			td_player.green = body[9];
			td_player.red = body[10];
			size_t name_len = len - 1 - header;
			if(name_len > TD_SERVER_MAX_NAME)
				name_len = TD_SERVER_MAX_NAME;
			memcpy(td_player.name, body + header, name_len);
			td_player.name[name_len] = 0;
			td_spawn();
			char welcome[128];
			snprintf(welcome, sizeof(welcome), "The embedded server holds %s. The horde arrives in a later update.", td_player.name);
			td_send_chat(welcome);
			if(td_host)
				enet_host_flush(td_host);
			break;
		}
		case PACKET_CHANGETEAM_ID: {
			/* the seat swap while alive: the client changes teams in-game
			   through this one, and the honest answer is a fresh spawn */
			if(len < 1 + 2)
				break;
			if(!td_player.spawned)
				break;
			td_player.team = data[2];
			td_spawn();
			break;
		}
		case PACKET_BLOCKACTION_ID:
		case PACKET_BLOCKLINE_ID:
			/* the echo: the client's own prediction holds the cost but
			   not the paint, so its builds stand only when repeated
			   back to it. Both readers are idempotent on their map
			   cells, so a repeat of a predicted change is nothing. */
			td_send_raw(data, len);
			if(td_host)
				enet_host_flush(td_host);
			break;
		default:
			/* position, orientation, input, weapon input, tool, colour,
			   grenade, chat, and the rest: read, kept, unanswered - the
			   stones that spend them arrive with the horde */
			break;
	}
}

static void* td_server_thread(void* arg) {
	(void)arg;
	ENetEvent event;
	while(td_running) {
		while(td_running && enet_host_service(td_host, &event, 100) > 0) {
			switch(event.type) {
				case ENET_EVENT_TYPE_CONNECT:
					/* one seat at the table: a second joiner replaces the
					   first rather than standing behind the same peer */
					if(td_peer && td_peer != event.peer)
						enet_peer_reset(td_peer);
					td_peer = event.peer;
					td_player.spawned = 0;
					td_send_map_and_state();
					break;
				case ENET_EVENT_TYPE_RECEIVE:
					td_handle_packet(event.packet->data, event.packet->dataLength);
					enet_packet_destroy(event.packet);
					break;
				case ENET_EVENT_TYPE_DISCONNECT:
					if(td_peer == event.peer)
						td_peer = NULL;
					td_player.spawned = 0;
					break;
				default:
					break;
			}
		}
	}
	return NULL;
}

static void td_release_map(void) {
	free(td_map_vxl);
	td_map_vxl = NULL;
	td_map_vxl_size = 0;
	free(td_map_zlib);
	td_map_zlib = NULL;
	td_map_zlib_size = 0;
	td_map_path_current[0] = 0;
}

int td_server_running(void) {
	return td_running;
}

void td_server_stop(void) {
	if(td_running) {
		td_running = 0;
		pthread_join(td_thread, NULL);
	}
	if(td_host) {
		enet_host_destroy(td_host);
		td_host = NULL;
	}
	td_peer = NULL;
	td_release_map();
}

int td_server_start(const char* map_path) {
	if(!map_path || !map_path[0])
		return 0;
	if(td_running) {
		/* the same map again is a no-op; another map restarts the host
		   so the roster's pick is the one that plays */
		if(!strcmp(td_map_path_current, map_path))
			return 1;
		td_server_stop();
	}

	size_t vxl_size = 0;
	unsigned char* vxl = file_load_sized(map_path, &vxl_size);
	if(!vxl || !vxl_size) {
		log_warn("Tower Defense server: could not read map %s", map_path);
		free(vxl);
		return 0;
	}

	struct libdeflate_compressor* compressor = libdeflate_alloc_compressor(6);
	if(!compressor) {
		log_warn("Tower Defense server: could not allocate the map compressor");
		free(vxl);
		return 0;
	}
	size_t bound = libdeflate_zlib_compress_bound(compressor, vxl_size);
	unsigned char* zlib_data = bound ? malloc(bound) : NULL;
	size_t zlib_size = zlib_data ? libdeflate_zlib_compress(compressor, vxl, vxl_size, zlib_data, bound) : 0;
	libdeflate_free_compressor(compressor);
	if(!zlib_size) {
		log_warn("Tower Defense server: could not compress map %s", map_path);
		free(zlib_data);
		free(vxl);
		return 0;
	}

	/* the network layer's own enet_initialize already ran at startup;
	   calling it again is the library's own idempotent way */
	if(enet_initialize() != 0) {
		log_warn("Tower Defense server: could not initialize ENet");
		free(zlib_data);
		free(vxl);
		return 0;
	}

	ENetAddress address;
	if(enet_address_set_host(&address, "127.0.0.1") != 0)
		address.host = ENET_HOST_ANY;
	address.port = TD_SERVER_PORT;
	/* loopback only: the host serves this one player in this one process
	   and never faces the network beyond the machine it runs on */
	td_host = enet_host_create(&address, 2, 1, 0, 0);
	if(!td_host) {
		/* someone else owns the port - an XRspades training host most
		   likely - and the join that follows may still find it */
		log_debug("Tower Defense server: port %d is already owned", TD_SERVER_PORT);
		free(zlib_data);
		free(vxl);
		return 0;
	}

	/* The client compresses everything it sends: network_init_host turns
	   ENet's range coder on and every datagram leaves flagged, so a host
	   without the decoder reads noise and never even sees the connect
	   request - the join then dies as "No response" while the port the
	   XRspades checkout cannot take anymore is still this host's. Decode
	   on the way in only: what this host sends stays plain, which every
	   ENet peer reads, and over loopback the coder saves nothing - the
	   same one-way coder the XRspades training host runs. */
	{
		/* the host holds the struct pointer for its whole life, so the
		   struct lives at file scope; the coder context is rebuilt per
		   host, so a destroy that fires with the host never leaves a
		   stale context behind for the next start */
		static ENetCompressor inbound;
		void* coder = enet_range_coder_create();
		memset(&inbound, 0, sizeof(inbound));
		if(coder) {
			inbound.context = coder;
			inbound.decompress = enet_range_coder_decompress;
			inbound.destroy = enet_range_coder_destroy;
			enet_host_compress(td_host, &inbound);
		} else {
			enet_host_compress_with_range_coder(td_host);
		}
	}

	td_map_vxl = vxl;
	td_map_vxl_size = vxl_size;
	td_map_zlib = zlib_data;
	td_map_zlib_size = zlib_size;
	snprintf(td_map_path_current, sizeof(td_map_path_current), "%s", map_path);
	memset(&td_player, 0, sizeof(td_player));
	td_peer = NULL;

	td_running = 1;
	if(pthread_create(&td_thread, NULL, td_server_thread, NULL) != 0) {
		log_warn("Tower Defense server: could not start the service thread");
		td_running = 0;
		enet_host_destroy(td_host);
		td_host = NULL;
		td_peer = NULL;
		td_release_map();
		return 0;
	}

	log_info("Tower Defense server: hosting %s (%zu bytes, %zu compressed) on 127.0.0.1:%d", map_path, vxl_size, zlib_size, TD_SERVER_PORT);
	return 1;
}
