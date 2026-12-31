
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
#include <math.h>
#include <limits.h>

#include "common.h"
#include "glx.h"
#include "lighting.h"
#include "player.h"
#include "file.h"
#include "camera.h"
#include "matrix.h"
#include "log.h"
#include "map.h"
#include "config.h"
#include "model.h"
#include "weapon_skin_scale.h"
#include "model_normals.h"
#include "texture.h"

struct kv6_t model_playerdead;
struct kv6_t model_playerhead;
struct kv6_t model_playertorso;
struct kv6_t model_playertorsoc;
struct kv6_t model_playerarms;
/* A VR player's arms, in parts (vr_presence_ext). */
struct kv6_t model_playerupperarm;
struct kv6_t model_playerforearm;
struct kv6_t model_playerhand;
struct kv6_t model_playerleg;
struct kv6_t model_playerlegc;

struct kv6_t model_zombie_dead;
struct kv6_t model_zombie_head;
struct kv6_t model_zombie_torso;
struct kv6_t model_zombie_torsoc;
struct kv6_t model_zombie_arms;
struct kv6_t model_zombie_leg;
struct kv6_t model_zombie_legc;
struct kv6_t model_zombie_legright;
struct kv6_t model_zombie_legrightc;

struct kv6_t model_intel;
struct kv6_t model_tent;

struct kv6_t model_semi;
struct kv6_t model_smg;
struct kv6_t model_shotgun;
struct kv6_t model_spade;
struct kv6_t model_block;
struct kv6_t model_grenade;

struct kv6_t model_semi_tracer;
struct kv6_t model_smg_tracer;
struct kv6_t model_shotgun_tracer;

struct kv6_t model_semi_casing;
struct kv6_t model_smg_casing;
struct kv6_t model_shotgun_casing;

static float kv6_light_scale = 1.0F;

static void kv6_load_file(struct kv6_t* kv6, char* filename, float scale) {
	if(kv6_reload(kv6, filename, scale) != 0) {
		log_warn("Failed to load model: %s", filename);
		return;
	}
	log_debug("Loaded model: %s (%i voxels)", filename, kv6->voxel_count);
}

int model_loaded_count(void) {
	int count = 0;
	if(model_playerdead.voxels) count++;
	if(model_playerhead.voxels) count++;
	if(model_playertorso.voxels) count++;
	if(model_playertorsoc.voxels) count++;
	if(model_playerarms.voxels) count++;
	if(model_playerupperarm.voxels) count++;
	if(model_playerforearm.voxels) count++;
	if(model_playerhand.voxels) count++;
	if(model_playerleg.voxels) count++;
	if(model_playerlegc.voxels) count++;
	if(model_zombie_dead.voxels) count++;
	if(model_zombie_head.voxels) count++;
	if(model_zombie_torso.voxels) count++;
	if(model_zombie_torsoc.voxels) count++;
	if(model_zombie_arms.voxels) count++;
	if(model_zombie_leg.voxels) count++;
	if(model_zombie_legc.voxels) count++;
	if(model_zombie_legright.voxels) count++;
	if(model_zombie_legrightc.voxels) count++;
	if(model_intel.voxels) count++;
	if(model_tent.voxels) count++;
	if(model_semi.voxels) count++;
	if(model_smg.voxels) count++;
	if(model_shotgun.voxels) count++;
	if(model_spade.voxels) count++;
	if(model_block.voxels) count++;
	if(model_grenade.voxels) count++;
	if(model_semi_tracer.voxels) count++;
	if(model_smg_tracer.voxels) count++;
	if(model_shotgun_tracer.voxels) count++;
	if(model_semi_casing.voxels) count++;
	if(model_smg_casing.voxels) count++;
	if(model_shotgun_casing.voxels) count++;
	return count;
}

int model_total_voxels(void) {
	return model_playerdead.voxel_count + model_playerhead.voxel_count
		+ model_playertorso.voxel_count + model_playertorsoc.voxel_count
		+ model_playerarms.voxel_count + model_playerupperarm.voxel_count
		+ model_playerforearm.voxel_count + model_playerhand.voxel_count + model_playerleg.voxel_count
		+ model_playerlegc.voxel_count + model_zombie_dead.voxel_count
		+ model_zombie_head.voxel_count + model_zombie_torso.voxel_count
		+ model_zombie_torsoc.voxel_count + model_zombie_arms.voxel_count
		+ model_zombie_leg.voxel_count + model_zombie_legc.voxel_count
		+ model_zombie_legright.voxel_count + model_zombie_legrightc.voxel_count
		+ model_intel.voxel_count
		+ model_tent.voxel_count + model_semi.voxel_count
		+ model_smg.voxel_count + model_shotgun.voxel_count
		+ model_spade.voxel_count + model_block.voxel_count
		+ model_grenade.voxel_count + model_semi_tracer.voxel_count
		+ model_smg_tracer.voxel_count + model_shotgun_tracer.voxel_count
		+ model_semi_casing.voxel_count + model_smg_casing.voxel_count
		+ model_shotgun_casing.voxel_count;
}

static void kv6_check_dimensions(struct kv6_t* kv6, float max) {
	if(max(max(kv6->xsiz, kv6->ysiz), kv6->zsiz) * kv6->scale > max) {
		log_error("Model dimensions too large");
		kv6_rebuild(kv6);
		free(kv6->voxels);
		kv6->voxels = NULL;
		kv6->voxel_count = 0;
	}
}

