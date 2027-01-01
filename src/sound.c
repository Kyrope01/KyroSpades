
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

/*
 * KyroSpades audio engine v2 — "YSR-flavoured" OpenAL Soft backend.
 *
 * What this adds over the old plain-OpenAL backend:
 *   1. HRTF binaural rendering (ITD+ILD: real inter-ear delays, not just
 *      loudness panning). Requested via ALC_HRTF_SOFT context attrs.
 *   2. EFX EAXReverb driven by a YSR-style Monte-Carlo room probe:
 *      4 rays/frame from the listener, 128-entry ring, integrated to the
 *      five YSR scalars (roomVolume/roomArea/roomSize/reflections/
 *      feedbackness), mapped through Sabine (RT60 = 0.161*V/A).
 *   3. Continuous occlusion: 3x3x3 grid probe source->listener; blocked
 *      fraction drives BOTH a gain duck and an HF lowpass (smoother than
 *      YSR's binary 1.0<->0.4 step, more muffled than zerospades' pure LP).
 *   4. Distance air absorption (HF rolloff with range), mild Doppler.
 *   5. Voice management: on source exhaustion, steal the farthest voice.
 *
 * Hard requirement: link against OpenAL SOFT. System OpenAL (esp. Apple's)
 * has neither EFX nor HRTF. Everything degrades gracefully at runtime if
 * EFX is absent (falls back to old behaviour), but don't ship that way.
 */

#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <limits.h>
#include <stdint.h>

#include "common.h"
#include "sound.h"
#include "config.h"
#include "file.h"
#include "log.h"
#include "camera.h"
#include "entitysystem.h"

#ifdef USE_SOUND
int sound_enabled = 1;
#else
int sound_enabled = 0;
#endif

#ifdef USE_SOUND

/* ---- EFX plumbing -------------------------------------------------- */
/* Constants/typedefs inlined so we don't depend on <AL/efx.h> existing;
 * function pointers are fetched at runtime via alGetProcAddress. */

#define ALC_HRTF_SOFT 0x1992
#define AL_EFFECTSLOT_EFFECT 0x0001
#define AL_EFFECT_TYPE 0x8001
#define AL_EFFECT_EAXREVERB 0x8000
#define AL_FILTER_TYPE 0x8001
#define AL_FILTER_LOWPASS 0x0001
#define AL_LOWPASS_GAIN 0x0001
#define AL_LOWPASS_GAINHF 0x0002
#define AL_DIRECT_FILTER 0x20005
#define AL_AUXILIARY_SEND_FILTER 0x20006
#define AL_AIR_ABSORPTION_FACTOR 0x20007
#define AL_EAXREVERB_DENSITY 0x0001
#define AL_EAXREVERB_DIFFUSION 0x0002
#define AL_EAXREVERB_GAIN 0x0003
#define AL_EAXREVERB_GAINHF 0x0004
#define AL_EAXREVERB_DECAY_TIME 0x0006
#define AL_EAXREVERB_DECAY_HFRATIO 0x0007
#define AL_EAXREVERB_REFLECTIONS_GAIN 0x0009
#define AL_EAXREVERB_REFLECTIONS_DELAY 0x000A
#define AL_EAXREVERB_LATE_REVERB_GAIN 0x000C
#define AL_EAXREVERB_LATE_REVERB_DELAY 0x000D

typedef void (*LPALGENEFFECTS)(int, unsigned int*);
typedef void (*LPALDELETEEFFECTS)(int, const unsigned int*);
typedef void (*LPALEFFECTI)(unsigned int, int, int);
typedef void (*LPALEFFECTF)(unsigned int, int, float);
typedef void (*LPALGENAUXSLOTS)(int, unsigned int*);
typedef void (*LPALDELETEAUXSLOTS)(int, const unsigned int*);
typedef void (*LPALAUXSLOTI)(unsigned int, int, int);
typedef void (*LPALGENFILTERS)(int, unsigned int*);
typedef void (*LPALDELETEFILTERS)(int, const unsigned int*);
typedef void (*LPALFILTERI)(unsigned int, int, int);
typedef void (*LPALFILTERF)(unsigned int, int, float);

static LPALGENEFFECTS p_alGenEffects;
static LPALDELETEEFFECTS p_alDeleteEffects;
static LPALEFFECTI p_alEffecti;
static LPALEFFECTF p_alEffectf;
static LPALGENAUXSLOTS p_alGenAuxiliaryEffectSlots;
static LPALDELETEAUXSLOTS p_alDeleteAuxiliaryEffectSlots;
static LPALAUXSLOTI p_alAuxiliaryEffectSloti;
static LPALGENFILTERS p_alGenFilters;
static LPALDELETEFILTERS p_alDeleteFilters;
static LPALFILTERI p_alFilteri;
static LPALFILTERF p_alFilterf;

static int efx_ok = 0;               /* EFX present + wired */
static unsigned int fx_reverb = 0;   /* EAXReverb effect */
static ALCdevice* sound_device = NULL;
static ALCcontext* sound_context = NULL;
static unsigned int fx_slot = 0;     /* aux slot world sources feed */

/* ---- YSR room probe state ------------------------------------------ */

#define ROOM_RING 128
#define ROOM_RAY_RANGE 40.0F
#define ROOM_RAYS_MAX 16 /* absolute cap for the ray count below */

/* ---- audio tuning knobs (tuned in-game via temporary sliders, now baked) --
 * Change these numbers to re-tune. Ranges are what the old sliders allowed. */
#define SOUND_OCCL_DUCK 0.15F        /* [0..1]  blocked-sound gain duck depth   */
#define SOUND_OCCL_MUFFLE 0.37F      /* [0..1]  blocked-sound HF muffle depth   */
#define SOUND_REVERB_WETNESS 0.91F   /* [0..2]  reverb send level               */
#define SOUND_REVERB_DECAY_MIN 0.10F /* [0.02..2]  shortest reverb tail, sec    */
#define SOUND_REVERB_DECAY_MAX 4.91F /* [2..40]    longest reverb tail, sec     */
#define SOUND_ROOM_RAYS 4            /* [1..16] room-probe rays per frame       */
#define SOUND_OCCL_INTERVAL 4        /* [1..16] re-probe occlusion every N frames */

static float room_dist[ROOM_RING];   /* hit distance, <0 = miss */
static unsigned char room_fb[ROOM_RING]; /* blocked both ways */
static int room_head = 0;
static int room_filled = 0;
static float room_update_timer = 0.0F;

