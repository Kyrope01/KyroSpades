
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

#ifndef CHUNK_H
#define CHUNK_H

#include <stdint.h>
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>

#include "glx.h"
#include "tesselator.h"
#include "libvxl.h"

#define CHUNK_SIZE 16
#define CHUNKS_PER_DIM (512 / CHUNK_SIZE)

extern struct chunk {
	struct glx_displaylist display_list;
	int max_height; /* upper vertex bound, including the highest block's top face */
	bool updated;
	bool created;
	uint64_t gen;
	int x, y;
} chunks[CHUNKS_PER_DIM * CHUNKS_PER_DIM];

#define CHUNK_WORKERS_MAX 16

void chunk_init(void);
void chunk_deinit(void);

void chunk_block_update(int x, int y, int z);
void chunk_update_all(void);
void* chunk_generate(void* data);
void chunk_generate_greedy(struct libvxl_chunk_copy* blocks, size_t start_x, size_t start_z, struct tesselator* tess,
						   int* max_height);
void chunk_generate_naive(struct libvxl_chunk_copy* blocks, struct tesselator* tess, int* max_height, int ao);
void chunk_generate_textured(struct libvxl_chunk_copy* blocks, struct tesselator* tess, int* max_height);
void chunk_rebuild_all(void);
void chunk_draw_visible(void);
/* Depth-only terrain pass around the camera, without camera-frustum culling. */
void chunk_draw_shadow(float render_distance);
void chunk_queue_blocks();

/* Client-side render hiding of single cells (the smoke extension's
   turret pillars): the cell stays solid in libvxl, the meshers keep it
   out of the terrain mesh. */
void chunk_set_cell_hidden(int x, int y, int z, bool hidden);
bool chunk_cell_hidden(int x, int y, int z);
void chunk_refile_cell(int x, int y, int z);

#endif