void kv6_init() {
	kv6_load_file(&model_playerdead, "kv6/player/playerdead.kv6", 0.1F);
	kv6_load_file(&model_playerhead, "kv6/player/playerhead.kv6", 0.1F);
	kv6_load_file(&model_playertorso, "kv6/player/playertorso.kv6", 0.1F);
	kv6_load_file(&model_playertorsoc, "kv6/player/playertorsoc.kv6", 0.1F);
	kv6_load_file(&model_playerarms, "kv6/player/playerarms.kv6", 0.1F);
	kv6_load_file(&model_playerupperarm, "kv6/player/playerupperarm.kv6", 0.1F);
	kv6_load_file(&model_playerforearm, "kv6/player/playerforearm.kv6", 0.1F);
	kv6_load_file(&model_playerhand, "kv6/player/playerhand.kv6", 0.1F);
	kv6_load_file(&model_playerleg, "kv6/player/playerleg.kv6", 0.1F);
	kv6_load_file(&model_playerlegc, "kv6/player/playerlegc.kv6", 0.1F);

	kv6_load_file(&model_zombie_dead, "kv6/player/zombie/Dead.kv6", 0.1F);
	kv6_load_file(&model_zombie_head, "kv6/player/zombie/Head.kv6", 0.1F);
	kv6_load_file(&model_zombie_torso, "kv6/player/zombie/Torso.kv6", 0.1F);
	kv6_load_file(&model_zombie_torsoc, "kv6/player/zombie/TorsoCrouch.kv6", 0.1F);
	kv6_load_file(&model_zombie_arms, "kv6/player/zombie/Arms.kv6", 0.1F);
	kv6_load_file(&model_zombie_leg, "kv6/player/zombie/Leg.kv6", 0.1F);
	kv6_load_file(&model_zombie_legc, "kv6/player/zombie/LegCrouch.kv6", 0.1F);
	kv6_load_file(&model_zombie_legright, "kv6/player/zombie/LegRight.kv6", 0.1F);
	kv6_load_file(&model_zombie_legrightc, "kv6/player/zombie/LegRightCrouch.kv6", 0.1F);

	kv6_load_file(&model_intel, "kv6/misc/intel.kv6", 0.2F);
	kv6_load_file(&model_tent, "kv6/misc/cp.kv6", 0.278F);

	kv6_load_file(&model_semi, "kv6/weapons/semi.kv6", 0.05F);
	/* Normalize the default rifle before the startup dimension check; skins
	   applies the same policy when loading its preview and selected model. */
	model_semi.scale = weapon_default_rifle_scale(model_semi.scale, model_semi.ysiz);
	kv6_load_file(&model_smg, "kv6/weapons/smg.kv6", 0.05F);
	kv6_load_file(&model_shotgun, "kv6/weapons/shotgun.kv6", 0.05F);
	kv6_load_file(&model_spade, "kv6/weapons/spade.kv6", 0.05F);
	kv6_load_file(&model_block, "kv6/misc/block.kv6", 0.05F);
	model_block.colorize = true;
	kv6_load_file(&model_grenade, "kv6/weapons/grenade.kv6", 0.05F);

	kv6_load_file(&model_semi_tracer, "kv6/weapons/semitracer.kv6", 0.05F);
	kv6_load_file(&model_smg_tracer, "kv6/weapons/smgtracer.kv6", 0.05F);
	kv6_load_file(&model_shotgun_tracer, "kv6/weapons/shotguntracer.kv6", 0.05F);

	kv6_load_file(&model_semi_casing, "kv6/weapons/semicasing.kv6", 0.0125F);
	kv6_load_file(&model_smg_casing, "kv6/weapons/smgcasing.kv6", 0.0125F);
	kv6_load_file(&model_shotgun_casing, "kv6/weapons/shotguncasing.kv6", 0.0125F);

	kv6_check_dimensions(&model_playerhead, 1.2F);
	kv6_check_dimensions(&model_playertorso, 1.8F);
	kv6_check_dimensions(&model_playertorsoc, 1.6F);
	kv6_check_dimensions(&model_playerarms, 2.0F);
	kv6_check_dimensions(&model_playerleg, 2.0F);
	kv6_check_dimensions(&model_playerlegc, 1.6F);

	kv6_check_dimensions(&model_semi, 2.25F);
	kv6_check_dimensions(&model_smg, 2.25F);
	kv6_check_dimensions(&model_shotgun, 2.25F);
	kv6_check_dimensions(&model_spade, 2.25F);
	kv6_check_dimensions(&model_block, 2.25F);
	kv6_check_dimensions(&model_grenade, 2.25F);
}

void kv6_rebuild_complete() {
	kv6_rebuild(&model_playerdead);
	kv6_rebuild(&model_playerhead);
	kv6_rebuild(&model_playertorso);
	kv6_rebuild(&model_playertorsoc);
	kv6_rebuild(&model_playerarms);
	kv6_rebuild(&model_playerupperarm);
	kv6_rebuild(&model_playerforearm);
	kv6_rebuild(&model_playerhand);
	kv6_rebuild(&model_playerleg);
	kv6_rebuild(&model_playerlegc);
	kv6_rebuild(&model_zombie_dead);
	kv6_rebuild(&model_zombie_head);
	kv6_rebuild(&model_zombie_torso);
	kv6_rebuild(&model_zombie_torsoc);
	kv6_rebuild(&model_zombie_arms);
	kv6_rebuild(&model_zombie_leg);
	kv6_rebuild(&model_zombie_legc);
	kv6_rebuild(&model_zombie_legright);
	kv6_rebuild(&model_zombie_legrightc);
	kv6_rebuild(&model_intel);
	kv6_rebuild(&model_tent);
	kv6_rebuild(&model_semi);
	kv6_rebuild(&model_smg);
	kv6_rebuild(&model_shotgun);
	kv6_rebuild(&model_spade);
	kv6_rebuild(&model_block);
	kv6_rebuild(&model_grenade);
	kv6_rebuild(&model_semi_tracer);
	kv6_rebuild(&model_smg_tracer);
	kv6_rebuild(&model_shotgun_tracer);
	kv6_rebuild(&model_semi_casing);
	kv6_rebuild(&model_smg_casing);
	kv6_rebuild(&model_shotgun_casing);
}

void kv6_load(struct kv6_t* kv6, void* bytes, float scale) {
	kv6->colorize = false;
	kv6->flip_yaw = false;
	kv6->has_display_list = false;
	kv6->scale = scale;

	size_t index = 0;
	if(buffer_read32(bytes, index) == 0x6C78764B) { //"Kvxl"
		index += 4;
		kv6->xsiz = buffer_read32(bytes, index);
		index += 4;
		kv6->ysiz = buffer_read32(bytes, index);
		index += 4;
		kv6->zsiz = buffer_read32(bytes, index);
		index += 4;

		kv6->xpiv = buffer_readf(bytes, index);
		index += 4;
		kv6->ypiv = buffer_readf(bytes, index);
		index += 4;
		kv6->zpiv = kv6->zsiz - buffer_readf(bytes, index);
		index += 4;

		kv6->voxel_count = buffer_read32(bytes, index);
		index += 4;

		kv6->voxels = malloc(sizeof(struct kv6_voxel) * kv6->voxel_count);
		CHECK_ALLOCATION_ERROR(kv6->voxels)

		for(size_t k = 0; k < (size_t)kv6->voxel_count; k++) {
			uint32_t color = buffer_read32(bytes, index);
			index += 4;
			uint16_t zpos = buffer_read16(bytes, index);
			index += 2;
			uint8_t visfaces = buffer_read8(bytes, index++); // 0x00zZyYxX
			uint8_t lighting = buffer_read8(bytes, index++); // compressed normal vector (also referred to as lighting)

			kv6->voxels[k] = (struct kv6_voxel) {
				.color = (color & 0xFFFFFF) | (lighting << 24),
				.visfaces = visfaces,
				.z = (kv6->zsiz - 1) - zpos,
			};
		}

		index += 4 * kv6->xsiz;

		struct kv6_voxel* voxel = kv6->voxels;

		for(size_t x = 0; x < kv6->xsiz; x++) {
			for(size_t y = 0; y < kv6->ysiz; y++) {
				uint16_t size = buffer_read16(bytes, index);
				index += 2;

				for(size_t z = 0; z < size; z++, voxel++) {
					voxel->x = x;
					voxel->y = y;
				}
			}
		}
	} else {
		log_error("Data not in kv6 format");
		kv6->xsiz = kv6->ysiz = kv6->zsiz = 0;
		kv6->voxel_count = 0;
	}
}