#endif /* USE_SOUND */

struct Sound_source {
        unsigned int openal_handle;
        char local;
        int stick_to_player;
        float base_gain;       /* gain before occlusion duck */
        float x, y, z;         /* world pos (unscaled) for occlusion/steal */
        float occl;            /* smoothed blocked fraction [0..1] */
        unsigned int filter;   /* per-source lowpass, 0 if EFX off */
        unsigned char probe_phase; /* stagger occlusion probes */
};

struct entity_system sound_sources;

struct Sound_wav sound_footstep1;
struct Sound_wav sound_footstep2;
struct Sound_wav sound_footstep3;
struct Sound_wav sound_footstep4;

struct Sound_wav sound_wade1;
struct Sound_wav sound_wade2;
struct Sound_wav sound_wade3;
struct Sound_wav sound_wade4;

struct Sound_wav sound_jump;
struct Sound_wav sound_jump_water;

struct Sound_wav sound_land;
struct Sound_wav sound_land_water;

struct Sound_wav sound_hurt_fall;

struct Sound_wav sound_explode;
struct Sound_wav sound_smoke_hiss;
struct Sound_wav sound_explode_water;
struct Sound_wav sound_grenade_bounce;
struct Sound_wav sound_grenade_pin;

struct Sound_wav sound_pickup;
struct Sound_wav sound_horn;

struct Sound_wav sound_rifle_shoot;
struct Sound_wav sound_rifle_reload;
struct Sound_wav sound_smg_shoot;
struct Sound_wav sound_smg_reload;
struct Sound_wav sound_shotgun_shoot;
struct Sound_wav sound_shotgun_reload;
struct Sound_wav sound_shotgun_cock;

struct Sound_wav sound_hitground;
struct Sound_wav sound_hitplayer;
struct Sound_wav sound_headshot;
struct Sound_wav sound_hitbody;
struct Sound_wav sound_build;

struct Sound_wav sound_spade_woosh;
struct Sound_wav sound_spade_whack;

struct Sound_wav sound_death;
struct Sound_wav sound_kill;
struct Sound_wav sound_beep1;
struct Sound_wav sound_beep2;
struct Sound_wav sound_chat;
struct Sound_wav sound_switch;
struct Sound_wav sound_empty;
struct Sound_wav sound_intro;

struct Sound_wav sound_debris;
struct Sound_wav sound_bounce;
struct Sound_wav sound_impact;

struct Sound_wav sound_zoomin;
struct Sound_wav sound_zoomout;

struct Sound_wav sound_screenshot;
struct Sound_wav sound_rain;
struct Sound_wav sound_snow_storm;
struct Sound_wav sound_dust_storm;
struct Sound_wav sound_lightning[4];

void sound_volume(float vol) {
#ifdef USE_SOUND
        if(sound_enabled)
                alListenerf(AL_GAIN, vol);
#endif
}

static int rain_playing = 0;
#ifdef USE_SOUND
static ALuint rain_source = 0;
// Rain fade state. Matches Mineclonia rain.lua which uses
// core.sound_fade(handle, -0.5, 0.0) — i.e. fade out at -0.5 gain/sec toward 0.
// 0 = idle, 1 = playing (full gain), 2 = fading out
static int rain_fade_state = 0;
static float rain_gain = 0.0F;
#define RAIN_FADE_RATE 0.5F       // gain change per second (Mineclonia: -0.5)
#define RAIN_TARGET_GAIN 1.0F // full volume when active (Mineclonia starts at full)
#endif

void sound_rain_start(void) {
#ifdef USE_SOUND
        if(!sound_enabled)
                return;
        if(!sound_rain.openal_buffer)
                return;
        // If currently fading out, just cancel the fade and snap back to full volume.
        if(rain_fade_state == 2) {
                rain_fade_state = 1;
                rain_gain = RAIN_TARGET_GAIN;
                if(rain_source)
                        alSourcef(rain_source, AL_GAIN, rain_gain);
                return;
        }
        if(rain_playing)
                return;
        alGetError();
        alGenSources(1, &rain_source);
        if(alGetError() != AL_NO_ERROR || !rain_source) {
                if(rain_source) alDeleteSources(1, &rain_source);
                rain_source = 0;
                log_warn("Unable to allocate rain source");
                return;
        }
        alSourcei(rain_source, AL_LOOPING, AL_TRUE);
        alSourcef(rain_source, AL_GAIN, RAIN_TARGET_GAIN);
        alSource3f(rain_source, AL_POSITION, 0.0F, 0.0F, 0.0F);
        alSourcei(rain_source, AL_SOURCE_RELATIVE, AL_TRUE);
        alSourcei(rain_source, AL_BUFFER, sound_rain.openal_buffer);
        alSourcePlay(rain_source);
        if(alGetError() != AL_NO_ERROR) {
                alDeleteSources(1, &rain_source);
                rain_source = 0;
                log_warn("Unable to start rain source");
                return;
        }
        rain_playing = 1;
        rain_fade_state = 1;
        rain_gain = RAIN_TARGET_GAIN;
#endif
}

void sound_rain_stop(void) {
#ifdef USE_SOUND
        if(!rain_playing)
                return;
        // Begin fading out instead of cutting abruptly — mirrors Mineclonia's
        // core.sound_fade(handler, -0.5, 0.0). sound_rain_update() finishes the job.
        rain_fade_state = 2;
#endif
}

void sound_rain_update(float dt) {
#ifdef USE_SOUND
        if(rain_fade_state != 2 || !rain_playing)
                return;
        rain_gain -= RAIN_FADE_RATE * dt;
        if(rain_gain <= 0.0F) {
                rain_gain = 0.0F;
                alSourceStop(rain_source);
                alDeleteSources(1, &rain_source);
                rain_source = 0;
                rain_playing = 0;
                rain_fade_state = 0;
        } else {
                alSourcef(rain_source, AL_GAIN, rain_gain);
        }
#endif
}

static int snow_playing = 0;
#ifdef USE_SOUND
static ALuint snow_source = 0;
static int snow_fade_state = 0;
static float snow_gain = 0.0F;
#define SNOW_FADE_RATE 0.5F
#define SNOW_TARGET_GAIN 0.45F
#endif

