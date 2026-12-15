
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
#include <pthread.h>
#include <math.h>
#include <stdint.h>
#include <unistd.h>
#include <string.h>

#include "window.h"
#include "ping.h"
#include "common.h"
#include "parson.h"
#include "list.h"
#include "hud.h"
#include "channel.h"
#include "hashtable.h"
#include "utils.h"

typedef void (*ping_result_fn)(void*, float, char*);

struct channel ping_queue;
static ENetSocket sock, lan;
static int sock_valid = 0;
static int lan_valid = 0;
static pthread_t ping_thread;
static int ping_thread_started = 0;
/* Set once the queue and the sockets exist. Everything that uses them
   checks it, so a failed start leaves the pings switched off instead of
   dereferencing resources that were never created. */
static int ping_initialized = 0;
/* An ENet socket may only be used by one thread at a time. The worker
   receives on both sockets and the main thread sends on the first one,
   so every ENet call is made under this lock. */
static pthread_mutex_t ping_socket_lock = PTHREAD_MUTEX_INITIALIZER;
/* The callback is installed by the main thread and read by the worker.
   The pointer travels between the two through an atomic. */
static uintptr_t ping_result_addr = 0;

static ping_result_fn ping_result_get(void) {
	return (ping_result_fn)__atomic_load_n(&ping_result_addr, __ATOMIC_ACQUIRE);
}

static void ping_result_set(ping_result_fn fn) {
	__atomic_store_n(&ping_result_addr, (uintptr_t)fn, __ATOMIC_RELEASE);
}

void ping_init() {
	if(ping_initialized)
		return;

	if(!channel_create(&ping_queue, sizeof(struct ping_entry), 64)) {
		log_error("Could not create the ping queue; pings are disabled");
		return;
	}

	sock = enet_socket_create(ENET_SOCKET_TYPE_DATAGRAM);
	if(sock == ENET_SOCKET_NULL || enet_socket_set_option(sock, ENET_SOCKOPT_NONBLOCK, 1) != 0) {
		log_error("Could not create the ping socket; pings are disabled");
		if(sock != ENET_SOCKET_NULL) {
			enet_socket_destroy(sock);
			sock = ENET_SOCKET_NULL;
		}
		channel_destroy(&ping_queue);
		return;
	}
	sock_valid = 1;

	/* The LAN socket only serves the discovery broadcast. Without it
	   the server list still works, so its failure is not fatal. */
	lan = enet_socket_create(ENET_SOCKET_TYPE_DATAGRAM);
	if(lan == ENET_SOCKET_NULL || enet_socket_set_option(lan, ENET_SOCKOPT_NONBLOCK, 1) != 0
	   || enet_socket_set_option(lan, ENET_SOCKOPT_BROADCAST, 1) != 0) {
		log_warn("Could not create the LAN discovery socket");
		if(lan != ENET_SOCKET_NULL) {
			enet_socket_destroy(lan);
			lan = ENET_SOCKET_NULL;
		}
		lan_valid = 0;
	} else {
		lan_valid = 1;
	}

	ping_thread_started = pthread_create(&ping_thread, NULL, ping_update, NULL) == 0;
	if(!ping_thread_started) {
		log_warn("Could not start ping worker");
		enet_socket_destroy(sock);
		sock = ENET_SOCKET_NULL;
		sock_valid = 0;
		if(lan_valid) {
			enet_socket_destroy(lan);
			lan = ENET_SOCKET_NULL;
			lan_valid = 0;
		}
		channel_destroy(&ping_queue);
		return;
	}

	ping_initialized = 1;
}

void ping_deinit() {
	if(!ping_initialized)
		return;
	ping_initialized = 0;

	if(ping_thread_started) {
		channel_clear(&ping_queue);
		struct ping_entry stop = {0}; /* Port zero is the worker's shutdown sentinel. */
		channel_put(&ping_queue, &stop);
		pthread_join(ping_thread, NULL);
		ping_thread_started = 0;
	}
	if(sock_valid) {
		enet_socket_destroy(sock);
		sock = ENET_SOCKET_NULL;
		sock_valid = 0;
	}
	if(lan_valid) {
		enet_socket_destroy(lan);
		lan = ENET_SOCKET_NULL;
		lan_valid = 0;
	}
	channel_destroy(&ping_queue);
	ping_result_set(NULL);
}

static bool pings_retry(void* key, void* value, void* user) {
	struct ping_entry* entry = (struct ping_entry*)value;

	if(window_time() - entry->time_start > 2.0F) { // timeout
		// try up to 3 times after first failed attempt
		if(entry->trycount >= 3) {
			return true;
		} else {
			pthread_mutex_lock(&ping_socket_lock);
			enet_socket_send(sock, &entry->addr, &(ENetBuffer) {.data = "HELLO", .dataLength = 5}, 1);
			pthread_mutex_unlock(&ping_socket_lock);
			entry->time_start = window_time();
			entry->trycount++;
			log_warn("Ping timeout on %s, retrying", entry->aos);
		}
	}

	return false;
}

#define IP_KEY(addr) (((uint64_t)addr.host << 16) | (addr.port));