/* Validate untrusted/custom KV6s before the legacy decoder reads them. In
   particular, column counts must not write beyond the voxel allocation. */
static bool kv6_valid_data(unsigned char* data, size_t size) {
	if(size < 32 || buffer_read32(data, 0) != 0x6C78764B) return false;
	uint32_t x = buffer_read32(data, 4), y = buffer_read32(data, 8), z = buffer_read32(data, 12);
	uint32_t count = buffer_read32(data, 28);
	if(!x || !y || !z || x > UINT16_MAX || y > UINT16_MAX || z > UINT16_MAX ||
	   !count || count > INT_MAX || (uint64_t)count * sizeof(struct kv6_voxel) > SIZE_MAX || !isfinite(buffer_readf(data, 16)) ||
	   !isfinite(buffer_readf(data, 20)) || !isfinite(buffer_readf(data, 24))) return false;
	/* Derive all offsets using 64-bit arithmetic before indexing the file. */
	uint64_t columns = (uint64_t)x * y;
	uint64_t table = 32ULL + (uint64_t)count * 8 + (uint64_t)x * 4;
	/* The buffer readers take int offsets, including their final byte. */
	if(table + columns * 2 > size || table + columns * 2 > INT_MAX) return false;
	uint64_t total = 0;
	for(uint64_t i = 0; i < columns; ++i)
		total += buffer_read16(data, (int)(table + 2 * i));
	if(total != count) return false;
	for(uint32_t i = 0; i < count; ++i)
		if(buffer_read16(data, (int)(32ULL + 8ULL * i + 4)) >= z) return false;
	return true;
}

int kv6_reload(struct kv6_t* kv6, const char* path, float orig_scale) {
	if(!file_exists(path)) return -1;
	size_t size;
	unsigned char* data = file_load_sized(path, &size);
	if(!data) return -1;
	if(!kv6_valid_data(data, size)) {
		log_warn("Invalid KV6 model: %s", path);
		free(data);
		return -1;
	}
	/* kv6_load resets has_display_list: release the old GPU objects first. */
	kv6_rebuild(kv6);
	free(kv6->voxels);
	kv6->voxels = NULL;
	kv6_load(kv6, data, orig_scale);
	free(data);
	return 0;
}

void kv6_rebuild(struct kv6_t* kv6) {
	if(kv6->has_display_list) {
		glx_displaylist_destroy(kv6->display_list + 0);
		glx_displaylist_destroy(kv6->display_list + 1);
		kv6->has_display_list = false;
	}
}

static void kv6_set_light_scale(float scale) {
	kv6_light_scale = scale;
#ifdef OPENGL_CORE
	glx_default_shader_set_light_scale(scale);
#endif
#ifndef OPENGL_CORE
	float daylight = 0.5F * scale * lighting_sunlight_scale();
	float lambient[4] = {daylight, daylight, daylight, 1.0F};
	float ldiffuse[4] = {daylight, daylight, daylight, 1.0F};
	glLightfv(GL_LIGHT0, GL_AMBIENT, lambient);
	glLightfv(GL_LIGHT0, GL_DIFFUSE, ldiffuse);
#endif
}

void kv6_calclight(int x, int y, int z) {
	float scale = 1.0F;

	if(x >= 0 && y >= 0 && z >= 0)
		scale = map_sunblock(x, y, z);

	kv6_set_light_scale(scale);
}

void kv6_calclight_viewmodel(void) {
	/* Viewmodels live in camera space, not beneath the player's world-space
	   sunblock sample. Keep directional/daylight shading, but discard that
	   unrelated block-shadow occlusion for the held arms and weapon. */
	kv6_set_light_scale(1.0F);
}

static int kv6_voxel_cmp(const void* a, const void* b) {
	const struct kv6_voxel* A = a;
	const struct kv6_voxel* B = b;

	if(A->x == B->x) {
		if(A->y == B->y) {
			return B->z - A->z;
		} else {
			return A->y - B->y;
		}
	} else {
		return A->x - B->x;
	}
}

static void greedy_mesh(struct kv6_t* kv6, struct kv6_voxel* voxel, uint8_t* marked, size_t* max_a, size_t* max_b,
						uint8_t face, struct kv6_voxel** recent) {
	if(!settings.greedy_meshing) {
		*max_a = 1;
		*max_b = 1;
	} else {
		switch(face) {
			case KV6_VIS_POS_X:
			case KV6_VIS_NEG_X:
				*max_a = kv6->ysiz;
				*max_b = kv6->zsiz;
				break;
			case KV6_VIS_POS_Y:
			case KV6_VIS_NEG_Y:
				*max_a = kv6->xsiz;
				*max_b = kv6->ysiz;
				break;
			case KV6_VIS_POS_Z:
			case KV6_VIS_NEG_Z:
				*max_a = kv6->xsiz;
				*max_b = kv6->zsiz;
				break;
		}

		struct kv6_voxel lookup = *voxel;

		for(size_t a = 0; a < *max_a; a++) {
			size_t b;
			for(b = 0; b < *max_b; b++) {
				switch(face) {
					case KV6_VIS_POS_X:
					case KV6_VIS_NEG_X:
						lookup.y = voxel->y + b;
						lookup.z = voxel->z - a;
						break;
					case KV6_VIS_POS_Y:
					case KV6_VIS_NEG_Y:
						lookup.x = voxel->x + a;
						lookup.y = voxel->y + b;
						break;
					case KV6_VIS_POS_Z:
					case KV6_VIS_NEG_Z:
						lookup.x = voxel->x + a;
						lookup.z = voxel->z - b;
						break;
				}

				struct kv6_voxel* neighbour
					= bsearch(&lookup, kv6->voxels, kv6->voxel_count, sizeof(struct kv6_voxel), kv6_voxel_cmp);

				if(!neighbour || !(neighbour->visfaces & face)
				   || (neighbour->color & 0xFFFFFF) != (voxel->color & 0xFFFFFF)
				   || marked[neighbour - kv6->voxels] & face) {
					break;
				} else {
					marked[neighbour - kv6->voxels] |= face;
					recent[b] = neighbour;
				}
			}

			if(a == 0)
				*max_b = b;

			if(b < *max_b) { // early abort
				*max_a = a;

				for(size_t k = 0; k < b; k++)
					marked[recent[k] - kv6->voxels] &= ~face;

				break;
			}
		}
	}
}

