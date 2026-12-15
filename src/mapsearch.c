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

#include <ctype.h>
#include <stdbool.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "httpclient.h"
#include "mapsearch.h"
#include "parson.h"
#include "log.h"

#define MAPSEARCH_URL "https://raw.githubusercontent.com/ngspades/maps/main/maps.json"
#define MAPSEARCH_MODES 8
/* The map list is a few hundred entries of JSON. A body far larger than
   that is a broken or hostile endpoint, not a bigger list, and it is
   refused before anything is allocated for it. */
#define MAPSEARCH_MAX_BODY (8u * 1024u * 1024u)

struct entry {
	char name[64];
	char folder[64];
	char modes[MAPSEARCH_MODES][12];
	int mode_count;
};

static struct entry* entries = NULL;
static size_t entry_count = 0;
static enum mapsearch_state state = MAPSEARCH_IDLE;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static void* fetch_thread(void* arg) {
	(void)arg;
	httpclient_options opts;
	httpclient_options_init(&opts);
	opts.user_agent = "KyroSpades";
	httpclient_response res;
	httpclient_response_init(&res);
	char err[256];
	struct entry* list = NULL;
	size_t count = 0;
	bool ok = false;

	if(httpclient_get(MAPSEARCH_URL, &opts, &res, err, sizeof err) == 0 && res.status_code == 200 && res.body) {
		/* the body is not NUL terminated for us: copy it */
		if(res.body_size > MAPSEARCH_MAX_BODY) {
			log_warn("The map list is too large (%zu bytes); refusing it", res.body_size);
		} else {
		char* text = malloc(res.body_size + 1);
		if(text) {
			memcpy(text, res.body, res.body_size);
			text[res.body_size] = 0;
			JSON_Value* root = json_parse_string(text);
			JSON_Array* arr = root ? json_value_get_array(root) : NULL;
			if(arr) {
				size_t n = json_array_get_count(arr);
				list = calloc(n ? n : 1, sizeof *list);
				for(size_t i = 0; list && i < n; i++) {
					JSON_Object* o = json_array_get_object(arr, i);
					const char* name = o ? json_object_get_string(o, "name") : NULL;
					const char* folder = o ? json_object_get_string(o, "folder") : NULL;
					if(!name || !folder)
						continue;
					struct entry* e = &list[count++];
					snprintf(e->name, sizeof e->name, "%s", name);
					snprintf(e->folder, sizeof e->folder, "%s", folder);
					JSON_Array* modes = json_object_get_array(o, "modes");
					size_t m = modes ? json_array_get_count(modes) : 0;
					for(size_t k = 0; k < m && e->mode_count < MAPSEARCH_MODES; k++) {
						const char* s = json_array_get_string(modes, k);
						if(s)
							snprintf(e->modes[e->mode_count++], sizeof e->modes[0], "%s", s);
					}
				}
				ok = list != NULL;
			}
			if(root)
				json_value_free(root);
			free(text);
		}
		}
	}
	httpclient_response_free(&res);

	pthread_mutex_lock(&lock);
	if(ok) {
		/* The published list is never replaced or freed: the readers
		   hand out pointers into it. A later fetch that succeeded while
		   one was already up keeps the list that is already there. */
		if(!entries) {
			entries = list;
			entry_count = count;
			state = MAPSEARCH_READY;
		} else {
			free(list);
		}
	} else {
		free(list);
		state = MAPSEARCH_FAILED;
	}
	pthread_mutex_unlock(&lock);
	return NULL;
}

void mapsearch_request(void) {
	pthread_mutex_lock(&lock);
	if(state != MAPSEARCH_IDLE && state != MAPSEARCH_FAILED) {
		pthread_mutex_unlock(&lock);
		return;
	}
	state = MAPSEARCH_LOADING;
	pthread_mutex_unlock(&lock);
	pthread_t t;
	if(pthread_create(&t, NULL, fetch_thread, NULL) == 0) {
		pthread_detach(t);
	} else {
		pthread_mutex_lock(&lock);
		state = MAPSEARCH_FAILED;
		pthread_mutex_unlock(&lock);
	}
}

enum mapsearch_state mapsearch_state(void) {
	pthread_mutex_lock(&lock);
	enum mapsearch_state s = state;
	pthread_mutex_unlock(&lock);
	return s;
}

static bool contains_nocase(const char* hay, const char* needle) {
	size_t n = strlen(needle);
	if(!n)
		return true;
	for(; *hay; hay++) {
		size_t i = 0;
		while(i < n && hay[i] && tolower((unsigned char)hay[i]) == tolower((unsigned char)needle[i]))
			i++;
		if(i == n)
			return true;
	}
	return false;
}

size_t mapsearch_find(const char* query, const char* mode, size_t* out, size_t max) {
	if(!query)
		return 0;
	/* The list is published under the lock: a reader that walked it
	   unlocked could see the new count with the old (still null) array. */
	pthread_mutex_lock(&lock);
	if(state != MAPSEARCH_READY) {
		pthread_mutex_unlock(&lock);
		return 0;
	}
	size_t total = 0;
	for(size_t i = 0; i < entry_count; i++) {
		const struct entry* e = &entries[i];
		bool plays = !mode || !*mode;
		for(int k = 0; !plays && k < e->mode_count; k++)
			plays = !strcmp(e->modes[k], mode);
		if(!plays)
			continue;
		if(!contains_nocase(e->name, query) && !contains_nocase(e->folder, query))
			continue;
		if(total < max)
			out[total] = i;
		total++;
	}
	pthread_mutex_unlock(&lock);
	return total;
}

/* The published list is never freed or replaced, so the pointer these
   hand out stays valid once the lock is dropped. */
const char* mapsearch_name(size_t index) {
	pthread_mutex_lock(&lock);
	const char* name = index < entry_count ? entries[index].name : "";
	pthread_mutex_unlock(&lock);
	return name;
}

const char* mapsearch_folder(size_t index) {
	pthread_mutex_lock(&lock);
	const char* folder = index < entry_count ? entries[index].folder : "";
	pthread_mutex_unlock(&lock);
	return folder;
}