void sound_snow_start(void) {
#ifdef USE_SOUND
        if(!sound_enabled || !sound_snow_storm.openal_buffer)
                return;
        if(snow_fade_state == 2) {
                snow_fade_state = 1;
                snow_gain = SNOW_TARGET_GAIN;
                if(snow_source)
                        alSourcef(snow_source, AL_GAIN, snow_gain);
                return;
        }
        if(snow_playing)
                return;
        alGetError();
        alGenSources(1, &snow_source);
        if(alGetError() != AL_NO_ERROR || !snow_source) {
                if(snow_source) alDeleteSources(1, &snow_source);
                snow_source = 0;
                log_warn("Unable to allocate snow storm ambience source");
                return;
        }
        alSourcei(snow_source, AL_LOOPING, AL_TRUE);
        alSourcef(snow_source, AL_GAIN, SNOW_TARGET_GAIN);
        alSource3f(snow_source, AL_POSITION, 0.0F, 0.0F, 0.0F);
        alSourcei(snow_source, AL_SOURCE_RELATIVE, AL_TRUE);
        alSourcei(snow_source, AL_BUFFER, sound_snow_storm.openal_buffer);
        alSourcePlay(snow_source);
        if(alGetError() != AL_NO_ERROR) {
                alDeleteSources(1, &snow_source);
                snow_source = 0;
                log_warn("Unable to start snow storm ambience source");
                return;
        }
        snow_playing = 1;
        snow_fade_state = 1;
        snow_gain = SNOW_TARGET_GAIN;
#endif
}

void sound_snow_stop(void) {
#ifdef USE_SOUND
        if(!snow_playing)
                return;
        snow_fade_state = 2;
#endif
}

void sound_snow_update(float dt) {
#ifdef USE_SOUND
        if(snow_fade_state != 2 || !snow_playing)
                return;
        snow_gain -= SNOW_FADE_RATE * dt;
        if(snow_gain <= 0.0F) {
                snow_gain = 0.0F;
                alSourceStop(snow_source);
                alDeleteSources(1, &snow_source);
                snow_source = 0;
                snow_playing = 0;
                snow_fade_state = 0;
        } else {
                alSourcef(snow_source, AL_GAIN, snow_gain);
        }
#endif
}

static int dust_playing = 0;
#ifdef USE_SOUND
static ALuint dust_source = 0;
static int dust_fade_state = 0;
static float dust_gain = 0.0F;
#define DUST_FADE_RATE 0.5F
#define DUST_TARGET_GAIN 0.45F
#endif

void sound_dust_start(void) {
#ifdef USE_SOUND
        if(!sound_enabled || !sound_dust_storm.openal_buffer)
                return;
        if(dust_fade_state == 2) {
                dust_fade_state = 1;
                dust_gain = DUST_TARGET_GAIN;
                if(dust_source)
                        alSourcef(dust_source, AL_GAIN, dust_gain);
                return;
        }
        if(dust_playing)
                return;
        alGetError();
        alGenSources(1, &dust_source);
        if(alGetError() != AL_NO_ERROR || !dust_source) {
                if(dust_source) alDeleteSources(1, &dust_source);
                dust_source = 0;
                log_warn("Unable to allocate dust storm ambience source");
                return;
        }
        alSourcei(dust_source, AL_LOOPING, AL_TRUE);
        alSourcef(dust_source, AL_GAIN, DUST_TARGET_GAIN);
        alSource3f(dust_source, AL_POSITION, 0.0F, 0.0F, 0.0F);
        alSourcei(dust_source, AL_SOURCE_RELATIVE, AL_TRUE);
        alSourcei(dust_source, AL_BUFFER, sound_dust_storm.openal_buffer);
        alSourcePlay(dust_source);
        if(alGetError() != AL_NO_ERROR) {
                alDeleteSources(1, &dust_source);
                dust_source = 0;
                log_warn("Unable to start dust storm ambience source");
                return;
        }
        dust_playing = 1;
        dust_fade_state = 1;
        dust_gain = DUST_TARGET_GAIN;
#endif
}

void sound_dust_stop(void) {
#ifdef USE_SOUND
        if(!dust_playing)
                return;
        dust_fade_state = 2;
#endif
}

void sound_dust_update(float dt) {
#ifdef USE_SOUND
        if(dust_fade_state != 2 || !dust_playing)
                return;
        dust_gain -= DUST_FADE_RATE * dt;
        if(dust_gain <= 0.0F) {
                dust_gain = 0.0F;
                alSourceStop(dust_source);
                alDeleteSources(1, &dust_source);
                dust_source = 0;
                dust_playing = 0;
                dust_fade_state = 0;
        } else {
                alSourcef(dust_source, AL_GAIN, dust_gain);
        }
#endif
}

#ifdef USE_SOUND

static float randf(void) {
        return ms_rand() / 32767.0F;
}

/* ---- voice stealing ------------------------------------------------ */

struct steal_ctx {
        struct Sound_source* victim;
        float best_d2;
};

static bool sound_steal_visit(void* obj, void* user) {
        struct Sound_source* s = (struct Sound_source*)obj;
        struct steal_ctx* c = (struct steal_ctx*)user;
        /* Stolen voices stay in the entity list until the next update. Never
         * select the same dead victim again when several sounds start in one
         * frame, otherwise the retry has no voice to allocate. */
        if(!s->openal_handle || s->local)
                return false;
        float d2 = distance3D(camera_x, camera_y, camera_z, s->x, s->y, s->z);
        if(d2 > c->best_d2) {
                c->best_d2 = d2;
                c->victim = s;
        }
        return false;
}

static void sound_source_free(struct Sound_source* s) {
        if(s->openal_handle) alDeleteSources(1, &s->openal_handle);
        s->openal_handle = 0;
        if(s->filter && p_alDeleteFilters)
                p_alDeleteFilters(1, &s->filter);
        s->filter = 0;
}

/* ---- occlusion ------------------------------------------------------ */

/* 3x3x3 grid (+-0.2u) around the source, ray each point -> listener.
 * Returns blocked fraction [0..1]. Continuous, unlike YSR's 1.0/0.4 step.
 *
 * Uses block-only camera_hit_terrain(): audio only cares about
 * blocks, and the mask variant ran the full player hitbox test for every
 * player in range on all 27 rays of every playing source, every 4th frame -
 * the cost that made occlusion spike the moment a fight started. The range
 * here is each sample's distance to the listener, so a quiet sound three
 * blocks away walks approximately three blocks, not 128. */