/* Keep point-light equations in sync with lighting.c and glx.c. */
#if defined(GLX_PROGRAMMABLE)
static const char kv6_explicit_vertex[] =
	"attribute vec3 a_Position;\n"
	"attribute vec4 a_Color;\n"
	"attribute vec3 a_Normal;\n"
	"uniform float size;\n"
	"uniform vec3 fog;\n"
	"uniform vec3 camera;\n"
	"uniform mat4 model;\n"
	"uniform mat4 u_MVP;\n"
	"uniform float dist_factor;\n"
	"uniform float light_scale;\n"
	"uniform vec4 u_TeamColor;\n"
	"uniform vec3 u_SunDirection;\n"
	"uniform float u_SunIntensity;\n"
	"uniform vec4 u_LightPositionRadius[4];\n"
	"uniform vec4 u_LightColorIntensity[4];\n"
	"uniform vec4 u_SpotColorCone[4];\n"
	"uniform vec4 u_FlashlightDirection;\n"
	"varying vec4 v_Color;\n"
	"void main(void) {\n"
	"    gl_Position = u_MVP * vec4(a_Position, 1.0);\n"
	"    vec3 world = (model * vec4(a_Position, 1.0)).xyz;\n"
	"    float dist = length(world.xz - camera.xz) * dist_factor;\n"
	"    vec3 N = normalize((model * vec4(a_Normal, 0.0)).xyz);\n"
	"    vec3 L = normalize(u_SunDirection);\n"
	"    float d = (0.5 + 0.5 * clamp(dot(N, L), 0.0, 1.0)) * u_SunIntensity;\n"
	"    vec3 light = vec3(d * light_scale);\n"
	"    bool flashlight_active = u_FlashlightDirection.w >= 0.0;\n"
	"    for(int i = 0; i < 4; ++i) {\n"
	"        vec4 pr = u_LightPositionRadius[i];\n"
	"        vec4 ci = u_LightColorIntensity[i];\n"
	"        if(ci.a > 0.0 && (i != 3 || !flashlight_active)) {\n"
	"            vec3 delta = pr.xyz - world;\n"
	"            float distance_to_light = length(delta);\n"
	"            float ratio = distance_to_light / max(abs(pr.w), 0.0001);\n"
	"            float attenuation = clamp(1.0 - ratio, 0.0, 1.0);\n"
	"            attenuation *= attenuation;\n"
	"            vec3 light_direction = delta / max(distance_to_light, 0.0001);\n"
	"            float diffuse = max(dot(N, light_direction), 0.0);\n"
	"            float facing = 0.18 + 0.82 * diffuse;\n"
	"            if(pr.w < 0.0) {\n"
	"                float cone = smoothstep(u_SpotColorCone[i].w, mix(u_SpotColorCone[i].w, 1.0, 0.15),\n"
	"                                        dot(-light_direction, normalize(ci.rgb)));\n"
	"                float fill = clamp(1.0 - distance_to_light / 10.0, 0.0, 1.0);\n"
	"                fill = 0.30 * fill * fill;\n"
	"                light += u_SpotColorCone[i].rgb * ci.a * (cone * (attenuation + fill * attenuation) + 0.5 * fill * attenuation) * facing;\n"
	"            } else {\n"
	"                light += ci.rgb * ci.a * attenuation * facing;\n"
	"            }\n"
	"        }\n"
	"    }\n"
	"    if(flashlight_active) {\n"
	"        vec4 pr = u_LightPositionRadius[3];\n"
	"        vec4 ci = u_LightColorIntensity[3];\n"
	"        vec3 from_light = world - pr.xyz;\n"
	"        float light_distance = length(from_light);\n"
	"        vec3 ray_direction = from_light / max(light_distance, 0.0001);\n"
	"        float cone = smoothstep(u_SpotColorCone[3].w, mix(u_SpotColorCone[3].w, 1.0, 0.15),\n"
	"                                dot(ray_direction, normalize(u_FlashlightDirection.xyz)));\n"
	"        float range = clamp(1.0 - light_distance / max(pr.w, 0.0001), 0.0, 1.0);\n"
	"        range *= range;\n"
	"        float diffuse = max(dot(N, -ray_direction), 0.0);\n"
	"        float fill = clamp(1.0 - light_distance / 10.0, 0.0, 1.0);\n"
	"        fill = 0.30 * fill * fill;\n"
	"        light += u_SpotColorCone[3].rgb * ci.a * (cone * (range + fill * range) + 0.5 * fill * range) * (0.18 + 0.82 * diffuse);\n"
	"    }\n"
	"    vec4 lit = vec4(light, 1.0) * a_Color * u_TeamColor;\n"
	"    v_Color = mix(lit, vec4(fog, 1.0), min(dist, 1.0));\n"
	"    gl_PointSize = size / gl_Position.w;\n"
	"}\n";
static const char kv6_explicit_fragment[] =
	"precision mediump float;\n"
	"varying vec4 v_Color;\n"
	"void main(void) {\n"
	"    gl_FragColor = v_Color;\n"
	"}\n";
