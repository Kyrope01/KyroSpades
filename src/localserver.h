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

#ifndef LOCALSERVER_H
#define LOCALSERVER_H

#include <stdbool.h>

/* Singleplayer: the ngspades server (deps/ngspades-server) run as a child process on this
   machine, in its 0.75 profile, with bots. Optionally open to friends by a room code. Only
   built with KS_LOCAL_SERVER (desktop Unix); without it every call says it is unavailable. */

enum localserver_state {
	LOCALSERVER_STOPPED,
	LOCALSERVER_STARTING,
	LOCALSERVER_READY,
	LOCALSERVER_FAILED,
};

struct localserver_options {
	const char* mode;     /* "ctf" or "babel" */
	int bots_per_team;    /* 0 to 16 */
	bool friends;         /* open the match to friends by a room code */
	const char* password; /* the room's password; NULL or "": none */
	const char* map;      /* a map's folder in the ngspades maps repo (downloaded when missing); NULL or "": the mode's rotation */
};

/* Is the server shipped with this build (the binary found next to the game)? */
bool localserver_available(void);
/* Starts it. Returns false with localserver_error() set. Poll localserver_poll() until READY. */
bool localserver_start(const struct localserver_options* options);
/* Call every frame while STARTING; returns the state. */
enum localserver_state localserver_poll(void);
/* Stops it and waits for it to exit. Safe when it is not running. */
void localserver_stop(void);
bool localserver_running(void);

/* the UDP port the match listens on (127.0.0.1) once READY */
int localserver_port(void);
/* the room code friends join with, "XXXX-XXXX"; "" when the match is not open to friends */
const char* localserver_code(void);
/* The room code the next friends match will use, "XXXX-XXXX": made on the first call, so the setup
   screen can show it before Start, and the server then opens the room under that same code.
   localserver_forget_code() drops it (the box was unchecked). */
const char* localserver_next_code(void);
void localserver_forget_code(void);
/* why it could not start, in English */
const char* localserver_error(void);

#endif