static float sound_occlusion_probe(float sx, float sy, float sz) {
        float dx = camera_x - sx, dy = camera_y - sy, dz = camera_z - sz;
        float dist = sqrtf(dx * dx + dy * dy + dz * dz);
        if(!isfinite(dist) || dist < 1.0F)
                return 0.0F;

        int blocked = 0;
        struct Camera_HitType hit;
        for(int ix = -1; ix <= 1; ix++) {
                for(int iy = -1; iy <= 1; iy++) {
                        for(int iz = -1; iz <= 1; iz++) {
                                float ox = sx + ix * 0.2F, oy = sy + iy * 0.2F, oz = sz + iz * 0.2F;
                                float rx = camera_x - ox, ry = camera_y - oy, rz = camera_z - oz;
                                float sample_dist = sqrtf(rx * rx + ry * ry + rz * rz);
                                camera_hit_terrain(&hit, ox, oy, oz, rx, ry, rz, sample_dist);
                                if(hit.type == CAMERA_HITTYPE_BLOCK && hit.distance < sample_dist - 0.5F)
                                        blocked++;
                        }
                }
        }
        return blocked / 27.0F;
}

static void sound_apply_occlusion(struct Sound_source* s) {
        /* Tuned knobs (were live sliders during dev, now baked in).
         * duck: 1.0 (clear) -> (1 - OCCL_DUCK) when fully buried
         * HF:   1.0 (clear) -> (1 - OCCL_MUFFLE) when fully buried */
        float duck = 1.0F - s->occl * SOUND_OCCL_DUCK;
        float hf = 1.0F - s->occl * SOUND_OCCL_MUFFLE;
        alSourcef(s->openal_handle, AL_GAIN, s->base_gain * duck);
        if(efx_ok && s->filter) {
                p_alFilterf(s->filter, AL_LOWPASS_GAIN, 1.0F);
                p_alFilterf(s->filter, AL_LOWPASS_GAINHF, hf);
                alSourcei(s->openal_handle, AL_DIRECT_FILTER, s->filter);
        }
}

/* ---- room probe (YSR verbatim math) --------------------------------- */

static void sound_room_probe(void) {
        struct Camera_HitType hit;
        int rays = SOUND_ROOM_RAYS;
        if(rays < 1) rays = 1;
        if(rays > ROOM_RAYS_MAX) rays = ROOM_RAYS_MAX;
        for(int i = 0; i < rays; i++) {
                /* random direction on sphere */
                float a = randf() * 2.0F * PI, c = randf() * 2.0F - 1.0F;
                float sc = sqrtf(1.0F - c * c);
                float rx = cosf(a) * sc, ry = c, rz = sinf(a) * sc;

                float d = -1.0F;
                unsigned char fb = 0;
                camera_hit_terrain(&hit, camera_x, camera_y, camera_z, rx, ry, rz, ROOM_RAY_RANGE);
                if(hit.type == CAMERA_HITTYPE_BLOCK) {
                        d = hit.distance;
                        camera_hit_terrain(&hit, camera_x, camera_y, camera_z, -rx, -ry, -rz, ROOM_RAY_RANGE);
                        fb = (hit.type == CAMERA_HITTYPE_BLOCK);
                }

                room_dist[room_head] = d;
                room_fb[room_head] = fb;
                room_head = (room_head + 1) % ROOM_RING;
                if(room_filled < ROOM_RING)
                        room_filled++;
        }
}

static void sound_room_apply(void) {
        if(!efx_ok || room_filled < ROOM_RING / 2)
                return;

        int hits = 0, fbs = 0;
        float vol = 0.0F, area = 0.0F, size = 0.0F;
        for(int i = 0; i < room_filled; i++) {
                if(room_dist[i] >= 0.0F) {
                        hits++;
                        vol += room_dist[i] * room_dist[i];
                        area += room_dist[i];
                        size += room_dist[i];
                        fbs += room_fb[i];
                }
        }

        float reflections = (float)hits / room_filled;
        float feedbackness = (float)fbs / room_filled;
        float roomVolume, roomArea;

        if(reflections > 0.25F) {
                roomVolume = (vol / hits) * (4.0F / 3.0F) * PI;
                roomArea = (area / hits) * 4.0F * PI;
        } else {
                /* open sky: canned small values, reverb fades out */
                roomVolume = 8.0F;
                roomArea = 24.0F;
        }

        /* A listener inside solid terrain can yield all zero-distance hits. */
        if(roomArea <= 0.0F) { roomVolume = 8.0F; roomArea = 24.0F; }

        /* Sabine (zerospades mapping) */
        float decay = 0.161F * roomVolume / roomArea / 0.4F;
        float decay_min = SOUND_REVERB_DECAY_MIN;
        float decay_max = SOUND_REVERB_DECAY_MAX;
        if(decay_max < decay_min) decay_max = decay_min;
        if(decay < decay_min) decay = decay_min;
        if(decay > decay_max) decay = decay_max;

        float late = powf(reflections, 4.0F) * powf(feedbackness, 3.0F) * 0.34F;
        float refl = reflections * reflections * 0.16F;
        float sz = hits > 0 ? size / hits : 0.0F;

        p_alEffectf(fx_reverb, AL_EAXREVERB_DECAY_TIME, decay);
        p_alEffectf(fx_reverb, AL_EAXREVERB_LATE_REVERB_GAIN, fminf(late, 10.0F));
        p_alEffectf(fx_reverb, AL_EAXREVERB_REFLECTIONS_GAIN, fminf(refl, 3.16F));
        p_alEffectf(fx_reverb, AL_EAXREVERB_REFLECTIONS_DELAY, fminf(sz / 343.0F, 0.3F));
        p_alEffectf(fx_reverb, AL_EAXREVERB_LATE_REVERB_DELAY, fminf(sz / 343.0F * 2.0F, 0.1F));
        p_alEffectf(fx_reverb, AL_EAXREVERB_DIFFUSION, fminf(reflections + 0.3F, 1.0F));
        p_alEffectf(fx_reverb, AL_EAXREVERB_GAIN, SOUND_REVERB_WETNESS * reflections);
        p_alEffectf(fx_reverb, AL_EAXREVERB_GAINHF, 0.6F);
        p_alEffectf(fx_reverb, AL_EAXREVERB_DECAY_HFRATIO, 0.7F);
        /* re-attach updated effect */
        p_alAuxiliaryEffectSloti(fx_slot, AL_EFFECTSLOT_EFFECT, fx_reverb);
}

#endif /* USE_SOUND */