#endif
#if !defined(GLX_PROGRAMMABLE)
static const char kv6_compat_vertex[] =
	"uniform float size;\n"
	"uniform vec3 fog;\n"
	"uniform vec3 camera;\n"
	"uniform mat4 model;\n"
	"uniform float dist_factor;\n"
	"uniform vec3 u_SunDirection;\n"
	"uniform float u_SunIntensity;\n"
	"uniform float light_scale;\n"
	"uniform vec4 u_LightPositionRadius[4];\n"
	"uniform vec4 u_LightColorIntensity[4];\n"
	"uniform vec4 u_SpotColorCone[4];\n"
	"uniform vec4 u_FlashlightDirection;\n"
	"void main(void) {\n"
	"	gl_Position = gl_ModelViewProjectionMatrix*gl_Vertex;\n"
	"	vec3 world = (model*gl_Vertex).xyz;\n"
	"	float dist = length(world.xz-camera.xz)*dist_factor;\n"
	"	vec3 N = normalize((model*vec4(gl_Normal,0)).xyz);\n"
	"	vec3 L = normalize(u_SunDirection);\n"
	"	float d = (0.5+0.5*clamp(dot(N,L),0.0,1.0))*u_SunIntensity;\n"
	"	vec3 light = vec3(d * light_scale);\n"
	"	bool flashlight_active=u_FlashlightDirection.w>=0.0;\n"
	"	for(int i=0;i<4;++i){\n"
	"		vec4 pr=u_LightPositionRadius[i];\n"
	"		vec4 ci=u_LightColorIntensity[i];\n"
	"		if(ci.a>0.0&&(i!=3||!flashlight_active)){\n"
	"			vec3 delta=pr.xyz-world;\n"
	"			float distance_to_light=length(delta);\n"
	"			float ratio=distance_to_light/max(abs(pr.w),0.0001);\n"
	"			float attenuation=clamp(1.0-ratio,0.0,1.0);\n"
	"			attenuation*=attenuation;\n"
	"			vec3 light_direction=delta/max(distance_to_light,0.0001);\n"
	"			float diffuse=max(dot(N,light_direction),0.0);\n"
	"			float facing=0.18+0.82*diffuse;\n"
	"			if(pr.w<0.0){\n"
	"				float cone=smoothstep(u_SpotColorCone[i].w,mix(u_SpotColorCone[i].w,1.0,0.15),dot(-light_direction,normalize(ci.rgb)));\n"
	"				float fill=clamp(1.0-distance_to_light/10.0,0.0,1.0);fill=0.30*fill*fill;\n"
	"				light+=u_SpotColorCone[i].rgb*ci.a*(cone*(attenuation+fill*attenuation)+0.5*fill*attenuation)*facing;\n"
	"			}else{\n"
	"				light+=ci.rgb*ci.a*attenuation*facing;\n"
	"			}\n"
	"		}\n"
	"	}\n"
	"	if(flashlight_active){\n"
	"		vec4 pr=u_LightPositionRadius[3],ci=u_LightColorIntensity[3];\n"
	"		vec3 from_light=world-pr.xyz;\n"
	"		float light_distance=length(from_light);\n"
	"		vec3 ray_direction=from_light/max(light_distance,0.0001);\n"
	"		float cone=smoothstep(u_SpotColorCone[3].w,mix(u_SpotColorCone[3].w,1.0,0.15),dot(ray_direction,normalize(u_FlashlightDirection.xyz)));\n"
	"		float range=clamp(1.0-light_distance/max(pr.w,0.0001),0.0,1.0);range*=range;\n"
	"		float diffuse=max(dot(N,-ray_direction),0.0);\n"
	"		float fill=clamp(1.0-light_distance/10.0,0.0,1.0);fill=0.30*fill*fill;\n"
	"		light+=u_SpotColorCone[3].rgb*ci.a*(cone*(range+fill*range)+0.5*fill*range)*(0.18+0.82*diffuse);\n"
	"	}\n"
	"	gl_FrontColor = mix(vec4(light,1.0)*gl_Color,vec4(fog,1.0),min(dist,1.0));\n"
	"	gl_PointSize = size/gl_Position.w;\n"
	"}\n";
static const char kv6_compat_fragment[] =
	"void main(void) {\n"
	"	gl_FragColor = gl_Color;\n"
	"}\n";
#endif

static int kv6_program = -1;
#if defined(GLX_PROGRAMMABLE)
static int kv6_program_explicit = -1;
static bool model_programmable_active(void) {
#ifdef OPENGL_ES
	return gles_version >= 2;
#else
	return true;
#endif
}
#endif
/* Remember the actual format and meshing policy of each uploaded list. */
static void kv6_sync_render_settings(struct kv6_t* kv6, int point, int greedy) {
	point = !!point;
	greedy = !!greedy;
	if(kv6->has_display_list && (kv6->display_list_point != point
	   || (!point && kv6->display_list_greedy != greedy)))
		kv6_rebuild(kv6);
	if(!kv6->has_display_list) {
		kv6->display_list_point = point;
		kv6->display_list_greedy = greedy;
	}
}

static void kv6_render_unflipped(struct kv6_t* kv6, unsigned char team) {
	if(!kv6)
		return;
	/* Cached lists belong to each model, including skin previews. Invalidate
	   lazily on setting changes rather than relying on a global model list. */
	kv6_sync_render_settings(kv6, settings.voxlap_models, settings.greedy_meshing);
	if(!settings.voxlap_models) {
		if(!kv6->has_display_list) {
			uint8_t* marked = calloc((size_t)kv6->voxel_count, 1);
			if(!marked) { log_warn("Could not allocate KV6 mesh workspace"); return; }
			size_t max_dim = max(max(kv6->xsiz, kv6->ysiz), kv6->zsiz);
			struct kv6_voxel** recent = settings.greedy_meshing ? malloc(max_dim * sizeof(*recent)) : NULL;
			if(settings.greedy_meshing && !recent) {
				free(marked);
				log_warn("Could not allocate KV6 greedy mesh workspace");
				return;
			}
			struct tesselator tess_color;
			tesselator_create(&tess_color, VERTEX_INT, 1, 0);
			struct tesselator tess_team;
			tesselator_create(&tess_team, VERTEX_INT, 1, 0);

			glx_displaylist_create(kv6->display_list + 0, true, true);
			glx_displaylist_create(kv6->display_list + 1, true, true);

			struct kv6_voxel* voxel = kv6->voxels;
			for(size_t k = 0; k < (size_t)kv6->voxel_count; k++, voxel++) {
				int b = red(voxel->color);
				int g = green(voxel->color);
				int r = blue(voxel->color);
				int a = alpha(voxel->color);

				struct tesselator* tess = &tess_color;

				if((r | g | b) == 0) {
					tess = &tess_team;
					r = g = b = 255;
				} else if(kv6->colorize) {
					r = g = b = 255;
				}

				tesselator_set_normal(tess, kv6_normals[a][0] * 127, -kv6_normals[a][2] * 127, kv6_normals[a][1] * 127);

				if(voxel->visfaces & KV6_VIS_POS_Y) {
					size_t max_x, max_z;
					greedy_mesh(kv6, voxel, marked, &max_x, &max_z, KV6_VIS_POS_Y, recent);

					tesselator_set_color(tess, rgba(r, g, b, 255));
					tesselator_addi_cube_face_adv(tess, CUBE_FACE_Y_P, voxel->x, voxel->z, voxel->y, max_x, 1, max_z);
				}

				if(voxel->visfaces & KV6_VIS_NEG_Y) {
					size_t max_x, max_z;
					greedy_mesh(kv6, voxel, marked, &max_x, &max_z, KV6_VIS_NEG_Y, recent);

					tesselator_set_color(tess, rgba(r * 0.6F, g * 0.6F, b * 0.6F, 255));
					tesselator_addi_cube_face_adv(tess, CUBE_FACE_Y_N, voxel->x, voxel->z, voxel->y, max_x, 1, max_z);
				}

				if(voxel->visfaces & KV6_VIS_NEG_Z) {
					size_t max_x, max_y;
					greedy_mesh(kv6, voxel, marked, &max_x, &max_y, KV6_VIS_NEG_Z, recent);

					tesselator_set_color(tess, rgba(r * 0.95F, g * 0.95F, b * 0.95F, 255));
					tesselator_addi_cube_face_adv(tess, CUBE_FACE_Z_N, voxel->x, voxel->z - (max_y - 1), voxel->y,
												  max_x, max_y, 1);
				}

				if(voxel->visfaces & KV6_VIS_POS_Z) {
					size_t max_x, max_y;
					greedy_mesh(kv6, voxel, marked, &max_x, &max_y, KV6_VIS_POS_Z, recent);

					tesselator_set_color(tess, rgba(r * 0.9F, g * 0.9F, b * 0.9F, 255));
					tesselator_addi_cube_face_adv(tess, CUBE_FACE_Z_P, voxel->x, voxel->z - (max_y - 1), voxel->y,
												  max_x, max_y, 1);
				}

				if(voxel->visfaces & KV6_VIS_NEG_X) {
					size_t max_y, max_z;
					greedy_mesh(kv6, voxel, marked, &max_y, &max_z, KV6_VIS_NEG_X, recent);

					tesselator_set_color(tess, rgba(r * 0.85F, g * 0.85F, b * 0.85F, 255));
					tesselator_addi_cube_face_adv(tess, CUBE_FACE_X_N, voxel->x, voxel->z - (max_y - 1), voxel->y, 1,
												  max_y, max_z);
				}

				if(voxel->visfaces & KV6_VIS_POS_X) {
					size_t max_y, max_z;
					greedy_mesh(kv6, voxel, marked, &max_y, &max_z, KV6_VIS_POS_X, recent);

					tesselator_set_color(tess, rgba(r * 0.8F, g * 0.8F, b * 0.8F, 255));
					tesselator_addi_cube_face_adv(tess, CUBE_FACE_X_P, voxel->x, voxel->z - (max_y - 1), voxel->y, 1,
												  max_y, max_z);
				}
			}

			free(recent);
			free(marked);
			tesselator_glx(&tess_color, kv6->display_list + 0);
			tesselator_glx(&tess_team, kv6->display_list + 1);

			tesselator_free(&tess_color);
			tesselator_free(&tess_team);

			kv6->has_display_list = true;
		} else {
#if defined(GLX_PROGRAMMABLE)
			if(model_programmable_active())
				glx_use_default_shader();
#endif
#ifndef OPENGL_CORE
			glEnable(GL_LIGHTING);
			glEnable(GL_LIGHT0);
			glEnable(GL_COLOR_MATERIAL);
#ifndef OPENGL_ES
			glColorMaterial(GL_FRONT, GL_AMBIENT_AND_DIFFUSE);
#endif
			glEnable(GL_NORMALIZE);

			glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE);
			glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB, GL_MODULATE);
			glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_ALPHA, GL_MODULATE);
			glTexEnvi(GL_TEXTURE_ENV, GL_SRC0_RGB, GL_CONSTANT);
			glTexEnvi(GL_TEXTURE_ENV, GL_SRC0_ALPHA, GL_CONSTANT);
			glTexEnvi(GL_TEXTURE_ENV, GL_SRC1_RGB, GL_PREVIOUS);
			glTexEnvi(GL_TEXTURE_ENV, GL_SRC1_ALPHA, GL_PREVIOUS);
			glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND0_RGB, GL_SRC_COLOR);
			glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND0_ALPHA, GL_SRC_ALPHA);
			glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND1_RGB, GL_SRC_COLOR);
			glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND1_ALPHA, GL_SRC_ALPHA);
			glBindTexture(GL_TEXTURE_2D, texture_dummy.texture_id);
