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

#ifndef TD_SERVER_H
#define TD_SERVER_H

/* The embedded tower defense server: an in-process 0.75 host that speaks
   the protocol the client's own parsers already understand, so the mode
   plays without an external XRspades build. The "Tower Defense (beta)"
   screen starts it before joining 127.0.0.1:32890 - the same loopback
   port XRspades' training host kept - and the join that follows talks
   to whichever of the two owns the port. */

/* Binds 127.0.0.1:32890, reads and zlib-compresses the map, and starts
   the service thread. Idempotent: starting the map already hosted is a
   no-op, starting another map swaps the hosted one. Returns 0 when the
   map cannot be read or the port is owned by someone else (an XRspades
   host, most likely) - the join is still worth attempting then. */
int td_server_start(const char* map_path);

/* Whether the embedded host is up and serving. */
int td_server_running(void);

/* Stops the service thread and closes the host. Safe to call when not
   running; the hosted map's buffers are released. */
void td_server_stop(void);

/* The path of the map the embedded host serves, "" when it serves
   none: the key the client's own roster reads to find the map after
   it. */
const char* td_server_map_path(void);

/* The /va word's own coupling: the roster of the course's maps is the
   client's, so the server asks through this hand. The hand moves the
   menu's selection to the map after the one hosted and returns that
   map's display name, or NULL when no other map stands beside the
   course in the game files. */
void td_server_set_map_advance_hook(const char* (*hook)(void));

#endif