static void sound_createEx(enum sound_space option, struct Sound_wav* w, float x, float y, float z, float vx, float vy,
                                                   float vz, int player, float gain) {
#ifdef USE_SOUND
        if(!sound_enabled || !w || !w->openal_buffer)
                return;

        struct Sound_source s = (struct Sound_source) {
                .local = option == SOUND_LOCAL,
                .stick_to_player = player,
                .x = x, .y = y, .z = z,
                .occl = 0.0F,
                .filter = 0,
                .probe_phase = (unsigned char)(ms_rand() % (SOUND_OCCL_INTERVAL < 1 ? 1 : SOUND_OCCL_INTERVAL)),
        };

        alGetError();
        alGenSources(1, &s.openal_handle);

        if(alGetError() != AL_NO_ERROR || !s.openal_handle) {
                if(s.openal_handle) alDeleteSources(1, &s.openal_handle);
                s.openal_handle = 0;
                /* out of voices: steal the farthest world source and retry */
                struct steal_ctx c = {NULL, -1.0F};
                entitysys_iterate(&sound_sources, &c, sound_steal_visit);
                if(!c.victim)
                        return;
                sound_source_free(c.victim);
                /* mark victim dead; its entity gets reaped next update */
                c.victim->openal_handle = 0;
                c.victim->stick_to_player = -1;
                alGetError();
                alGenSources(1, &s.openal_handle);
                if(alGetError() != AL_NO_ERROR || !s.openal_handle) {
                        if(s.openal_handle) alDeleteSources(1, &s.openal_handle);
                        return;
                }
        }

        float pitch = 1.0F;

        if(w == &sound_rifle_shoot || w == &sound_smg_shoot || w == &sound_shotgun_shoot) {
                pitch = 0.9F + randf() * 0.2F;
                gain = 3.0F;
        }

        s.base_gain = gain;

        alSourcef(s.openal_handle, AL_PITCH, pitch);
        alSourcef(s.openal_handle, AL_GAIN, gain);
        /* OpenSpades-style inverse attenuation keeps a faint long-range tail
         * instead of cutting world sounds to zero at each wav's max distance.
         * Local sources need a positive reference to avoid a 0/0 formula even
         * though their zero rolloff makes them non-attenuating. */
        alSourcef(s.openal_handle, AL_REFERENCE_DISTANCE, s.local ? 1.0F : 15.0F);
        alSourcef(s.openal_handle, AL_MAX_DISTANCE, s.local ? 2048.0F : 1e10F);
        alSourcef(s.openal_handle, AL_ROLLOFF_FACTOR, s.local ? 0.0F : 1.0F);
        alSource3f(s.openal_handle, AL_POSITION, s.local ? 0.0F : x * SOUND_SCALE, s.local ? 0.0F : y * SOUND_SCALE,
                           s.local ? 0.0F : z * SOUND_SCALE);
        alSource3f(s.openal_handle, AL_VELOCITY, s.local ? 0.0F : vx * SOUND_SCALE, s.local ? 0.0F : vy * SOUND_SCALE,
                           s.local ? 0.0F : vz * SOUND_SCALE);
        alSourcei(s.openal_handle, AL_SOURCE_RELATIVE, s.local);
        alSourcei(s.openal_handle, AL_LOOPING, AL_FALSE);
        alSourcei(s.openal_handle, AL_BUFFER, w->openal_buffer);
        if(alGetError() != AL_NO_ERROR) {
                sound_source_free(&s);
                return;
        }

        if(efx_ok && !s.local) {
                /* world sources feed the room reverb + get an occlusion filter */
                alSource3i(s.openal_handle, AL_AUXILIARY_SEND_FILTER, fx_slot, 0, 0);
                alSourcef(s.openal_handle, AL_AIR_ABSORPTION_FACTOR, 1.0F);
                alGetError();
                p_alGenFilters(1, &s.filter);
                if(alGetError() == AL_NO_ERROR && s.filter) {
                        p_alFilteri(s.filter, AL_FILTER_TYPE, AL_FILTER_LOWPASS);
                        if(alGetError() != AL_NO_ERROR) {
                                p_alDeleteFilters(1, &s.filter);
                                s.filter = 0;
                        }
                } else {
                        if(s.filter) p_alDeleteFilters(1, &s.filter);
                        s.filter = 0;
                }
                /* first occlusion answer immediately, so shots behind walls
                 * never pop at full brightness for a frame */
                s.occl = sound_occlusion_probe(x, y, z);
                struct Sound_source* sp = &s;
                sound_apply_occlusion(sp);
        }

        alSourcePlay(s.openal_handle);

        if(alGetError() == AL_NO_ERROR) {
                entitysys_add(&sound_sources, &s);
        } else {
                sound_source_free(&s);
        }
#endif
}

void sound_create_sticky(struct Sound_wav* w, struct Player* player, int player_id) {
        if(!player || player_id < 0 || player_id >= PLAYERS_MAX) return;
        sound_createEx(SOUND_WORLD, w, player->pos.x, player->pos.y, player->pos.z, 0.0F, 0.0F, 0.0F, player_id, 1.0F);
}

void sound_create(enum sound_space option, struct Sound_wav* w, float x, float y, float z) {
        sound_createEx(option, w, x, y, z, 0.0F, 0.0F, 0.0F, -1, 1.0F);
}

/* The gain-carrying play: same seat, same distances, a quieter voice. */
void sound_create_volume(enum sound_space option, struct Sound_wav* w, float x, float y, float z, float vol) {
        sound_createEx(option, w, x, y, z, 0.0F, 0.0F, 0.0F, -1, vol);
}

void sound_velocity(struct Sound_source* s, float vx, float vy, float vz) {
#ifdef USE_SOUND
        if(!sound_enabled || s->local)
                return;
        alSource3f(s->openal_handle, AL_VELOCITY, vx * SOUND_SCALE, vy * SOUND_SCALE, vz * SOUND_SCALE);
#endif
}

void sound_position(struct Sound_source* s, float x, float y, float z) {
#ifdef USE_SOUND
        if(!sound_enabled || s->local)
                return;

        s->x = x;
        s->y = y;
        s->z = z;
        alSource3f(s->openal_handle, AL_POSITION, x * SOUND_SCALE, y * SOUND_SCALE, z * SOUND_SCALE);
#endif
}

#ifdef USE_SOUND
static unsigned int sound_frame = 0;