#endif

		if(kv6->colorize) {
#if defined(GLX_PROGRAMMABLE)
			if(model_programmable_active()) {
				/* This (mesh, !voxlap_models) is the DEFAULT render path. The held
				   block model's voxels are baked WHITE here with per-vertex colour,
				   and the ES2 default shader computes a_Color * u_TeamColor. On ES2
				   the old glTexEnvfv tint below is a fixed-function NO-OP, so the
				   block rendered plain white. Pushing the tint into u_TeamColor
				   (white * tint = the chosen colour) recolours it. The team-colour
				   switch just below overwrites u_TeamColor before list 1, and it is
				   reset to white at the end of the function, so nothing else is
				   affected. Only model_block sets colorize. */
				glx_set_team_color(kv6->red, kv6->green, kv6->blue);
#ifndef OPENGL_CORE
			} else {
				glTexEnvfv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, (float[]) {kv6->red, kv6->green, kv6->blue, 1.0F});
#endif
			}
#else
			glEnable(GL_TEXTURE_2D);
			glTexEnvfv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, (float[]) {kv6->red, kv6->green, kv6->blue, 1.0F});
#endif
		}

			matrix_push(matrix_model);
			matrix_scale3(matrix_model, kv6->scale);
			matrix_translate(matrix_model, -kv6->xpiv, -kv6->zpiv, -kv6->ypiv);
			matrix_upload();

#ifndef GLX_PROGRAMMABLE
			/* Compatibility meshes otherwise use only GL_LIGHT0, which has no
			   flashlight/point lights and is black at 0% sunlight. The GLSL 120
			   path consumes the same frame lights as terrain and KV6 points. */
			bool dynamic_model = lighting_model_begin(kv6_light_scale);
			if(dynamic_model && kv6->colorize)
				lighting_model_tint(kv6->red, kv6->green, kv6->blue);
#endif
			glx_displaylist_draw(kv6->display_list + 0, GLX_DISPLAYLIST_NORMAL);

#if !defined(OPENGL_ES) && !defined(OPENGL_CORE)
			if(!kv6->colorize)
				glEnable(GL_TEXTURE_2D);
#endif

			switch(team) {
				case TEAM_1:
#ifndef OPENGL_CORE
					glTexEnvfv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR,
							   (float[]) {gamestate.team_1.red * 0.75F / 255.0F,
										  gamestate.team_1.green * 0.75F / 255.0F,
										  gamestate.team_1.blue * 0.75F / 255.0F, 1.0F});
#endif
					glx_set_team_color(gamestate.team_1.red * 0.75F / 255.0F,
									   gamestate.team_1.green * 0.75F / 255.0F,
									   gamestate.team_1.blue * 0.75F / 255.0F);
					break;
				case TEAM_2:
#ifndef OPENGL_CORE
					glTexEnvfv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR,
							   (float[]) {gamestate.team_2.red * 0.75F / 255.0F,
										  gamestate.team_2.green * 0.75F / 255.0F,
										  gamestate.team_2.blue * 0.75F / 255.0F, 1.0F});
#endif
					glx_set_team_color(gamestate.team_2.red * 0.75F / 255.0F,
									   gamestate.team_2.green * 0.75F / 255.0F,
									   gamestate.team_2.blue * 0.75F / 255.0F);
					break;
				default:
#ifndef OPENGL_CORE
					glTexEnvfv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, (float[]) {0, 0, 0, 1});
#endif
					glx_set_team_color(0.0F, 0.0F, 0.0F);
			}

