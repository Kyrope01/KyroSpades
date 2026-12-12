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

#ifndef MAPSEARCH_H
#define MAPSEARCH_H

#include <stddef.h>

/* The map catalog of github.com/ngspades/maps (its maps.json), fetched once in the background,
   to pick a singleplayer map by name. */

enum mapsearch_state {
	MAPSEARCH_IDLE,
	MAPSEARCH_LOADING,
	MAPSEARCH_READY,
	MAPSEARCH_FAILED,
};

/* Starts the fetch when it has not run (or failed before). Never blocks. */
void mapsearch_request(void);
enum mapsearch_state mapsearch_state(void);
/* The maps whose name or folder contains `query` (any case; "" is every map) and that play `mode`
   ("ctf", "babel", ...). Fills out[] with up to max catalog indexes and returns how many matched
   in all. */
size_t mapsearch_find(const char* query, const char* mode, size_t* out, size_t max);
/* the map's display name and its folder (what the server's --map takes) */
const char* mapsearch_name(size_t index);
const char* mapsearch_folder(size_t index);

#endif