static bool sound_update_single(void* obj, void* user) {
        struct Sound_source* s = (struct Sound_source*)obj;

        if(!s->openal_handle) /* stolen voice */
                return true;
        if(s->stick_to_player >= PLAYERS_MAX) s->stick_to_player = -1;

        int source_state;
        alGetSourcei(s->openal_handle, AL_SOURCE_STATE, &source_state);
        if(source_state == AL_STOPPED || (s->stick_to_player >= 0 && !players[s->stick_to_player].connected)) {
                sound_source_free(s);
                return true;
        }

        if(s->stick_to_player >= 0) {
                sound_position(s, players[s->stick_to_player].pos.x, players[s->stick_to_player].pos.y,
                                           players[s->stick_to_player].pos.z);
                sound_velocity(s, players[s->stick_to_player].physics.velocity.x,
                                           players[s->stick_to_player].physics.velocity.y,
                                           players[s->stick_to_player].physics.velocity.z);
        }

        /* Probe after updating sticky positions. Stagger re-probes across
         * SOUND_OCCL_INTERVAL frames so they do not all run together. */
        int interval = SOUND_OCCL_INTERVAL < 1 ? 1 : SOUND_OCCL_INTERVAL;
        if(efx_ok && !s->local && ((sound_frame % interval) == (s->probe_phase % interval))) {
                float target = sound_occlusion_probe(s->x, s->y, s->z);
                s->occl += (target - s->occl) * 0.5F; /* smooth, no zipper */
                sound_apply_occlusion(s);
        }

        return false;
}
#endif

void sound_deinit(void) {
#ifdef USE_SOUND
	if(sound_enabled) {
		if(rain_source) {
			alSourceStop(rain_source);
			alDeleteSources(1, &rain_source);
			rain_source = 0;
		}
		if(snow_source) {
			alSourceStop(snow_source);
			alDeleteSources(1, &snow_source);
			snow_source = 0;
		}
		if(dust_source) {
			alSourceStop(dust_source);
			alDeleteSources(1, &dust_source);
			dust_source = 0;
		}
		snow_fade_state = 0;
		snow_gain = 0.0F;
		dust_fade_state = 0;
		dust_gain = 0.0F;
		for(size_t k = 0; k < sound_sources.count; k++) {
			struct Sound_source* source = (struct Sound_source*)sound_sources.buffer + k;
			if(source->openal_handle || source->filter) sound_source_free(source);
		}
                if(fx_slot && p_alDeleteAuxiliaryEffectSlots) p_alDeleteAuxiliaryEffectSlots(1, &fx_slot);
                if(fx_reverb && p_alDeleteEffects) p_alDeleteEffects(1, &fx_reverb);
	}
        fx_slot = fx_reverb = 0;
        efx_ok = 0;
        rain_playing = rain_fade_state = 0;
        rain_gain = 0.0F;
        snow_playing = 0;
        dust_playing = 0;
        room_head = room_filled = 0;
        sound_enabled = 0;
        if(sound_context) {
                alcMakeContextCurrent(NULL);
                alcDestroyContext(sound_context);
                sound_context = NULL;
        }
        if(sound_device) {
                alcCloseDevice(sound_device);
                sound_device = NULL;
        }
	entitysys_destroy(&sound_sources);
#endif
}

void sound_update() {
#ifdef USE_SOUND
        if(!sound_enabled)
                return;

        sound_frame++;

        /* OpenAL builds the listener basis from a forward vector plus an up
         * vector that must not be parallel to it. The up vector used to be
         * hardcoded to (0, 1, 0), which is exactly the forward direction when
         * looking straight up (camera_rot_y clamps to EPSILON) or straight down
         * (clamps to 3.14), leaving OpenAL with a degenerate basis and garbage
         * panning. Derive it from the same angles instead: it stays unit length
         * and perpendicular at every pitch, and still reduces to (0, 1, 0) when
         * looking horizontally, so nothing changes at normal pitch. */
        float sh = sin(camera_rot_x), ch = cos(camera_rot_x);
        float sv = sin(camera_rot_y), cv = cos(camera_rot_y);

        float orientation[] = {
                +sh * sv, +cv, +ch * sv,
                -sh * cv, +sv, -ch * cv,
        };

        alListener3f(AL_POSITION, camera_x * SOUND_SCALE, camera_y * SOUND_SCALE, camera_z * SOUND_SCALE);
        alListener3f(AL_VELOCITY, camera_vx * SOUND_SCALE, camera_vy * SOUND_SCALE, camera_vz * SOUND_SCALE);
        alListenerfv(AL_ORIENTATION, orientation);

        if(efx_ok) {
                /* 10 Hz is plenty for a room that changes as you walk; probe
                   and apply together so the raycasts are not paid every frame. */
                if((sound_frame % 6) == 0) {
                        sound_room_probe();
                        sound_room_apply();
                }
        }

        entitysys_iterate(&sound_sources, NULL, sound_update_single);
#endif
}

extern short* drwav_open_and_read_file_s16(const char* filename, unsigned int* channels, unsigned int* sampleRate,
                                                                                   uint64_t* totalSampleCount);
extern short* drwav_open_and_read_memory_s16(const void* data, size_t dataSize, unsigned int* channels,
                                                                                          unsigned int* sampleRate, uint64_t* totalSampleCount);

/* Read + decode a wav file, transparently handling APK assets on Android
 * (dr_wav's fopen() based loader can't see inside the APK). */
static short* sound_read_samples(const char* name, unsigned int* channels, unsigned int* samplerate,
                                                                 uint64_t* samplecount) {
#ifdef USE_ANDROID_FILE
        short* samples = NULL;
        size_t file_len = 0;
        unsigned char* file_data = file_load_sized(name, &file_len);
        if(file_data) {
                samples = drwav_open_and_read_memory_s16(file_data, file_len, channels, samplerate, samplecount);
                free(file_data);
        }
        return samples;
#else
        return drwav_open_and_read_file_s16(name, channels, samplerate, samplecount);
#endif
}

#ifdef USE_SOUND
/* This bundled dr_wav reports interleaved samples, not frames. Convert all
   channels to mono; retain the old buffer when decoding/uploading fails. */