#ifndef GLX_PROGRAMMABLE
			if(dynamic_model) {
				if(team == TEAM_1)
					lighting_model_tint(gamestate.team_1.red * 0.75F / 255.0F,
										gamestate.team_1.green * 0.75F / 255.0F,
										gamestate.team_1.blue * 0.75F / 255.0F);
				else if(team == TEAM_2)
					lighting_model_tint(gamestate.team_2.red * 0.75F / 255.0F,
										gamestate.team_2.green * 0.75F / 255.0F,
										gamestate.team_2.blue * 0.75F / 255.0F);
				else
					lighting_model_tint(0.0F, 0.0F, 0.0F);
			}
#endif
			glx_displaylist_draw(kv6->display_list + 1, GLX_DISPLAYLIST_NORMAL);

			/* KV6 paths leave the shader tint neutral for the next draw. */
			glx_set_team_color(1.0F, 1.0F, 1.0F);
#ifndef GLX_PROGRAMMABLE
			if(dynamic_model)
				lighting_model_end();
#endif
			matrix_pop(matrix_model);

		glBindTexture(GL_TEXTURE_2D, 0);
#ifndef OPENGL_CORE
		glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
#if !defined(OPENGL_ES)
		glDisable(GL_TEXTURE_2D);
#endif

			glDisable(GL_NORMALIZE);
			glDisable(GL_COLOR_MATERIAL);
			glDisable(GL_LIGHT0);
			glDisable(GL_LIGHTING);
