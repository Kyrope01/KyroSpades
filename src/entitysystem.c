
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
#include <assert.h>
#include <stdint.h>

#include "entitysystem.h"

void entitysys_create(struct entity_system* es, size_t object_size, size_t initial_size) {
	assert(es != NULL && object_size > 0 && initial_size > 0);

	es->buffer = NULL;
	es->count = 0;
	es->object_size = object_size;
	es->length = 0;
	if(initial_size <= SIZE_MAX / object_size) {
		es->buffer = malloc(object_size * initial_size);
		if(es->buffer)
			es->length = initial_size;
	}
}

void entitysys_destroy(struct entity_system* es) {
	if(!es) return;
	free(es->buffer);
	memset(es, 0, sizeof(*es));
}

void entitysys_iterate(struct entity_system* es, void* user, bool (*callback)(void* object, void* user)) {
	assert(es != NULL && callback != NULL);

	for(size_t k = 0; k < es->count; ) {
		uint8_t* obj = (uint8_t*)es->buffer + k * es->object_size;
		if(callback(obj, user)) {
			if(k != es->count - 1)
				memcpy(obj, (uint8_t*)es->buffer + es->object_size * (es->count - 1), es->object_size);
			es->count--;
			/* Recheck the element swapped into this slot. */
		} else {
			k++;
		}
	}
}

void entitysys_add(struct entity_system* es, void* object) {
	assert(es != NULL && object != NULL);

	if(es->count >= es->length) {
		/* Realloc into a temporary: assigning the result directly loses the
		   old block on failure and then memcpy's through NULL. */
		size_t grown = es->length > 0 ? es->length * 2 : 16;
		if(grown < es->length || grown > SIZE_MAX / es->object_size)
			return;
		void* buffer = realloc(es->buffer, es->object_size * grown);
		if(!buffer)
			return;
		es->buffer = buffer;
		es->length = grown;
	}

	memcpy((uint8_t*)es->buffer + es->object_size * (es->count++), object, es->object_size);
}