static int sound_upload(struct Sound_wav* wav, const char* name, float min, float max) {
        unsigned int channels = 0, samplerate = 0;
        uint64_t samplecount = 0;
        short* samples = sound_read_samples(name, &channels, &samplerate, &samplecount);
        if(!samples) return -1;
        if(!channels || !samplerate || samplerate > INT_MAX || !samplecount ||
           samplecount % channels || samplecount > SIZE_MAX / sizeof(short) ||
           samplecount / channels > INT_MAX / sizeof(short)) {
                free(samples);
                return -1;
        }
        size_t frames = (size_t)(samplecount / channels);
        short* audio = samples;
        if(channels > 1) {
                audio = malloc(frames * sizeof(*audio));
                if(!audio) { free(samples); return -1; }
                for(size_t k = 0; k < frames; k++) {
                        int64_t sum = 0;
                        for(unsigned int c = 0; c < channels; c++)
                                sum += samples[k * (size_t)channels + c];
                        audio[k] = (short)(sum / (int64_t)channels);
                }
        }
        ALuint buffer = 0;
        alGetError();
        alGenBuffers(1, &buffer);
        if(alGetError() != AL_NO_ERROR || !buffer) {
                if(buffer) alDeleteBuffers(1, &buffer);
                if(audio != samples) free(audio);
                free(samples);
                return -1;
        }
        alBufferData(buffer, AL_FORMAT_MONO16, audio, (int)(frames * sizeof(*audio)), (int)samplerate);
        int err = alGetError();
        if(audio != samples) free(audio);
        free(samples);
        if(err != AL_NO_ERROR) {
                alDeleteBuffers(1, &buffer);
                return -1;
        }
        if(wav->openal_buffer)
                alDeleteBuffers(1, &wav->openal_buffer);
        wav->openal_buffer = buffer;
        wav->min = min;
        wav->max = max;
        return 0;
}
#endif

int sound_reload(struct Sound_wav* wav, const char* name, float min, float max) {
#ifdef USE_SOUND
        if(!sound_enabled) return 0;
        if(!wav || !name || !file_exists(name)) return -1;
        return sound_upload(wav, name, min, max);
#else
        return -1;
#endif
}

void sound_load(struct Sound_wav* wav, char* name, float min, float max) {
#ifdef USE_SOUND
        if(!sound_enabled || !wav) return;
        wav->openal_buffer = 0;
        wav->min = min;
        wav->max = max;
        if(!name || sound_upload(wav, name, min, max) != 0)
                log_warn("Could not load sound %s; continuing without it", name ? name : "(null)");
#endif
}

#ifdef USE_SOUND
static void sound_efx_init(ALCdevice* device) {
        if(!alcIsExtensionPresent(device, "ALC_EXT_EFX")) {
                log_warn("EFX not available - no reverb/occlusion filtering (use OpenAL Soft!)");
                return;
        }

        p_alGenEffects = (LPALGENEFFECTS)alGetProcAddress("alGenEffects");
        p_alDeleteEffects = (LPALDELETEEFFECTS)alGetProcAddress("alDeleteEffects");
        p_alEffecti = (LPALEFFECTI)alGetProcAddress("alEffecti");
        p_alEffectf = (LPALEFFECTF)alGetProcAddress("alEffectf");
        p_alGenAuxiliaryEffectSlots = (LPALGENAUXSLOTS)alGetProcAddress("alGenAuxiliaryEffectSlots");
        p_alDeleteAuxiliaryEffectSlots = (LPALDELETEAUXSLOTS)alGetProcAddress("alDeleteAuxiliaryEffectSlots");
        p_alAuxiliaryEffectSloti = (LPALAUXSLOTI)alGetProcAddress("alAuxiliaryEffectSloti");
        p_alGenFilters = (LPALGENFILTERS)alGetProcAddress("alGenFilters");
        p_alDeleteFilters = (LPALDELETEFILTERS)alGetProcAddress("alDeleteFilters");
        p_alFilteri = (LPALFILTERI)alGetProcAddress("alFilteri");
        p_alFilterf = (LPALFILTERF)alGetProcAddress("alFilterf");

        if(!p_alGenEffects || !p_alDeleteEffects || !p_alEffecti || !p_alEffectf ||
           !p_alGenAuxiliaryEffectSlots || !p_alDeleteAuxiliaryEffectSlots || !p_alAuxiliaryEffectSloti ||
           !p_alGenFilters || !p_alDeleteFilters || !p_alFilteri || !p_alFilterf) {
                log_warn("Incomplete EFX implementation; effects disabled");
                return;
        }

        alGetError();
        p_alGenEffects(1, &fx_reverb);
        if(alGetError() != AL_NO_ERROR || !fx_reverb) goto fail;
        p_alEffecti(fx_reverb, AL_EFFECT_TYPE, AL_EFFECT_EAXREVERB);
        if(alGetError() != AL_NO_ERROR) goto fail;
        p_alGenAuxiliaryEffectSlots(1, &fx_slot);
        if(alGetError() != AL_NO_ERROR || !fx_slot) goto fail;
        p_alAuxiliaryEffectSloti(fx_slot, AL_EFFECTSLOT_EFFECT, fx_reverb);
        if(alGetError() != AL_NO_ERROR) goto fail;

        for(int i = 0; i < ROOM_RING; i++)
                room_dist[i] = -1.0F;

        efx_ok = 1;
        log_info("EFX reverb + occlusion enabled");
        return;
fail:
        log_warn("Could not initialize EFX reverb; effects disabled");
        if(fx_slot) p_alDeleteAuxiliaryEffectSlots(1, &fx_slot);
        if(fx_reverb) p_alDeleteEffects(1, &fx_reverb);
        fx_slot = fx_reverb = 0;
}
#endif