#endif
		}
	} else {
		// render like on voxlap
		if(!kv6->has_display_list) {
			/* High-resolution skins can exceed mobile thread stack limits. */
			size_t count = (size_t)kv6->voxel_count;
			if(count > SIZE_MAX / (6 * sizeof(float))) {
				log_warn("KV6 point workspace is too large");
				return;
			}
			float (*vertices)[count * 3] = malloc(2 * sizeof(*vertices));
			uint8_t (*colors)[count * 4] = malloc(2 * sizeof(*colors));
			int8_t (*normals)[count * 3] = malloc(2 * sizeof(*normals));
			if(!vertices || !colors || !normals) {
				free(vertices); free(colors); free(normals);
				log_warn("Could not allocate KV6 point workspace");
				return;
			}
			kv6->has_display_list = true;

			int cnt[2] = {0, 0};

			glx_displaylist_create(kv6->display_list + 0, !kv6->colorize, true);
			glx_displaylist_create(kv6->display_list + 1, false, true);

			for(int i = 0; i < kv6->voxel_count; i++) {
				int b = red(kv6->voxels[i].color);
				int g = green(kv6->voxels[i].color);
				int r = blue(kv6->voxels[i].color);
				int a = alpha(kv6->voxels[i].color);

				int ind = ((r | g | b) == 0) ? 1 : 0;

				colors[ind][(size_t)cnt[ind] * 4 + 0] = r;
				colors[ind][(size_t)cnt[ind] * 4 + 1] = g;
				colors[ind][(size_t)cnt[ind] * 4 + 2] = b;
				colors[ind][(size_t)cnt[ind] * 4 + 3] = 255;

				normals[ind][(size_t)cnt[ind] * 3 + 0] = kv6_normals[a][0] * 127;
				normals[ind][(size_t)cnt[ind] * 3 + 1] = -kv6_normals[a][2] * 127;
				normals[ind][(size_t)cnt[ind] * 3 + 2] = kv6_normals[a][1] * 127;

				vertices[ind][(size_t)cnt[ind] * 3 + 0] = (kv6->voxels[i].x - kv6->xpiv + 0.5F) * kv6->scale;
				vertices[ind][(size_t)cnt[ind] * 3 + 1] = (kv6->voxels[i].z - kv6->zpiv + 0.5F) * kv6->scale;
				vertices[ind][(size_t)cnt[ind] * 3 + 2] = (kv6->voxels[i].y - kv6->ypiv + 0.5F) * kv6->scale;

				cnt[ind]++;
			}

			glx_displaylist_update(kv6->display_list + 0, cnt[0], GLX_DISPLAYLIST_POINTS, colors[0], vertices[0],
								   normals[0], NULL);

			glx_displaylist_update(kv6->display_list + 1, cnt[1], GLX_DISPLAYLIST_POINTS, colors[1], vertices[1],
								   normals[1], NULL);
			free(vertices); free(colors); free(normals);

			if(kv6_program < 0) {
#if defined(GLX_PROGRAMMABLE)
				if(model_programmable_active()) {
					/* Portable KV6 point shader with explicit vertex attributes. Its
					   flashlight fill matches lighting.c: fill *= range. Point
					   sizes are subject to the driver's supported range. */
					kv6_program_explicit
						= glx_shader(kv6_explicit_vertex, kv6_explicit_fragment);
				if(kv6_program_explicit) {
					log_info("KV6 explicit-attribute shader compiled (program %u)", kv6_program_explicit);
					glx_use_program(kv6_program_explicit);
					GLint loc = glx_uniform_location(kv6_program_explicit, "u_TeamColor");
					if(loc >= 0)
						glUniform4f(loc, 1.0F, 1.0F, 1.0F, 1.0F);
					glx_use_program(0);
				}
				kv6_program = 0;
				}
#endif
#if !defined(GLX_PROGRAMMABLE)
				kv6_program
					= glx_shader(kv6_compat_vertex, kv6_compat_fragment);
#endif
			}
		}

		float near_plane_height
			= (float)settings.window_height / (2.0F * tan(glm_persp_fovy(matrix_projection) / 2.0F));

		float len_x = len3D(matrix_model[0][0], matrix_model[1][0], matrix_model[2][0]);
		float len_y = len3D(matrix_model[0][1], matrix_model[1][1], matrix_model[2][1]);
		float len_z = len3D(matrix_model[0][2], matrix_model[1][2], matrix_model[2][2]);

#if defined(GLX_PROGRAMMABLE)
		if(model_programmable_active()) {
			/* Programmable renderer: use the explicit-attribute KV6 shader. */
			int prog = kv6_program_explicit;
			if(prog) {
				mat4 mv, mvp;
				glmc_mat4_mul(matrix_view, matrix_model, mv);
				glmc_mat4_mul(matrix_projection, mv, mvp);
				glx_use_program(prog);
#ifdef OPENGL_CORE
				glEnable(GL_PROGRAM_POINT_SIZE);
#endif
				glUniform1f(glx_uniform_location(prog, "dist_factor"),
							glx_fog ? 1.0F / settings.render_distance : 0.0F);
				glUniform1f(glx_uniform_location(prog, "size"),
							1.414F * near_plane_height * kv6->scale * (len_x + len_y + len_z) / 3.0F);
				glUniform1f(glx_uniform_location(prog, "light_scale"), kv6_light_scale);
				float fog[3];
				fog_color_render(fog);
				glUniform3f(glx_uniform_location(prog, "fog"), fog[0], fog[1], fog[2]);
				glUniform3f(glx_uniform_location(prog, "camera"), camera_x, camera_y, camera_z);
				glUniformMatrix4fv(glx_uniform_location(prog, "model"), 1, 0, (float*)matrix_model);
				glUniformMatrix4fv(glx_uniform_location(prog, "u_MVP"), 1, GL_FALSE, (float*)mvp);
				lighting_apply_program((unsigned int)prog);
			}
#ifdef OPENGL_CORE
			else {
				/* Keep optional point models renderable if their specialized
				   shader fails: the mandatory default Core shader is a safe,
				   one-pixel point fallback. */
				glx_use_default_shader();
				matrix_upload();
			}
#endif
		}
#ifndef OPENGL_CORE
		else {
#endif
#endif
#ifndef OPENGL_CORE
#if !defined(GLX_PROGRAMMABLE)
		if(!glx_version || !kv6_program) {
			/* Shader compilation already logged the failure. Use the fixed
			   pipeline instead of binding program zero with shader uniforms. */
			if(glx_version) glx_use_program(0);
#else
		if(!glx_version) {
#endif
			glPointParameterfv(GL_POINT_DISTANCE_ATTENUATION, (float[]) {0.0F, 0.0F, 1.0F});
			glPointSize(1.414F * near_plane_height * kv6->scale * (len_x + len_y + len_z) / 3.0F);
			glEnable(GL_LIGHTING);
			glEnable(GL_LIGHT0);
			glEnable(GL_COLOR_MATERIAL);
#ifndef OPENGL_ES
			glColorMaterial(GL_FRONT, GL_AMBIENT_AND_DIFFUSE);
#endif
			glEnable(GL_NORMALIZE);
		}

#if !defined(GLX_PROGRAMMABLE)
		if(glx_version && kv6_program) {
#else
		if(glx_version) {
#endif
			glEnable(GL_PROGRAM_POINT_SIZE);
			glx_use_program(kv6_program);
			glUniform1f(glx_uniform_location(kv6_program, "dist_factor"),
						glx_fog ? 1.0F / settings.render_distance : 0.0F);
			glUniform1f(glx_uniform_location(kv6_program, "size"),
						1.414F * near_plane_height * kv6->scale * (len_x + len_y + len_z) / 3.0F);
			float fog[3];
			fog_color_render(fog);
			glUniform3f(glx_uniform_location(kv6_program, "fog"), fog[0], fog[1], fog[2]);
			glUniform3f(glx_uniform_location(kv6_program, "camera"), camera_x, camera_y, camera_z);
			glUniformMatrix4fv(glx_uniform_location(kv6_program, "model"), 1, 0, (float*)matrix_model);
			/* The compat shader declares light_scale (line 502) but nothing
			   uploaded it, so point models ignored the sun-occlusion scale the
			   mesh path applies: a partially occluded model stayed fully lit. */
			glUniform1f(glx_uniform_location(kv6_program, "light_scale"), kv6_light_scale);
			lighting_apply_program((unsigned int)kv6_program);
		}
#if defined(GLX_PROGRAMMABLE)
		}
#endif
#endif /* !OPENGL_CORE */
		if(settings.multisamples)
			glDisable(GL_MULTISAMPLE);

		if(kv6->colorize) {
			glColor3f(kv6->red, kv6->green, kv6->blue);
#ifdef OPENGL_CORE
			if(model_programmable_active())
				glx_set_team_color(kv6->red, kv6->green, kv6->blue);
#endif
		}

		glx_displaylist_draw(kv6->display_list + 0, GLX_DISPLAYLIST_POINTS);

		switch(team) {
			case TEAM_1:
				glColor3ub(gamestate.team_1.red * 0.75F, gamestate.team_1.green * 0.75F, gamestate.team_1.blue * 0.75F);
				glx_set_team_color(gamestate.team_1.red * 0.75F / 255.0F,
								   gamestate.team_1.green * 0.75F / 255.0F,
								   gamestate.team_1.blue * 0.75F / 255.0F);
				break;
			case TEAM_2:
				glColor3ub(gamestate.team_2.red * 0.75F, gamestate.team_2.green * 0.75F, gamestate.team_2.blue * 0.75F);
				glx_set_team_color(gamestate.team_2.red * 0.75F / 255.0F,
								   gamestate.team_2.green * 0.75F / 255.0F,
								   gamestate.team_2.blue * 0.75F / 255.0F);
				break;
			default:
				glColor3ub(0, 0, 0);
				glx_set_team_color(0.0F, 0.0F, 0.0F);
		}

		glx_displaylist_draw(kv6->display_list + 1, GLX_DISPLAYLIST_POINTS);

		/* KV6 paths leave the shader tint neutral for the next draw. */
		glx_set_team_color(1.0F, 1.0F, 1.0F);

		if(settings.multisamples)
			glEnable(GL_MULTISAMPLE);
#if defined(GLX_PROGRAMMABLE)
		if(model_programmable_active()) {
			if(kv6_program_explicit) {
				glx_use_program(0);
#ifdef OPENGL_CORE
				glDisable(GL_PROGRAM_POINT_SIZE);
#endif
			}
		}
#ifndef OPENGL_CORE
		else {
#endif
#endif
#ifndef OPENGL_CORE
#if !defined(GLX_PROGRAMMABLE)
		if(glx_version && kv6_program) {
#else
		if(glx_version) {
#endif
			glx_use_program(0);
			glDisable(GL_PROGRAM_POINT_SIZE);
		}
#if defined(GLX_PROGRAMMABLE)
		}
#endif
#endif

#ifndef OPENGL_CORE
#if defined(OPENGL_ES)
		if(gles_version < 2) {
#endif
		glDisable(GL_NORMALIZE);
		glDisable(GL_COLOR_MATERIAL);
		glDisable(GL_LIGHT0);
		glDisable(GL_LIGHTING);
#if defined(OPENGL_ES)
		}
#endif
#endif
	}
}

/* Rotate the model about its horizontal bounds' center, not the KV6 pivot:
   a reversed model often has an off-center grip pivot. Keep its center in
   place while reversing its muzzle. This applies to mesh and point renderers. */
void kv6_render(struct kv6_t* kv6, unsigned char team) {
    if(!kv6 || !kv6->voxels || kv6->voxel_count <= 0) return;
    if(kv6->flip_yaw) {
        float cx = (kv6->xsiz * 0.5F - kv6->xpiv) * kv6->scale;
        float cz = (kv6->ysiz * 0.5F - kv6->ypiv) * kv6->scale;
        matrix_push(matrix_model);
        matrix_translate(matrix_model, cx, 0.0F, cz);
        matrix_rotate(matrix_model, 180.0F, 0.0F, 1.0F, 0.0F);
        matrix_translate(matrix_model, -cx, 0.0F, -cz);
        matrix_upload();
    }
    kv6_render_unflipped(kv6, team);
    if(kv6->flip_yaw) {
        matrix_pop(matrix_model);
        matrix_upload();
    }
}