/* The player counts arrive as JSON numbers. A hostile or broken server
   can send a negative, fractional or endless value, and converting
   those to an int is undefined. The value is checked first and then
   clamped into a range a server list can hold. */
static int ping_json_count(JSON_Object* root, const char* key) {
	double value = json_object_get_number(root, key);
	if(!isfinite(value) || value <= 0.0)
		return 0;
	if(value >= 100000.0)
		return 100000;
	return (int)value;
}

void* ping_update(void* data) {
	float ping_start = window_time();

	HashTable pings;
	if(ht_setup(&pings, sizeof(uint64_t), sizeof(struct ping_entry), 64) != HT_SUCCESS) {
		log_error("Could not create the ping table; the ping worker stops");
		return NULL;
	}

	while(1) {
		size_t drain = channel_size(&ping_queue);
		for(size_t k = 0; (k < drain) || (!pings.size && window_time() - ping_start >= 8.0F); k++) {
			struct ping_entry entry;
			channel_await(&ping_queue, &entry);
			if(entry.addr.port == 0) {
				ht_destroy(&pings);
				return NULL;
			}

			uint64_t ID = IP_KEY(entry.addr);
			ht_insert(&pings, &ID, &entry);
		}

		char tmp[512];
		ENetAddress from;

		ENetBuffer buf = {
			.data = tmp,
			.dataLength = sizeof(tmp),
		};

		while(1) {
			/* ENet writes the number of bytes it copied back into the
			   buffer, so the room for the next packet has to be given
			   back before every receive. */
			buf.dataLength = sizeof(tmp);
			int recvLength;
			pthread_mutex_lock(&ping_socket_lock);
			recvLength = enet_socket_receive(sock, &from, &buf, 1);
			pthread_mutex_unlock(&ping_socket_lock);
			if(recvLength > 0) {
				uint64_t ID = IP_KEY(from);
				struct ping_entry* entry = ht_lookup(&pings, &ID);

				if(entry) {
					/* The old nested `if(recvLength > 0)` was always true
					   here, so its "connection was closed" else branch was
					   unreachable. A reply that is not "HI" is a retry. */
					if(recvLength >= 2 && !memcmp(buf.data, "HI", 2)) {
						ping_result_fn result = ping_result_get();
						if(result) result(NULL, window_time() - entry->time_start, entry->aos);
						ht_erase(&pings, &ID);
					} else {
						entry->trycount++;
					}
				}
			} else { // would block
				break;
			}
		}

		ht_iterate_remove(&pings, NULL, pings_retry);

		if(lan_valid) {
			buf.dataLength = sizeof(tmp);
			int length;
			pthread_mutex_lock(&ping_socket_lock);
			length = enet_socket_receive(lan, &from, &buf, 1);
			pthread_mutex_unlock(&ping_socket_lock);
			if(length > 0 && length < (int)sizeof(tmp)) {
				tmp[length] = 0;
				JSON_Value* js = json_parse_string(tmp);
				if(js) {
					JSON_Object* root = json_value_get_object(js);

					struct serverlist_entry e;

					strcpy(e.country, "LAN");
					e.ping = ceil((window_time() - ping_start) * 1000.0F);
					snprintf(e.identifier, sizeof(e.identifier) - 1, "aos://%u:%u", from.host, from.port);

					const char* name = json_object_get_string(root, "name");
					const char* mode = json_object_get_string(root, "game_mode");
					const char* map_name = json_object_get_string(root, "map");
					strncpy(e.name, name ? name : "", sizeof(e.name) - 1);
					e.name[sizeof(e.name) - 1] = 0;
					strncpy(e.gamemode, mode ? mode : "", sizeof(e.gamemode) - 1);
					e.gamemode[sizeof(e.gamemode) - 1] = 0;
					strncpy(e.map, map_name ? map_name : "", sizeof(e.map) - 1);
					e.map[sizeof(e.map) - 1] = 0;
					e.current = ping_json_count(root, "players_current");
					e.max = ping_json_count(root, "players_max");
					e.pinned = 0;
					ping_result_fn result = ping_result_get();
					if(result) result(&e, window_time() - ping_start, NULL);

					json_value_free(js);
				}
			}
		}

		usleep(1000);
	}
}

void ping_check(char* addr, int port, char* aos) {
	if(!ping_initialized)
		return;

	struct ping_entry entry = {
		.trycount = 0,
		.addr.port = port,
		.time_start = window_time(),
	};

	strncpy(entry.aos, aos, sizeof(entry.aos) - 1);
	entry.aos[sizeof(entry.aos) - 1] = 0;

	enet_address_set_host(&entry.addr, addr);

	channel_put(&ping_queue, &entry);

	pthread_mutex_lock(&ping_socket_lock);
	enet_socket_send(sock, &entry.addr, &(ENetBuffer) {.data = "HELLO", .dataLength = 5}, 1);
	pthread_mutex_unlock(&ping_socket_lock);
}

void ping_start(void (*result)(void*, float, char*)) {
	ping_stop();

	ping_result_set(result);
}

void ping_stop() {
	if(!ping_initialized)
		return;
	channel_clear(&ping_queue);
}