void sound_init() {
#ifdef USE_SOUND
        entitysys_create(&sound_sources, sizeof(struct Sound_source), 256);

        ALCdevice* device = alcOpenDevice(NULL);

        if(!device) {
                sound_enabled = 0;
                log_warn("Could not open sound device!");
                return;
        }

        /* Request HRTF: real binaural rendering (interaural time delay +
         * level + spectral cues), not loudness-only panning. OpenAL Soft
         * honours this; other implementations ignore unknown attrs. */
        int attrs[] = {ALC_HRTF_SOFT, ALC_TRUE, 0};
        ALCcontext* context = alcCreateContext(device, attrs);
        if(!context)
                context = alcCreateContext(device, NULL); /* picky driver fallback */
        if(!context || !alcMakeContextCurrent(context)) {
                sound_enabled = 0;
                log_warn("Could not enter sound device context!");
                if(context) alcDestroyContext(context);
                alcCloseDevice(device);
                return;
        }
        sound_device = device;
        sound_context = context;
        sound_kill.openal_buffer = 0;

        {
                int hrtf = 0;
                alcGetIntegerv(device, ALC_HRTF_SOFT, 1, &hrtf);
                log_info("HRTF: %s", hrtf ? "on" : "off (stereo panning fallback)");
        }

        alDistanceModel(AL_INVERSE_DISTANCE_CLAMPED);
        alDopplerFactor(0.3F); /* subtle; full doppler sounds cartoonish at AoS speeds */

        sound_efx_init(device);

        sound_volume(settings.volume / 10.0F);

        sound_load(&sound_footstep1, "wav/player/footstep1.wav", 0.1F, 32.0F);
        sound_load(&sound_footstep2, "wav/player/footstep2.wav", 0.1F, 32.0F);
        sound_load(&sound_footstep3, "wav/player/footstep3.wav", 0.1F, 32.0F);
        sound_load(&sound_footstep4, "wav/player/footstep4.wav", 0.1F, 32.0F);

        sound_load(&sound_wade1, "wav/player/wade1.wav", 0.1F, 32.0F);
        sound_load(&sound_wade2, "wav/player/wade2.wav", 0.1F, 32.0F);
        sound_load(&sound_wade3, "wav/player/wade3.wav", 0.1F, 32.0F);
        sound_load(&sound_wade4, "wav/player/wade4.wav", 0.1F, 32.0F);

        sound_load(&sound_jump, "wav/player/jump.wav", 0.1F, 32.0F);
        sound_load(&sound_land, "wav/player/land.wav", 0.1F, 32.0F);
        sound_load(&sound_jump_water, "wav/player/waterjump.wav", 0.1F, 32.0F);
        sound_load(&sound_land_water, "wav/player/waterland.wav", 0.1F, 32.0F);

        sound_load(&sound_explode, "wav/weapons/explode.wav", 0.1F, 53.0F);
        sound_load(&sound_smoke_hiss, "wav/misc/smoke_hiss.wav", 0.1F, 32.0F);
        sound_load(&sound_explode_water, "wav/weapons/waterexplode.wav", 0.1F, 53.0F);
        sound_load(&sound_grenade_bounce, "wav/weapons/grenadebounce.wav", 0.1F, 48.0F);
        sound_load(&sound_grenade_pin, "wav/weapons/pin.wav", 0.1F, 48.0F);

        sound_load(&sound_hurt_fall, "wav/player/fallhurt.wav", 0.1F, 32.0F);

        sound_load(&sound_pickup, "wav/misc/pickup.wav", 0.1F, 1024.0F);
        sound_load(&sound_horn, "wav/misc/horn.wav", 0.1F, 1024.0F);

        sound_load(&sound_rifle_shoot, "wav/weapons/semishoot.wav", 0.1F, 96.0F);
        sound_load(&sound_rifle_reload, "wav/weapons/semireload.wav", 0.1F, 16.0F);
        sound_load(&sound_smg_shoot, "wav/weapons/smgshoot.wav", 0.1F, 96.0F);
        sound_load(&sound_smg_reload, "wav/weapons/smgreload.wav", 0.1F, 16.0F);
        sound_load(&sound_shotgun_shoot, "wav/weapons/shotgunshoot.wav", 0.1F, 96.0F);
        sound_load(&sound_shotgun_reload, "wav/weapons/shotgunreload.wav", 0.1F, 16.0F);
        sound_load(&sound_shotgun_cock, "wav/weapons/cock.wav", 0.1F, 16.0F);

        sound_load(&sound_hitground, "wav/weapons/hitground.wav", 0.1F, 32.0F);
        sound_load(&sound_hitplayer, "wav/weapons/hitplayer.wav", 0.1F, 32.0F);
        sound_load(&sound_headshot, "wav/weapons/headshot.wav", 0.1F, 32.0F);
        sound_load(&sound_hitbody, "wav/weapons/hitbody.wav", 0.1F, 32.0F);
        sound_load(&sound_build, "wav/misc/build.wav", 0.1F, 32.0F);

        sound_load(&sound_spade_woosh, "wav/weapons/woosh.wav", 0.1F, 32.0F);
        sound_load(&sound_spade_whack, "wav/weapons/whack.wav", 0.1F, 32.0F);

        sound_load(&sound_death, "wav/player/death.wav", 0.1F, 24.0F);
        /* Optional kill sound: loaded via sound_reload so a missing
         * wav/kill.wav is ignored instead of crashing the game. */
        sound_reload(&sound_kill, "wav/misc/kill.wav", 0.1F, 1024.0F);
        sound_load(&sound_beep1, "wav/misc/beep1.wav", 0.1F, 1024.0F);
        sound_load(&sound_beep2, "wav/misc/beep2.wav", 0.1F, 1024.0F);
        sound_load(&sound_chat, "wav/misc/chat.wav", 0.1F, 1024.0F);
        sound_load(&sound_switch, "wav/misc/switch.wav", 0.1F, 1024.0F);
        sound_load(&sound_empty, "wav/misc/empty.wav", 0.1F, 1024.0F);
        sound_load(&sound_intro, "wav/misc/intro.wav", 0.1F, 1024.0F);

        sound_load(&sound_debris, "wav/misc/debris.wav", 0.1F, 53.0F);
        sound_load(&sound_bounce, "wav/misc/bounce.wav", 0.1F, 32.0F);
        sound_load(&sound_impact, "wav/misc/impact.wav", 0.1F, 53.0F);

        sound_load(&sound_zoomin, "wav/misc/zoomin.wav", 0.1F, 1024.0F);
        sound_load(&sound_zoomout, "wav/misc/zoomout.wav", 0.1F, 1024.0F);

        sound_load(&sound_screenshot, "wav/misc/screenshot.wav", 0.1F, 1024.0F);

        sound_load(&sound_rain, "wav/weather/weather_rain.wav", 0.1F, 48.0F);
        sound_load(&sound_snow_storm, "wav/weather/snow_storm_ambience.wav", 0.1F, 48.0F);
        sound_load(&sound_dust_storm, "wav/weather/dust_storm_ambience.wav", 0.1F, 48.0F);
        sound_load(&sound_lightning[0], "wav/weather/lightning1.wav", 0.1F, 1024.0F);
        sound_load(&sound_lightning[1], "wav/weather/lightning2.wav", 0.1F, 1024.0F);
        sound_load(&sound_lightning[2], "wav/weather/lightning3.wav", 0.1F, 1024.0F);
        sound_load(&sound_lightning[3], "wav/weather/lightning4.wav", 0.1F, 1024.0F);
#endif
}
