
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

#include <time.h>
#include <sys/stat.h>
#if defined(USE_SDL) && defined(__ANDROID__)
#include <SDL_main.h>
#endif
#if defined(__ANDROID__)
#include <unistd.h>   /* chdir */
#include <SDL.h>      /* SDL_AndroidGet*StoragePath */
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <limits.h>

#include "color_correction.h"
#include "aimtrainer.h"
#include "lodepng/lodepng.h"
#include "common.h"
#include "file.h"
#include "font.h"
#include "weapon.h"
#include "window.h"
#include "rpc.h"
#include "network.h"
#include "demo.h"
#include "sound.h"
#include "map.h"
#include "particle.h"
#include "tracer.h"
#include "camera.h"
#include "cameracontroller.h"
#include "grenade.h"
#include "player.h"
#include "hud.h"
#include "td_server.h"
#include "teamplay_draw.h"
#include "teamplay.h"
#include "chathistory.h"
#include "config.h"
#include "daytime_weather.h"
#include "duststorm.h"
#include "snowstorm.h"
#include "log.h"
#include "ping.h"
#include "updater.h"
#include "matrix.h"
#include "glx.h"
#include "lighting.h"
#include "flashlight_ext.h"
#include "flashlight_glare.h"
#include "muzzleflash.h"
#include "edit_mode.h"
#include "glowing_blocks.h"
#include "smoke_ext.h"
#include "smoke_puff.h"
#include "smoke_ext_store.h"
#include "shadow.h"
#include "water.h"
#include "postprocess.h"
#include "sky.h"
#include "texture.h"
#include "chunk.h"
#include "skins.h"
#include "chatlog.h"
#include "recorder.h"
#include "bloodmarks.h"
#include "damagenumbers.h"
#include "damagefx.h"
#include "profiler.h"
#include "main.h"

int fps = 0;
static int weather_rain_sound_active = 0;
static int weather_snow_sound_active = 0;
static int weather_dust_sound_active = 0;

float dt_float = 0.0F;

/* Fraction of the current 60 Hz physics tick that has elapsed when the
   frame renders (0..1). Used for partial-tick render interpolation. */
float physics_tick_alpha = 1.0F;

uint32_t ms_seed = 1;
int ms_rand(void) {
        ms_seed = ms_seed * UINT32_C(0x343FD) + UINT32_C(0x269EC3);
        return (int)((ms_seed >> 16) & UINT32_C(0x7FFF));
}

static struct {
        unsigned int texture;
        unsigned int shader;
        int shader_attempted;
        unsigned int fbo;
        unsigned int depth_rb;
        unsigned int depth_tex;
        int w;
        int h;
        int target_failed;
        int uni_pp_sat;
        int uni_pp_scale;
        int uni_pp_bias;
        int uni_pp_vig;
        /* New post-proc uniforms: chromatic aberration strength,
           neutral color correction */
        int uni_pp_ca_strength;
        int uni_pp_cc_enabled;
        int uni_pp_enhanced_visuals;
        int uni_pp_texel;
        int uni_pp_dmg; /* damage feedback: red edge vignette (0..1) */
        int uni_pp_outlines;
        int uni_pp_depthmap;
        int uni_pp_outline_thickness;
        int uni_pp_fog_range;
        int uni_pp_depth_near;
        int uni_pp_depth_far;
        /* Lens flare uses a separate auxiliary target. */
        unsigned int flare_tex;
        unsigned int flare_fbo;
        int flare_applied;
        /* Lens flare */
        unsigned int flare_shader;
        int uni_flare_sun_pos;
        int uni_flare_sun_brightness;
        int uni_flare_strength;
        int uni_flare_include_scene;
} postproc = {0};

static void postproc_release_targets(void) {
        /* Deleting a bound target leaves GL state dangling across resize/shutdown.
           On iOS the drawable's default FBO is not necessarily zero. */
        unsigned int msaa_fbo = postprocess_msaa_target();
        GLint bound = 0;
        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &bound);
        if((postproc.fbo && bound == (GLint)postproc.fbo)
           || (postproc.flare_fbo && bound == (GLint)postproc.flare_fbo)
           || (msaa_fbo && bound == (GLint)msaa_fbo))
                glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)window_gl_default_framebuffer);
        glGetIntegerv(GL_RENDERBUFFER_BINDING, &bound);
        if(postproc.depth_rb && bound == (GLint)postproc.depth_rb)
                glBindRenderbuffer(GL_RENDERBUFFER, 0);
        GLint active = 0;
        glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
        glActiveTexture(GL_TEXTURE0);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
        if((postproc.texture && bound == (GLint)postproc.texture)
           || (postproc.depth_tex && bound == (GLint)postproc.depth_tex)
           || (postproc.flare_tex && bound == (GLint)postproc.flare_tex))
                glBindTexture(GL_TEXTURE_2D, 0);
        glActiveTexture((GLenum)active);
        if(active != GL_TEXTURE0) {
                glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
                if((postproc.texture && bound == (GLint)postproc.texture)
                   || (postproc.depth_tex && bound == (GLint)postproc.depth_tex)
                   || (postproc.flare_tex && bound == (GLint)postproc.flare_tex))
                        glBindTexture(GL_TEXTURE_2D, 0);
        }
        if(postproc.fbo)
                glDeleteFramebuffers(1, &postproc.fbo);
        if(postproc.depth_rb)
                glDeleteRenderbuffers(1, &postproc.depth_rb);
        if(postproc.texture)
                glDeleteTextures(1, &postproc.texture);
        if(postproc.depth_tex)
                glDeleteTextures(1, &postproc.depth_tex);
        if(postproc.flare_fbo)
                glDeleteFramebuffers(1, &postproc.flare_fbo);
        if(postproc.flare_tex)
                glDeleteTextures(1, &postproc.flare_tex);
        postprocess_msaa_reset();
        postproc.fbo = 0;
        postproc.depth_rb = 0;
        postproc.texture = 0;
        postproc.depth_tex = 0;
        postproc.flare_fbo = 0;
        postproc.flare_tex = 0;
        postproc.w = 0;
        postproc.h = 0;
        postproc.target_failed = 0;
        postproc.flare_applied = 0;
}

static void postproc_release_all(void) {
        postproc_release_targets();
        if(postproc.shader)
                glx_delete_program(postproc.shader);
        if(postproc.flare_shader)
                glx_delete_program(postproc.flare_shader);
        postprocess_deinit();
        memset(&postproc, 0, sizeof(postproc));
}

static struct {
        bool active;
        double start_time;
        GLuint texture;
} screenshot_anim = {0};

/* Latched "the screenshot key was pressed" request. The key handler must not
   read the framebuffer itself - see screenshot_capture() for why. */
static bool screenshot_capture_pending = false;

int chat_input_mode = CHAT_NO_INPUT;

char chat[3][128][256] = {0}; // chat[0] is current input
                             // chat[2] is history
unsigned int chat_color[3][128];
unsigned char chat_continued[128];
float chat_timer[3][128];
unsigned int chat_history_pos;
char         session_log_raw[SESSION_LOG_MAX][256];
unsigned int session_log_color[SESSION_LOG_MAX];
int          session_log_count = 0;
unsigned int session_log_version = 0;

static void chat_push_one(int channel, unsigned int color, const char* msg) {
        memmove(chat[channel][2], chat[channel][1], sizeof(chat[channel][0]) * (sizeof(chat[channel]) / sizeof(chat[channel][0]) - 2));
        memmove(&chat_color[channel][2], &chat_color[channel][1], sizeof(chat_color[channel][0]) * (sizeof(chat_color[channel]) / sizeof(chat_color[channel][0]) - 2));
        memmove(&chat_timer[channel][2], &chat_timer[channel][1], sizeof(chat_timer[channel][0]) * (sizeof(chat_timer[channel]) / sizeof(chat_timer[channel][0]) - 2));
        strncpy(chat[channel][1], msg, sizeof(chat[channel][1]) - 1);
        chat[channel][1][sizeof(chat[channel][1]) - 1] = 0;
        chat_color[channel][1] = color;
        chat_timer[channel][1] = window_time();
}

/* A line wider than the window takes as many rows as it needs, each in the
   colour the one before it ended in. */
static void chat_push_rows(int channel, unsigned int color, const char* msg) {
        float scale = hud_game_scale();
        float width = fmaxf(settings.window_width - 32.0F * scale, 64.0F);
        if(channel != 0) {
                chat_push_one(channel, color, msg);
                return;
        }
        char code = 0;
        bool going_on = false;
        do {
                size_t n = font_fit(FONT_FIXEDSYS, 16.0F * scale, msg, width);
                char row[256];
                size_t k = 0;
                if(code) row[k++] = code;
                for(size_t i = 0; i < n; i++) {
                        if(msg[i] > 0 && msg[i] <= 7) code = msg[i];
                        if(k < sizeof(row) - 1) row[k++] = msg[i];
                }
                row[k] = 0;
                chat_push_one(channel, color, row);
                memmove(&chat_continued[2], &chat_continued[1], sizeof(chat_continued[0]) * 126);
                chat_continued[1] = going_on;
                going_on = true;
                msg += n;
                while(*msg == ' ' || *msg == '\n') msg++;
        } while(*msg);
}

void chat_add(int channel, unsigned int color, const char* msg) {
        /* Split on '\n' so each line gets its own slot in the live HUD;
           otherwise font_render would draw the second line atop the next
           message slot. Cap segments to keep one pathological message from
           evicting the entire live ring. */
        const int MAX_SEGMENTS = 16;
        int start = 0, seg = 0;
        int total_len = (int)strlen(msg);
        int reached_end = 0; /* set when we processed the final segment via i == total_len */
        for(int i = 0; i <= total_len && seg < MAX_SEGMENTS - 1; i++) {
                if(i == total_len || msg[i] == '\n') {
                        int n = i - start;
                        char buf[256];
                        if(n > (int)sizeof(buf) - 1) n = sizeof(buf) - 1;
                        memcpy(buf, msg + start, n);
                        buf[n] = 0;
                        chat_push_rows(channel, color, buf);
                        if(channel == 0) {
                                log_info("%s", buf);
                                if(session_log_count >= SESSION_LOG_MAX) {
                                        memmove(session_log_raw,   session_log_raw + 1,
                                                        (SESSION_LOG_MAX - 1) * sizeof(session_log_raw[0]));
                                        memmove(session_log_color, session_log_color + 1,
                                                        (SESSION_LOG_MAX - 1) * sizeof(session_log_color[0]));
                                        session_log_count = SESSION_LOG_MAX - 1;
                                }
                                strncpy(session_log_raw[session_log_count], buf,
                                                sizeof(session_log_raw[0]) - 1);
                                session_log_raw[session_log_count][sizeof(session_log_raw[0]) - 1] = 0;
                                session_log_color[session_log_count] = color;
                                session_log_count++;
                                session_log_version++;
                        }
                        if(i == total_len) {
                                reached_end = 1;
                                break;
                        }
                        start = i + 1;
                        seg++;
                }
        }
        /* If we exited the loop because of the segment cap (not because we
           reached the end), and there is still a trailing tail, push it as
           the final segment so the rest of the message is not silently
           dropped. Without the reached_end guard we would re-push the last
           segment the loop already processed. */
        if(!reached_end && start < total_len) {
                int n = total_len - start;
                char buf[256];
                if(n > (int)sizeof(buf) - 1) n = sizeof(buf) - 1;
                memcpy(buf, msg + start, n);
                buf[n] = 0;
                chat_push_rows(channel, color, buf);
                if(channel == 0) {
                        log_info("%s", buf);
                        if(session_log_count >= SESSION_LOG_MAX) {
                                memmove(session_log_raw,   session_log_raw + 1,
                                                (SESSION_LOG_MAX - 1) * sizeof(session_log_raw[0]));
                                memmove(session_log_color, session_log_color + 1,
                                                (SESSION_LOG_MAX - 1) * sizeof(session_log_color[0]));
                                session_log_count = SESSION_LOG_MAX - 1;
                        }
                        strncpy(session_log_raw[session_log_count], buf,
                                        sizeof(session_log_raw[0]) - 1);
                        session_log_raw[session_log_count][sizeof(session_log_raw[0]) - 1] = 0;
                        session_log_color[session_log_count] = color;
                        session_log_count++;
                        session_log_version++;
                }
        }
}

void chat_clear(int channel) {
        memset(chat[channel][1], 0, sizeof(chat[channel][0]) * 127);
        memset(&chat_color[channel][1], 0, sizeof(chat_color[channel][0]) * 127);
        memset(&chat_timer[channel][1], 0, sizeof(chat_timer[channel][0]) * 127);
        if(channel == 0) {
                session_log_count = 0;
                session_log_version++;
        }
}

char chat_popup[256] = {};
int chat_popup_color;
float chat_popup_timer = 0.0F;
float chat_popup_duration = 0.0F;

void chat_showpopup(const char* msg, float duration, int color) {
        /* Bound the copy: msg can come from an untrusted network packet
           (PacketChatMessage, CHAT_BIG/INFO/WARNING) whose payload may not be
           null-terminated within 255 bytes. Previously strcpy could overflow
           the 256-byte chat_popup buffer and clobber adjacent globals. */
        strncpy(chat_popup, msg, sizeof(chat_popup) - 1);
        chat_popup[sizeof(chat_popup) - 1] = 0;
        chat_popup_timer = window_time();
        chat_popup_duration = duration;
        chat_popup_color = color;
}

/* Protocol positions use z downward, while map/render y increases upward.
   Scan downward in protocol space; a solid voxel at z has its top face at
   world y = map_size_y - z. KV6 vertical positions use zpiv, not ypiv. */
static bool intel_drop_render_y(float dx, float dy, float dz, float* render_y) {
        if(!render_y || map_size_x <= 0 || map_size_y <= 0 || map_size_z <= 0 ||
           !isfinite(dx) || !isfinite(dy) || !isfinite(dz) ||
           dx < 0.0F || (double)dx >= (double)map_size_x || dy < 0.0F || (double)dy >= (double)map_size_z)
                return false;
        int ix = (int)floorf(dx);
        int iz = (int)floorf(dy);
        double clamped_z = fmax(0.0, fmin((double)dz, (double)(map_size_y - 1)));
        int ground = (int)floor(clamped_z);
        map_read_lock();
        while(ground < map_size_y && map_isair_nolock(ix, map_size_y - 1 - ground, iz))
                ground++;
        map_read_unlock();
        if(ground == map_size_y) {
                /* No supporting voxel: keep the valid network position rather
                   than inventing a solid floor at the world boundary. */
                *render_y = (float)(map_size_y - 1) - clamped_z;
        } else {
                *render_y = (float)(map_size_y - ground) + model_intel.zpiv * model_intel.scale;
        }
        return true;
}

/* The Smoke extension's Core sub moves the base the tent marks and the
   intel drawn over it, the way XRSpades moves the CTF flag: the core's
   own packet is the only one that can say it moved mid game. */
static void apply_smoke_core(void) {
        int16_t x, y, z;
        if(!smoke_ext_core(&x, &y, &z) || gamestate.gamemode_type != GAMEMODE_CTF)
                return;
        gamestate.gamemode.ctf.team_1_base.x = (float)x + 0.5F;
        gamestate.gamemode.ctf.team_1_base.y = (float)y + 0.5F;
        gamestate.gamemode.ctf.team_1_base.z = (float)z + 1.0F;
        gamestate.gamemode.ctf.team_1_intel_location.dropped.x = (float)x + 0.5F;
        gamestate.gamemode.ctf.team_1_intel_location.dropped.y = (float)y + 0.5F;
        gamestate.gamemode.ctf.team_1_intel_location.dropped.z = (float)z;
}

static void render_objective_models(void) {
        /* Rest the dropped intel on the floor: scan downward from the drop
           cell for the first solid block and sit the model's bottom on its
           top surface.  The old code rendered it a full block up in the air
           (plus the model pivot offset), which is why it floated. */
        if(gamestate.gamemode_type == GAMEMODE_CTF) {
                float intel_1_y;
                if(!TEAM_1_INTEL_HELD(gamestate.gamemode.ctf)
                   && intel_drop_render_y(gamestate.gamemode.ctf.team_1_intel_location.dropped.x,
                                          gamestate.gamemode.ctf.team_1_intel_location.dropped.y,
                                          gamestate.gamemode.ctf.team_1_intel_location.dropped.z, &intel_1_y)) {
                        float x = gamestate.gamemode.ctf.team_1_intel_location.dropped.x;
                        float y = intel_1_y;
                        float z = gamestate.gamemode.ctf.team_1_intel_location.dropped.y;
                        matrix_push(matrix_model);
                        matrix_translate(matrix_model, x, y, z);
                        kv6_calclight(x, y, z);
                        matrix_upload();
                        kv6_render(&model_intel, TEAM_1);
                        matrix_pop(matrix_model);
                }
                float intel_2_y;
                if(!TEAM_2_INTEL_HELD(gamestate.gamemode.ctf)
                   && intel_drop_render_y(gamestate.gamemode.ctf.team_2_intel_location.dropped.x,
                                          gamestate.gamemode.ctf.team_2_intel_location.dropped.y,
                                          gamestate.gamemode.ctf.team_2_intel_location.dropped.z, &intel_2_y)) {
                        float x = gamestate.gamemode.ctf.team_2_intel_location.dropped.x;
                        float y = intel_2_y;
                        float z = gamestate.gamemode.ctf.team_2_intel_location.dropped.y;
                        matrix_push(matrix_model);
                        matrix_translate(matrix_model, x, y, z);
                        kv6_calclight(x, y, z);
                        matrix_upload();
                        kv6_render(&model_intel, TEAM_2);
                        matrix_pop(matrix_model);
                }
                if(map_object_visible(gamestate.gamemode.ctf.team_1_base.x, 63.0F - gamestate.gamemode.ctf.team_1_base.z + 1.0F,
                                                          gamestate.gamemode.ctf.team_1_base.y)) {
                        matrix_push(matrix_model);
                        matrix_translate(matrix_model, gamestate.gamemode.ctf.team_1_base.x,
                                                         63.0F - gamestate.gamemode.ctf.team_1_base.z + 1.0F, gamestate.gamemode.ctf.team_1_base.y);
                        kv6_calclight(gamestate.gamemode.ctf.team_1_base.x, 63.0F - gamestate.gamemode.ctf.team_1_base.z + 1.0F,
                                                  gamestate.gamemode.ctf.team_1_base.y);
                        matrix_upload();
                        kv6_render(&model_tent, TEAM_1);
                        matrix_pop(matrix_model);
                }
                if(map_object_visible(gamestate.gamemode.ctf.team_2_base.x, 63.0F - gamestate.gamemode.ctf.team_2_base.z + 1.0F,
                                                          gamestate.gamemode.ctf.team_2_base.y)) {
                        matrix_push(matrix_model);
                        matrix_translate(matrix_model, gamestate.gamemode.ctf.team_2_base.x,
                                                         63.0F - gamestate.gamemode.ctf.team_2_base.z + 1.0F, gamestate.gamemode.ctf.team_2_base.y);
                        kv6_calclight(gamestate.gamemode.ctf.team_2_base.x, 63.0F - gamestate.gamemode.ctf.team_2_base.z + 1.0F,
                                                  gamestate.gamemode.ctf.team_2_base.y);
                        matrix_upload();
                        kv6_render(&model_tent, TEAM_2);
                        matrix_pop(matrix_model);
                }
        }
        if(gamestate.gamemode_type == GAMEMODE_TC) {
                for(int k = 0; k < gamestate.gamemode.tc.territory_count; k++) {
                        matrix_push(matrix_model);
                        matrix_translate(matrix_model, gamestate.gamemode.tc.territory[k].x,
                                                         63.0F - gamestate.gamemode.tc.territory[k].z + 1.0F, gamestate.gamemode.tc.territory[k].y);
                        kv6_calclight(gamestate.gamemode.tc.territory[k].x, 63.0F - gamestate.gamemode.tc.territory[k].z + 1.0F,
                                                  gamestate.gamemode.tc.territory[k].y);
                        matrix_upload();
                        kv6_render(&model_tent, min(gamestate.gamemode.tc.territory[k].team, 2));
                        matrix_pop(matrix_model);
                }
        }
}

void drawScene() {
#ifndef OPENGL_CORE
        if(settings.ambient_occlusion) {
                glShadeModel(GL_SMOOTH);
        } else {
                glShadeModel(GL_FLAT);
        }

        /* Effective fog color for the fixed-function fallback paths. */
        float fc[4];
        fog_color_render(fc);
        fc[3] = fog_color[3];
#endif

        /* Both textured and untextured terrain are already fogged by the
           spherical fog installed in glx_enable_sphericalfog(): the gradient
           texgen on texture unit 1 (default) or the smooth-fog light. A second
           fixed-function GL_FOG used to be enabled around the chunk pass for
           textured blocks only, which fogged that path twice and pulled the
           visible distance in by roughly a third of the render distance. */

        matrix_upload();
        /* Keep the terrain shader bound for the complete chunk pass so its
           sunlight/material response stays stable between transient flashes. */
        bool terrain_lighting_bound = lighting_world_begin(settings.textured_blocks != 0);
        chunk_draw_visible();
        if(terrain_lighting_bound)
                lighting_world_end();

        water_render();

#ifndef OPENGL_CORE
        if(settings.smooth_fog) {
#ifdef OPENGL_ES
                glFogx(GL_FOG_MODE, GL_EXP2);
#else
                glFogi(GL_FOG_MODE, GL_EXP2);
#endif
                glFogf(GL_FOG_DENSITY, 0.015F);
                glFogfv(GL_FOG_COLOR, fc);
                glEnable(GL_FOG);
        }

        glShadeModel(GL_FLAT);
#endif
        kv6_calclight(-1, -1, -1);
        matrix_upload();
        particle_render();
        duststorm_render();
        snowstorm_render();
        lightning_render_3d();
        tracer_render();
        grenade_render();
        map_damaged_voxels_render();
        bloodmarks_render();
        matrix_upload();

        render_objective_models();
        smoke_ext_turrets_render();
        smoke_ext_boss_render();
}

/* SDL's on-screen framebuffer.
   ────────────────────────────────────────────────────────────────────────
   On desktop/Android (EGL) it is object 0; on iOS (UIKit/EAGL) it is a
   NON-zero EAGL viewFramebuffer and object 0 is off-screen. The id lives
   in window.c and is now captured in two places that are both reliable:
   (1) once at window_init after a forced initial swap (so SDL's lazy FBO
   exists and is bound) and (2) every frame in window_present right after
   SDL_GL_SwapWindow, where SDL's bindBackbuffer has just re-bound it.
   Both updates use a non-zero guard so a transient 0 read can never wipe
   out the captured value — that was v12's silent regression: a single 0
   from glGetIntegerv at the start of the render block would clobber the
   id and route every subsequent frame off-screen. */

/* ── Performance overlay (F9 / --prof) ──────────────────────────────────────
   Drawn last, in screen space, on top of everything else. This is diagnostic
   scaffolding, so it lives here rather than in the gameplay HUD modules. */
static void profiler_draw_overlay(void) {
        if(!prof_enabled())
                return;

        const float line_h = 13.0F;
        const float pad = 6.0F;
        int lines = 2; /* frame line + GL work line */
        for(int s = 1; s < prof_stage_count(); s++) {
                if(prof_stage_ms_avg((enum prof_stage)s) >= 0.005)
                        lines++;
        }

        float w = 210.0F;
        float h = pad * 2.0F + line_h * (float)lines;
        float x = 8.0F;
        float y = (float)settings.window_height - 8.0F;

        float saved_color[4];
        glx_get_current_color(saved_color);

        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glColor4f(0.0F, 0.0F, 0.0F, 0.45F);
        glx_draw_quad_2d(x, y, w, h);

        font_select(FONT_FIXEDSYS);
        float ty = y - pad - line_h + 3.0F;
        char ms[16];
        char buf[96];

        double frame_ms = prof_frame_ms_avg();
        prof_format_ms(ms, sizeof(ms), frame_ms);
        snprintf(buf, sizeof(buf), "cpu %sms  %i fps", ms, (int)fps);
        glColor4f(1.0F, 1.0F, 1.0F, 1.0F);
        font_render(x + pad, ty, line_h, buf);

        for(int s = 1; s < prof_stage_count(); s++) {
                enum prof_stage stage = (enum prof_stage)s;
                double stage_ms = prof_stage_ms_avg(stage);
                if(stage_ms < 0.005)
                        continue;

                ty -= line_h;
                prof_format_ms(ms, sizeof(ms), stage_ms);
                double pct = prof_stage_pct(stage);
                snprintf(buf, sizeof(buf), "%-9s %5sms %4.0f%%", prof_stage_name(stage), ms, pct);
                if(pct >= 40.0)
                        glColor4f(1.0F, 0.45F, 0.35F, 1.0F);
                else if(pct >= 20.0)
                        glColor4f(1.0F, 0.85F, 0.35F, 1.0F);
                else
                        glColor4f(0.85F, 0.90F, 0.95F, 1.0F);
                font_render(x + pad, ty, line_h, buf);
        }

        /* Driver work per frame: what the CPU stages above cannot show.
           Draw calls and buffer bytes are the numbers that decide whether
           batching is worth it on a given machine. */
        struct glx_frame_stats gs;
        glx_frame_stats_get(&gs);
        ty -= line_h;
        snprintf(buf, sizeof(buf), "gl %u dr %u bind %u up %lukB",
                 gs.draw_calls, gs.texture_binds, gs.buffer_uploads,
                 (unsigned long)(gs.buffer_bytes / 1024UL));
        glColor4f(0.75F, 0.80F, 0.90F, 1.0F);
        font_render(x + pad, ty, line_h, buf);

        glColor4f(saved_color[0], saved_color[1], saved_color[2], saved_color[3]);
        glDisable(GL_BLEND);
}

static void hud_emit_surface_strip(void* user, float x, float y, float w, float h, mu_Color color) {
        (void)user;
        glColor4ub(color.r, color.g, color.b, color.a);
        glx_draw_quad_2d(x, settings.window_height - y, w, h);
}

void display() {
        /* Apply pending window changes (fullscreen, vsync, size) every frame.
           drawScene() is skipped in the menus when not connected, so this must
           not live there or settings only take effect once in-game. */
        window_apply();
        lighting_update_sky_color(fog_color[0], fog_color[1], fog_color[2]);

        /* Internal 3D render resolution. UI and HUD always draw at the full
           window resolution; only the scene target is scaled. */
        int render_scale = settings.render_scale;
        if(render_scale < 50 || render_scale > 100) render_scale = 100;
#if defined(OS_IOS)
        /* iOS uses the direct-to-drawable copy path without an off-screen FBO. */
        render_scale = 100;
#endif
        if(!(glx_version || gles_version >= 2)) render_scale = 100;
        int render_width = (settings.window_width * render_scale + 50) / 100;
        int render_height = (settings.window_height * render_scale + 50) / 100;
        if(render_width < 1) render_width = 1;
        if(render_height < 1) render_height = 1;

        /* Treat near-zero slider values as OFF: the on-screen sliders can't
           always land exactly on 0 (touch precision), and a visually-nil
           post-process pass would otherwise keep running. */
        /* damagefx_vignette() keeps the pass alive for the ~1 s the damage
           vignette fades out, even when every other post-process is off. */
        float outline_fog_range = camera_mode == CAMERAMODE_SPECTATOR
                ? settings.spectator_fog_distance : settings.render_distance;
        if(outline_fog_range < 1.0F)
                outline_fog_range = 1.0F;
        int outlines_postproc = settings.object_outlines;
#if defined(OS_IOS)
        /* iOS uses a direct-to-drawable copy path without a sampleable depth attachment. */
        outlines_postproc = 0;
#endif
        int needs_postproc = ((glx_version || gles_version >= 2)
                              && (settings.exposure < -0.5F || settings.exposure > 0.5F
                                  || settings.saturation < -0.5F || settings.saturation > 0.5F
                                  || settings.contrast < -0.5F || settings.contrast > 0.5F
                                  || settings.vignette > 0.5F
                                  || settings.lens_flare || settings.chromatic_aberration || settings.color_correction
                                  || settings.enhanced_visuals
                                  || outlines_postproc
                                  || damagefx_vignette() > 0.003F
                                  || render_width != settings.window_width
                                  || render_height != settings.window_height));
        if(needs_postproc && postproc.target_failed) {
                if(postproc.w == render_width && postproc.h == render_height) {
                        /* Do not hammer a driver with the same failed allocation
                           every frame. Resizing permits one retry. */
                        needs_postproc = 0;
                } else {
                        postproc_release_targets();
                }
        }

        /* Avoid a driver-synchronising glGetIntegerv every frame on the normal
           fast path.  We only need the live framebuffer id when a post-process
           pass may bind away from the screen (or on iOS, where the drawable FBO
           can be non-zero). */
        GLint live_screen_fbo = window_gl_default_framebuffer;
        if(needs_postproc) {
                glGetIntegerv(GL_FRAMEBUFFER_BINDING, &live_screen_fbo);
                if(live_screen_fbo > 0)
                        window_gl_default_framebuffer = (int)live_screen_fbo;
        }

        if(network_map_transfer || daytime_weather_awaiting_sky()) {
                glClearColor(0.0F, 0.0F, 0.0F, 1.0F);
        } else {
                float fc[3];
                fog_color_render(fc);
                glClearColor(fc[0], fc[1], fc[2], fog_color[3]);
        }

        if(hud_active->render_world || network_connected) {
                /* live_screen_fbo was captured above; only glClearColor runs
                   between the two points and it never changes the framebuffer
                   binding, so a second glGetIntegerv here would just stall the
                   driver for an identical value. Reuse the cached binding. */

#if defined(OS_IOS)
                /* Belt-and-braces: if we somehow still don't have a real drawable
                   FBO id, refuse to enter the postproc path. Compositing would
                   target FBO 0 (off-screen on iOS) and the world would vanish.
                   Better to ship the unshaded frame than to lose the game. */
                if(live_screen_fbo == 0)
                        needs_postproc = 0;
#endif

                if(needs_postproc) {
                        if(postproc.texture && (postproc.w != render_width || postproc.h != render_height))
                                postproc_release_targets();

                        const GLint scene_internal_format = GL_RGBA;
                        const GLenum scene_pixel_type = GL_UNSIGNED_BYTE;
                        if(!postproc.texture) {
                                glGenTextures(1, &postproc.texture);
                                glBindTexture(GL_TEXTURE_2D, postproc.texture);
                                glTexImage2D(GL_TEXTURE_2D, 0, scene_internal_format,
                                             render_width, render_height, 0,
                                             GL_RGBA, scene_pixel_type, NULL);
                                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                        }

                        if(!postproc.fbo) {
#if defined(OS_IOS)
                                /* iOS: do NOT create an off-screen FBO. Repeated attempts to
                                   identify SDL's presented framebuffer and composite into it all
                                   failed — the composited frame went off-screen and the screen
                                   froze. Instead we leave postproc.fbo = 0 and use "copy mode":
                                   render the world straight to the screen (the path that already
                                   works with shaders off), copy it into postproc.texture, then
                                   redraw it through the grade shader. Nothing here needs to know
                                   the screen FBO id. */
#else
                                glGenFramebuffers(1, &postproc.fbo);
                                glBindFramebuffer(GL_FRAMEBUFFER, postproc.fbo);
                                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, postproc.texture, 0);
                                /* Lens flare samples scene depth to hide ghosts behind terrain. */
                                glGenTextures(1, &postproc.depth_tex);
                                glBindTexture(GL_TEXTURE_2D, postproc.depth_tex);
                                glTexImage2D(GL_TEXTURE_2D, 0,
#ifdef OPENGL_ES
                                        GL_DEPTH_COMPONENT16,
#else
                                        GL_DEPTH_COMPONENT24,
#endif
                                        render_width, render_height, 0,
#ifdef OPENGL_ES
                                        GL_DEPTH_COMPONENT, GL_UNSIGNED_INT,
#else
                                        GL_DEPTH_COMPONENT, GL_FLOAT,
#endif
                                        NULL);
                                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, postproc.depth_tex, 0);
                                GLenum scene_status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
                                if(scene_status != GL_FRAMEBUFFER_COMPLETE) {
                                        log_error("Post-process framebuffer is incomplete (0x%x); rendering without post-processing",
                                                  scene_status);
                                        glDeleteFramebuffers(1, &postproc.fbo);
                                        glDeleteRenderbuffers(1, &postproc.depth_rb);
                                        glDeleteTextures(1, &postproc.texture);
                                        glDeleteTextures(1, &postproc.depth_tex);
                                        postproc.fbo = 0;
                                        postproc.depth_rb = 0;
                                        postproc.texture = 0;
                                        postproc.depth_tex = 0;
                                        postproc.target_failed = 1;
                                }
                                glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)live_screen_fbo);
                                glBindRenderbuffer(GL_RENDERBUFFER, 0);
#endif
                        }

                        /* Window MSAA does not cover an off-screen scene. Render
                           into a matching multisampled target when available,
                           then resolve it before any texture-based effects. */
                        unsigned int scene_fbo = postproc.fbo;
                        if(postproc.fbo) {
                                unsigned int msaa_fbo = postprocess_msaa_configure(
                                        settings.multisamples, render_width,
                                        render_height, scene_internal_format);
                                if(msaa_fbo)
                                        scene_fbo = msaa_fbo;
                        }

                        /* The lens flare draws into its own color target. */
                        if(postproc.texture && settings.lens_flare && !postproc.flare_tex) {
                                glGenTextures(1, &postproc.flare_tex);
                                glBindTexture(GL_TEXTURE_2D, postproc.flare_tex);
                                glTexImage2D(GL_TEXTURE_2D, 0, scene_internal_format,
                                                render_width, render_height, 0,
                                                GL_RGBA, scene_pixel_type, NULL);
                                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

                                glGenFramebuffers(1, &postproc.flare_fbo);
                                glBindFramebuffer(GL_FRAMEBUFFER, postproc.flare_fbo);
                                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, postproc.flare_tex, 0);
                                if(glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
                                        glDeleteFramebuffers(1, &postproc.flare_fbo);
                                        glDeleteTextures(1, &postproc.flare_tex);
                                        postproc.flare_fbo = 0;
                                        postproc.flare_tex = 0;
                                }
                                glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)live_screen_fbo);
                        }

                        postproc.w = render_width;
                        postproc.h = render_height;

                        if(!postproc.shader && !postproc.shader_attempted) {
                                postproc.shader_attempted = 1;
#if defined(GLX_PROGRAMMABLE)
                                if(glx_version) {
                                        const char* vert =
                                                "attribute vec2 a_Position;\n"
                                                "attribute vec2 a_TexCoord;\n"
                                                "varying vec2 v_TexCoord;\n"
                                                "void main(){\n"
                                                "    v_TexCoord = a_TexCoord;\n"
                                                "    gl_Position = vec4(a_Position, 0.0, 1.0);\n"
                                                "}\n";
                                        const char* frag =
                                                "#ifdef GL_FRAGMENT_PRECISION_HIGH\n"
                                                "precision highp float;\n"
                                                "#else\n"
                                                "precision mediump float;\n"
                                                "#endif\n"
                                                "varying vec2 v_TexCoord;\n"
                                                // pp_scale = (1+exposure/100)*(1+contrast/100), pp_bias = 0.5*(1-(1+contrast/100))
                                                // exposure folded into contrast: (e*x-0.5)*ct+0.5 == x*(e*ct)+0.5*(1-ct)
                                                // all derived math done once on CPU, not per pixel
                                                "uniform float pp_sat;\n"
                                                "uniform float pp_scale;\n"
                                                "uniform float pp_bias;\n"
                                                "uniform float pp_vig;\n"
                                                "uniform float pp_ca_strength;\n"
                                                "uniform vec2 pp_texel;\n"
                                                "uniform float pp_dmg;\n"
                                                "uniform float pp_outlines;\n"
                                                "uniform float pp_outline_thickness;\n"
                                                "uniform float pp_fog_range;\n"
                                                "uniform float pp_depth_near;\n"
                                                "uniform float pp_depth_far;\n"
                                                "uniform sampler2D depthmap;\n"
                                                "uniform sampler2D tex;\n"
                                                COLOR_CORRECTION_GLSL
                                                "void main(){\n"
                                                "    vec2 uv = v_TexCoord;\n"
                                                "    vec2 dd = uv - 0.5;\n"
                                                "    float r2 = dot(dd, dd);\n"
                                                "    vec3 c;\n"
                                                "    if(pp_ca_strength > 0.001){\n"
                                                "        vec2 off = dd * r2 * pp_ca_strength;\n"
                                                "        c.r = texture2D(tex, uv + off).r;\n"
                                                "        c.g = texture2D(tex, uv).g;\n"
                                                "        c.b = texture2D(tex, uv - off).b;\n"
                                                "    } else {\n"
                                                "        c = texture2D(tex, uv).rgb;\n"
                                                "    }\n"
                                                "    c = colorCorrect(c);\n"
                                                "    float g = dot(c, vec3(0.299, 0.587, 0.114));\n"
                                                "    c = mix(vec3(g), c, pp_sat);\n"
                                                "    c = c * pp_scale + pp_bias;\n"
                                                "    c *= clamp(1.0 - pp_vig * r2, 0.0, 1.0);\n"
                                                "    if(pp_dmg > 0.001){\n"
                                                "        float dm = smoothstep(0.04, 0.45, r2) * pp_dmg;\n"
                                                "        c = mix(c, vec3(0.55, 0.04, 0.04), dm * 0.22);\n"
                                                "        c += vec3(0.42, 0.03, 0.03) * dm;\n"
                                                "    }\n"
                                                "    if(pp_outlines > 0.5){\n"
                                                "        float thickness = clamp(pp_outline_thickness, 0.5, 8.0);\n"
                                                "        float sample_radius = max(thickness * 0.5, 1.0);\n"
                                                "        vec2 step_uv = pp_texel * sample_radius;\n"
                                                "        float d = texture2D(depthmap, uv).r;\n"
                                                "        float dx1 = texture2D(depthmap, uv + vec2(step_uv.x, 0.0)).r;\n"
                                                "        float dx2 = texture2D(depthmap, uv - vec2(step_uv.x, 0.0)).r;\n"
                                                "        float dy1 = texture2D(depthmap, uv + vec2(0.0, step_uv.y)).r;\n"
                                                "        float dy2 = texture2D(depthmap, uv - vec2(0.0, step_uv.y)).r;\n"
                                                "        float denom = max(1.0 - min(d, 0.9999), 0.0001);\n"
                                                "        float edge = max(max(abs(d - dx1), abs(d - dx2)), max(abs(d - dy1), abs(d - dy2))) / denom;\n"
                                                "        float edge_depth = min(d, min(min(dx1, dx2), min(dy1, dy2)));\n"
                                                "        float ndc_depth = edge_depth * 2.0 - 1.0;\n"
                                                "        float view_depth = (2.0 * pp_depth_near * pp_depth_far) / max(pp_depth_far + pp_depth_near - ndc_depth * (pp_depth_far - pp_depth_near), 0.0001);\n"
                                                "        float fog = clamp(view_depth / max(pp_fog_range, 1.0), 0.0, 1.0);\n"
                                                "        fog = fog * fog * (3.0 - 2.0 * fog);\n"
                                                "        float line = smoothstep(0.025, 0.08, edge) * min(thickness * 0.5, 1.0) * (1.0 - fog);\n"
                                                "        c *= 1.0 - line;\n"
                                                "    }\n"
                                                "    gl_FragColor = vec4(c, 1.0);\n"
                                                "}\n";
                                        postproc.shader = glx_shader(vert, frag);
                                } else {
#endif
                                const char* vert = "void main(){gl_TexCoord[0]=gl_MultiTexCoord0;gl_Position=ftransform();}";
                                // derived factors precomputed CPU-side (see pp_* upload); exposure folded into contrast scale
                                const char* frag =
                                        "uniform float pp_sat;"
                                        "uniform float pp_scale;"
                                        "uniform float pp_bias;"
                                        "uniform float pp_vig;"
                                        "uniform float pp_ca_strength;"
                                        "uniform vec2 pp_texel;"
                                        "uniform float pp_dmg;"
                                        "uniform float pp_outlines;"
                                        "uniform float pp_outline_thickness;"
                                        "uniform float pp_fog_range;"
                                        "uniform float pp_depth_near;"
                                        "uniform float pp_depth_far;"
                                        "uniform sampler2D depthmap;"
                                        "uniform sampler2D tex;"
                                        COLOR_CORRECTION_GLSL
                                        "void main(){"
                                        "vec2 uv=gl_TexCoord[0].xy;"
                                        "vec2 dd=uv-0.5;"
                                        "float r2=dot(dd,dd);"
                                        "vec3 c;"
                                        "if(pp_ca_strength>0.001){"
                                        "vec2 off=dd*r2*pp_ca_strength;"
                                        "c.r=texture2D(tex,uv+off).r;"
                                        "c.g=texture2D(tex,uv).g;"
                                        "c.b=texture2D(tex,uv-off).b;"
                                        "}else{c=texture2D(tex,uv).rgb;}"
                                        "c=colorCorrect(c);"
                                        "float g=dot(c,vec3(0.299,0.587,0.114));"
                                        "c=mix(vec3(g),c,pp_sat);"
                                        "c=c*pp_scale+pp_bias;"
                                        "c*=clamp(1.0-pp_vig*r2,0.0,1.0);"
                                        "if(pp_dmg>0.001){float dm=smoothstep(0.04,0.45,r2)*pp_dmg;c=mix(c,vec3(0.55,0.04,0.04),dm*0.22);c+=vec3(0.42,0.03,0.03)*dm;}"
                                        "if(pp_outlines>0.5){float thick=clamp(pp_outline_thickness,0.5,8.0);float radius=max(thick*0.5,1.0);vec2 st=pp_texel*radius;float d=texture2D(depthmap,uv).r;"
                                        "float x1=texture2D(depthmap,uv+vec2(st.x,0.0)).r;float x2=texture2D(depthmap,uv-vec2(st.x,0.0)).r;"
                                        "float y1=texture2D(depthmap,uv+vec2(0.0,st.y)).r;float y2=texture2D(depthmap,uv-vec2(0.0,st.y)).r;"
                                        "float den=max(1.0-min(d,0.9999),0.0001);float e=max(max(abs(d-x1),abs(d-x2)),max(abs(d-y1),abs(d-y2)))/den;"
                                        "float ed=min(d,min(min(x1,x2),min(y1,y2)));float nd=ed*2.0-1.0;"
                                        "float vd=(2.0*pp_depth_near*pp_depth_far)/max(pp_depth_far+pp_depth_near-nd*(pp_depth_far-pp_depth_near),0.0001);"
                                        "float fog=clamp(vd/max(pp_fog_range,1.0),0.0,1.0);fog=fog*fog*(3.0-2.0*fog);"
                                        "float line=smoothstep(0.025,0.08,e)*min(thick*0.5,1.0)*(1.0-fog);c*=1.0-line;}"
                                        "gl_FragColor=vec4(c,1.0);}";
                                postproc.shader = glx_shader(vert, frag);
#if defined(GLX_PROGRAMMABLE)
                                }
#endif
                                if(postproc.shader) {
                                        postproc.uni_pp_sat = glx_uniform_location(postproc.shader, "pp_sat");
                                        postproc.uni_pp_scale = glx_uniform_location(postproc.shader, "pp_scale");
                                        postproc.uni_pp_bias = glx_uniform_location(postproc.shader, "pp_bias");
                                        postproc.uni_pp_vig = glx_uniform_location(postproc.shader, "pp_vig");
                                        postproc.uni_pp_ca_strength = glx_uniform_location(postproc.shader, "pp_ca_strength");
                                        postproc.uni_pp_cc_enabled = glx_uniform_location(postproc.shader, "pp_cc_enabled");
                                        postproc.uni_pp_enhanced_visuals = glx_uniform_location(postproc.shader, "pp_enhanced_visuals");
                                        postproc.uni_pp_texel = glx_uniform_location(postproc.shader, "pp_texel");
                                        postproc.uni_pp_dmg = glx_uniform_location(postproc.shader, "pp_dmg");
                                        postproc.uni_pp_outlines = glx_uniform_location(postproc.shader, "pp_outlines");
                                        postproc.uni_pp_outline_thickness = glx_uniform_location(postproc.shader, "pp_outline_thickness");
                                        postproc.uni_pp_fog_range = glx_uniform_location(postproc.shader, "pp_fog_range");
                                        postproc.uni_pp_depth_near = glx_uniform_location(postproc.shader, "pp_depth_near");
                                        postproc.uni_pp_depth_far = glx_uniform_location(postproc.shader, "pp_depth_far");
                                        postproc.uni_pp_depthmap = glx_uniform_location(postproc.shader, "depthmap");
                                        GLint scene_sampler = glx_uniform_location(postproc.shader, "tex");
                                        if(postproc.uni_pp_sat < 0 || postproc.uni_pp_scale < 0 || postproc.uni_pp_bias < 0
                                           || postproc.uni_pp_vig < 0 || postproc.uni_pp_ca_strength < 0
                                           || postproc.uni_pp_cc_enabled < 0
                                           || postproc.uni_pp_enhanced_visuals < 0
                                           || postproc.uni_pp_texel < 0 || postproc.uni_pp_dmg < 0
                                           || postproc.uni_pp_outlines < 0 || postproc.uni_pp_depthmap < 0
                                           || postproc.uni_pp_outline_thickness < 0 || postproc.uni_pp_fog_range < 0
                                           || postproc.uni_pp_depth_near < 0 || postproc.uni_pp_depth_far < 0
                                           || scene_sampler < 0) {
                                                log_error("Post-process shader contract is incomplete; rendering without post-processing");
                                                glx_delete_program(postproc.shader);
                                                postproc.shader = 0;
                                        } else {
                                                /* Sampler bindings never change. Preserve the caller's
                                                   program while initializing both texture units. */
                                                GLint previous_program = 0;
                                                previous_program = (GLint)glx_current_program();
                                                glx_use_program(postproc.shader);
                                                glUniform1i(scene_sampler, 0);
                                                glUniform1i(postproc.uni_pp_depthmap, 2);
                                                glx_use_program((GLuint)previous_program);
                                        }
                                }
                        }

                        /* Compile the lens flare shader once. Keep the complete
                           ghost pattern, but at half its previous footprint. */
                        if(settings.lens_flare && !postproc.flare_shader) {
#if defined(GLX_PROGRAMMABLE)
                                if(glx_version) {
                                        const char* fvert =
                                                "attribute vec2 a_Position;\n"
                                                "attribute vec2 a_TexCoord;\n"
                                                "varying vec2 v_TexCoord;\n"
                                                "void main(){\n"
                                                "    v_TexCoord = a_TexCoord;\n"
                                                "    gl_Position = vec4(a_Position, 0.0, 1.0);\n"
                                                "}\n";
                                        const char* ffrag =
                                                "precision mediump float;\n"
                                                "varying vec2 v_TexCoord;\n"
                                                "uniform sampler2D rendered;\n"
                                                "uniform sampler2D depthmap;\n"
                                                "uniform vec3 sunPositionScreen;\n"
                                                "uniform float sunBrightness;\n"
                                                "uniform float lensFlareStrength;\n"
                                                "uniform float includeScene;\n"
                                                "uniform float useCloudMask;\n"
                                                "void main(){\n"
                                                "    vec2 uv = v_TexCoord;\n"
                                                "    vec3 color = vec3(0.0);\n"
                                                "    if (includeScene > 0.5) color = texture2D(rendered, uv).rgb;\n"
                                                "    if (sunBrightness > 0.0 && lensFlareStrength > 0.0 && sunPositionScreen.z > 0.0) {\n"
                                                "        vec2 sunUV = 0.5 * sunPositionScreen.xy / sunPositionScreen.z + 0.5;\n"
                                                "        float onScreen = step(0.0, min(sunUV.x, sunUV.y)) * step(max(sunUV.x, sunUV.y), 1.0);\n"
                                                "        float sunDepth = texture2D(depthmap, clamp(sunUV, vec2(0.0), vec2(1.0))).r;\n"
                                                "        float occlusion = onScreen * step(1.0, sunDepth);\n"
                                                "        if (useCloudMask > 0.5) occlusion *= smoothstep(0.4, 0.8, texture2D(rendered, clamp(sunUV, vec2(0.0), vec2(1.0))).a);\n"
                                                "        if (occlusion > 0.0) {\n"
                                                "        vec2 dir = uv - sunUV;\n"
                                                "        float dist = length(dir);\n"
                                                "        vec3 flare = vec3(0.0);\n"
                                                "        flare += vec3(1.0, 0.95, 0.8) * exp(-dist * 40.0) * 0.75;\n"
                                                "        vec2 toCenter = vec2(0.5) - sunUV;\n"
                                                "        float axisLen = length(toCenter);\n"
                                                "        if (axisLen > 0.001) {\n"
                                                "            vec2 axis = toCenter / axisLen;\n"
                                                "            vec2 g1 = sunUV + axis * 0.125;\n"
                                                "            flare += vec3(0.6, 0.7, 1.0) * exp(-length(uv - g1) * 120.0) * 0.3;\n"
                                                "            vec2 g2 = sunUV + axis * 0.25;\n"
                                                "            flare += vec3(0.9, 0.6, 1.0) * exp(-length(uv - g2) * 100.0) * 0.25;\n"
                                                "            vec2 g3 = sunUV + axis * 0.375;\n"
                                                "            flare += vec3(1.0, 0.8, 0.5) * exp(-length(uv - g3) * 80.0) * 0.2;\n"
                                                "            vec2 g4 = sunUV + axis * 0.55;\n"
                                                "            flare += vec3(0.5, 1.0, 0.8) * exp(-length(uv - g4) * 72.0) * 0.175;\n"
                                                "            vec2 g5 = sunUV - axis * 0.0875;\n"
                                                "            flare += vec3(0.7, 0.5, 1.0) * exp(-length(uv - g5) * 160.0) * 0.15;\n"
                                                "        }\n"
                                                "        color += flare * lensFlareStrength * occlusion * sunBrightness;\n"
                                                "        }\n"
                                                "    }\n"
                                                "    gl_FragColor = vec4(color, 1.0);\n"
                                                "}\n";
                                        postproc.flare_shader = glx_shader(fvert, ffrag);
                                } else {
#else
                                const char* fvert = "void main(){gl_TexCoord[0]=gl_MultiTexCoord0;gl_Position=ftransform();}";
                                const char* ffrag =
                                        "uniform sampler2D rendered;"
                                        "uniform sampler2D depthmap;"
                                        "uniform vec3 sunPositionScreen;"
                                        "uniform float sunBrightness;"
                                        "uniform float lensFlareStrength;"
                                        "uniform float includeScene;"
                                        "uniform float useCloudMask;"
                                        "void main(){"
                                        "vec2 uv=gl_TexCoord[0].xy;"
                                        "vec3 color=vec3(0.0);"
                                        "if(includeScene>0.5)color=texture2D(rendered,uv).rgb;"
                                        "if(sunBrightness>0.0&&lensFlareStrength>0.0&&sunPositionScreen.z>0.0){"
                                        "vec2 sunUV=0.5*sunPositionScreen.xy/sunPositionScreen.z+0.5;"
                                        "float onScreen=step(0.0,min(sunUV.x,sunUV.y))*step(max(sunUV.x,sunUV.y),1.0);"
                                        "float sunDepth=texture2D(depthmap,clamp(sunUV,vec2(0.0),vec2(1.0))).r;"
                                        "float occlusion=onScreen*step(1.0,sunDepth);"
                                        "if(useCloudMask>0.5)occlusion*=smoothstep(0.4,0.8,texture2D(rendered,clamp(sunUV,vec2(0.0),vec2(1.0))).a);"
                                        "if(occlusion>0.0){"
                                        "vec2 dir=uv-sunUV;"
                                        "float dist=length(dir);"
                                        "vec3 flare=vec3(0.0);"
                                        "flare+=vec3(1.0,0.95,0.8)*exp(-dist*40.0)*0.75;"
                                        "vec2 toCenter=vec2(0.5)-sunUV;"
                                        "float axisLen=length(toCenter);"
                                        "if(axisLen>0.001){"
                                        "vec2 axis=toCenter/axisLen;"
                                        "vec2 g1=sunUV+axis*0.125;"
                                        "flare+=vec3(0.6,0.7,1.0)*exp(-length(uv-g1)*120.0)*0.3;"
                                        "vec2 g2=sunUV+axis*0.25;"
                                        "flare+=vec3(0.9,0.6,1.0)*exp(-length(uv-g2)*100.0)*0.25;"
                                        "vec2 g3=sunUV+axis*0.375;"
                                        "flare+=vec3(1.0,0.8,0.5)*exp(-length(uv-g3)*80.0)*0.2;"
                                        "vec2 g4=sunUV+axis*0.55;"
                                        "flare+=vec3(0.5,1.0,0.8)*exp(-length(uv-g4)*72.0)*0.175;"
                                        "vec2 g5=sunUV-axis*0.0875;"
                                        "flare+=vec3(0.7,0.5,1.0)*exp(-length(uv-g5)*160.0)*0.15;"
                                        "}"
                                        "color+=flare*lensFlareStrength*occlusion*sunBrightness;"
                                        "}"
                                        "}"
                                        "gl_FragColor=vec4(color,1.0);"
                                        "}";
                                postproc.flare_shader = glx_shader(fvert, ffrag);
#if defined(GLX_PROGRAMMABLE)
                                }
#endif
#endif
#if defined(GLX_PROGRAMMABLE)
                                /* Close the "else" branch opened by "} else {" above.
                                   Keep the cross-backend shader branch balanced. */
                                }
#endif
                                if(postproc.flare_shader) {
                                        postproc.uni_flare_sun_pos = glx_uniform_location(postproc.flare_shader, "sunPositionScreen");
                                        postproc.uni_flare_sun_brightness = glx_uniform_location(postproc.flare_shader, "sunBrightness");
                                        postproc.uni_flare_strength = glx_uniform_location(postproc.flare_shader, "lensFlareStrength");
                                        postproc.uni_flare_include_scene = glx_uniform_location(postproc.flare_shader, "includeScene");
                                        glx_use_program(postproc.flare_shader);
                                        glUniform1i(glx_uniform_location(postproc.flare_shader, "rendered"), 0);
                                        glUniform1i(glx_uniform_location(postproc.flare_shader, "depthmap"), 1);
                                        glx_use_program(0);
                                }
                        }

#if defined(OS_IOS)
                        /* Copy mode: no FBO required, only the grade shader. */
                        if(!postproc.shader)
                                needs_postproc = 0;
#else
                        if(!postproc.fbo || !postproc.shader)
                                needs_postproc = 0;
#endif

                        if(needs_postproc && scene_fbo)
                                glBindFramebuffer(GL_FRAMEBUFFER, scene_fbo);
                }

                int scene_w = settings.window_width;
                int scene_h = settings.window_height;
                if(needs_postproc && postproc.fbo) {
                        scene_w = render_width;
                        scene_h = render_height;
                        glViewport(0, 0, scene_w, scene_h);
                } else {
                        glViewport(0, 0, settings.window_width, settings.window_height);
                }

                glEnable(GL_DEPTH_TEST);
                glDepthRange(0.0F, 1.0F);

                prof_stage_begin(PROF_CHUNKS);
                chunk_update_all();
                prof_stage_end(PROF_CHUNKS);

                glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

                float saved_render_distance = settings.render_distance;
                if(camera_mode == CAMERAMODE_SPECTATOR)
                        settings.render_distance = settings.spectator_fog_distance;

                camera_ads_update(dt_float);

                matrix_identity(matrix_projection);
                matrix_perspective(matrix_projection, camera_fov_scaled(dt_float),
                                                   ((float)scene_w) / ((float)scene_h), 0.1F,
                                                   settings.render_distance + CHUNK_SIZE * 4.0F);
                matrix_upload_p();

                matrix_identity(matrix_view);
                camera_apply();
                matrix_identity(matrix_model);
                matrix_upload();

#ifndef OPENGL_CORE
                float lpos[4] = {0.0F, -1.0F, 1.0F, 0.0F};
                glLightfv(GL_LIGHT0, GL_POSITION, lpos);
#endif

                /* The local eye beam follows the rendered view. Free aim moves
                   the crosshair away from the camera centre, so the beam then
                   follows the crosshair, which is where the shots go. On V1
                   servers its on/off state and beam come from the server;
                   without the extension the established client-only toggle
                   remains. */
                float flashlight_rot_x = camera_rot_x;
                float flashlight_rot_y = camera_rot_y;
                if(settings.free_aim && camera_mode == CAMERAMODE_FPS) {
                        flashlight_rot_x = camera_crosshair_rot_x;
                        flashlight_rot_y = camera_crosshair_rot_y;
                }
                float flashlight_dx = sinf(flashlight_rot_x) * sinf(flashlight_rot_y);
                float flashlight_dy = cosf(flashlight_rot_y);
                float flashlight_dz = cosf(flashlight_rot_x) * sinf(flashlight_rot_y);
                bool flashlight_usable = network_connected && !network_map_transfer
                        && players[local_player_id].connected
                        && players[local_player_id].alive
                        && players[local_player_id].team != TEAM_SPECTATOR
                        && camera_mode == CAMERAMODE_FPS;
                if(flashlight_ext_negotiated())
                        lighting_flashlight_set_server_state(flashlight_ext_on(local_player_id));
                lighting_flashlight_update(dt_float, flashlight_usable,
                                            camera_x, camera_y, camera_z,
                                            flashlight_dx, flashlight_dy, flashlight_dz);

                /* Submit moving lights at their current simulation positions,
                   then resolve them together with active flashes. The local
                   flashlight reserves one slot while active. */
                tracer_submit_lights();
                glowing_blocks_prepare_frame(camera_x, camera_y, camera_z);
                lighting_prepare_frame(window_time(), camera_x, camera_y, camera_z);
#ifdef GLX_PROGRAMMABLE
                lighting_apply_program((unsigned int)glx_default_shader_program());
#endif

                camera_ExtractFrustum();
                teamplay_draw_capture();
                flashlight_glare_capture();

                /* Snapshot the camera matrices now, while they still describe
                   the real 3D scene -- everything from here on (view-model
                   rendering, HUD ortho projection, etc.) will overwrite
                   matrix_view/matrix_projection for its own purposes. */
                if(settings.damage_numbers)
                        damagenumbers_capture_camera();

                /* Daytime and Weather: a negotiated world waits for the first
                   Sky, so the time it is drawn with is never a guess. */
                bool daytime_weather_holds_world = daytime_weather_awaiting_sky() != 0;
                if(network_map_transfer || daytime_weather_holds_world) {
                        /* The block below restores this; skipping it while the
                           world is not drawn must not leak a spectator fog
                           distance into the next frame. */
                        settings.render_distance = saved_render_distance;
                }
                if(!network_map_transfer && !daytime_weather_holds_world) {
                        /* Refresh the cached sun depth map from the real camera
                           state before HUD/view-model matrices overwrite it.
                           At night there is no sun to cast one. */
                        if(!daytime_weather_is_night())
                                shadow_render();

                        /* Draw the camera-oriented sky before scene geometry. If
                           shaders are unavailable, retain the legacy gradient. */
                        bool sky_drawn = (settings.sky_gradient || settings.sky_clouds) && sky_render();
                        if(!sky_drawn && settings.sky_gradient) {
                                matrix_push(matrix_projection);
                                matrix_push(matrix_view);
                                matrix_push(matrix_model);
                                matrix_identity(matrix_projection);
                                matrix_ortho(matrix_projection, 0.0F, (float)scene_w,
                                             0.0F, (float)scene_h, -1.0F, 1.0F);
                                matrix_identity(matrix_view);
                                matrix_identity(matrix_model);
                                matrix_upload_p();
                                matrix_upload();

                                glDisable(GL_DEPTH_TEST);
                                glDepthMask(GL_FALSE);
#ifndef OPENGL_CORE
                                glDisable(GL_TEXTURE_2D);
#if !defined(OPENGL_ES)
                                glShadeModel(GL_SMOOTH);
#endif
#endif

                                float h = (float)scene_h;
                                float w = (float)scene_w;
                                float horizon = h * 0.5F;
                                float intensity = settings.sky_gradient_intensity;
                                /* Match the sky gradient horizon to the rendered fog. */
                                float fc[3];
                                fog_color_render(fc);
                                float sun = lighting_sunlight_scale();
                                float zr = fc[0] + (0.18F * sun - fc[0]) * intensity;
                                float zg = fc[1] + (0.28F * sun - fc[1]) * intensity;
                                float zb = fc[2] + (0.55F * sun - fc[2]) * intensity;

                                glx_draw_gradient_quad_2d(0, h, w, h - horizon, zr, zg, zb,
                                                           fc[0], fc[1], fc[2]);

                                glDepthMask(GL_TRUE);
                                glEnable(GL_DEPTH_TEST);

                                matrix_pop(matrix_model);
                                matrix_pop(matrix_view);
                                matrix_pop(matrix_projection);
                                matrix_upload_p();
                                matrix_upload();
                        }

                        prof_stage_begin(PROF_SCENE);
                        water_reflection_pass();
                        glx_enable_sphericalfog();
                        drawScene();
                        prof_stage_end(PROF_SCENE);
                        settings.render_distance = saved_render_distance;

                        int render_fpv = (camera_mode == CAMERAMODE_FPS)
                                || ((camera_mode == CAMERAMODE_BODYVIEW || camera_mode == CAMERAMODE_SPECTATOR)
                                        && cameracontroller_bodyview_mode);
                        int is_local = (camera_mode == CAMERAMODE_FPS) || (cameracontroller_bodyview_player == local_player_id);
                        int local_id = (camera_mode == CAMERAMODE_FPS) ? local_player_id : cameracontroller_bodyview_player;
                        
                        // Validate local_id before any array access to prevent crashes in spectator mode
                        if(local_id < 0 || local_id >= PLAYERS_MAX) {
                                local_id = local_player_id;
                        }

                        if(players[local_player_id].items_show && window_time() - players[local_player_id].items_show_start >= 0.5F)
                                players[local_player_id].items_show = 0;

                        if(camera_mode == CAMERAMODE_FPS) {
                                weapon_update();
                                
                                /* A held block tool repeats after its cooldown;
                                   the first attempt is handled on mouse press. */
                                if(players[local_player_id].input.buttons.lmb && !edit_mode_local())
                                        player_try_place_block();
                                if(players[local_player_id].input.buttons.lmb && players[local_player_id].held_item == TOOL_GRENADE
                                   && window_time() - players[local_player_id].input.buttons.lmb_start > 3.0F) {
                                        local_player_grenades = max(local_player_grenades - 1, 0);
                                        struct PacketGrenade g;
                                        g.player_id = local_player_id;
                                        g.x = players[local_player_id].pos.x;
                                        g.y = players[local_player_id].pos.z;
                                        g.z = 63.0F - players[local_player_id].pos.y;
                                        /* the pin's own clock speaks the rocket's
                                           word too, when the dress is bought */
                                        if(smoke_ext_store_tier(4) >= 1) {
                                            g.fuse_length = -1.0F;
                                            g.vx = players[local_player_id].orientation.x;
                                            g.vy = players[local_player_id].orientation.z;
                                            g.vz = -players[local_player_id].orientation.y;
                                        } else
                                            g.fuse_length = g.vx = g.vy = g.vz = 0.0F;
                                        network_send(PACKET_GRENADE_ID, &g, sizeof(g));
                                        read_PacketGrenade(&g, sizeof(g));
                                        players[local_player_id].input.buttons.lmb_start = window_time();
                                }
                        }

                        local_player_drag_amount = 0;
                        int* pos = NULL;
                        float pick_ox = camera_x, pick_oy = camera_y, pick_oz = camera_z;
                        switch(players[local_id].held_item) {
                                case TOOL_BLOCK:
                                        if(!players[local_id].input.keys.sprint && (render_fpv || (is_local && edit_mode_local()))) {
                                                if(is_local) {
                                                        pos = player_block_pick();
                                                } else
                                                        pos = camera_terrain_pickEx(
                                                                0, camera_x, camera_y, camera_z, players[local_id].orientation_smooth.x,
                                                                players[local_id].orientation_smooth.y, players[local_id].orientation_smooth.z);
                                        }
                                        break;
                                default: pos = NULL;
                        }
                        bool edit_local = is_local && edit_mode_local();
                        if(pos != NULL && pos[1] >= (edit_local ? 1 : 2)
                           && (edit_local || (is_local ? player_block_in_range(pos[0], pos[1], pos[2])
                                        : chebyshev(pos[0] - pick_ox, pos[1] - pick_oy, pos[2] - pick_oz) < 3.0F))
                           && (edit_local || !overlaps_with_player(pos[0], pos[1], pos[2]))) {
                                matrix_upload();
                                glDisable(GL_DEPTH_TEST);
                                glDepthMask(GL_FALSE);
                                struct Point cubes[1200];
                                int amount = 0;
                                if(is_local && local_player_drag_active && players[local_player_id].input.buttons.rmb
                                   && players[local_player_id].held_item == TOOL_BLOCK) {
                                        amount = map_cube_line_full(local_player_drag_x, local_player_drag_z, 63 - local_player_drag_y, pos[0],
                                                                       pos[2], 63 - pos[1], cubes);
                                        local_player_drag_amount = amount;
                                } else {
                                        amount = 1;
                                        cubes[0].x = pos[0];
                                        cubes[0].y = pos[2];
                                        cubes[0].z = 63 - pos[1];
                                }
                                float drag_active_f = (float)local_player_drag_active;
                                int line_invalid = 0;
                                if(!edit_local && amount > local_player_blocks) {
                                        line_invalid = 1;
                                }
                                float r, g, b;
                                if(line_invalid) {
                                        r = 1.0F; g = 0.0F; b = 0.0F;
                                } else if(drag_active_f > 0.5F) {
                                        r = 1.0F; g = 1.0F; b = 0.0F;
                                } else {
                                        r = 1.0F - drag_active_f; g = 1.0F - drag_active_f; b = 1.0F - drag_active_f;
                                }
                                glColor3f(r, g, b);
                                glx_set_line_width(1.0F + 7.0F * drag_active_f);
                                while(amount > 0) {
                                        int tmp = cubes[amount - 1].y;
                                        cubes[amount - 1].y = 63 - cubes[amount - 1].z;
                                        cubes[amount - 1].z = tmp;
                                        float vertices[72] = {cubes[amount - 1].x,         cubes[amount - 1].y,         cubes[amount - 1].z,
                                                                                  cubes[amount - 1].x,     cubes[amount - 1].y,         cubes[amount - 1].z + 1,
                                                                                  cubes[amount - 1].x,     cubes[amount - 1].y,         cubes[amount - 1].z,
                                                                                  cubes[amount - 1].x + 1, cubes[amount - 1].y,         cubes[amount - 1].z,
                                                                                  cubes[amount - 1].x + 1, cubes[amount - 1].y,         cubes[amount - 1].z + 1,
                                                                                  cubes[amount - 1].x + 1, cubes[amount - 1].y,         cubes[amount - 1].z,
                                                                                  cubes[amount - 1].x + 1, cubes[amount - 1].y,         cubes[amount - 1].z + 1,
                                                                                  cubes[amount - 1].x,     cubes[amount - 1].y,         cubes[amount - 1].z + 1,

                                                                                  cubes[amount - 1].x,     cubes[amount - 1].y + 1, cubes[amount - 1].z,
                                                                                  cubes[amount - 1].x,     cubes[amount - 1].y + 1, cubes[amount - 1].z + 1,
                                                                                  cubes[amount - 1].x,     cubes[amount - 1].y + 1, cubes[amount - 1].z,
                                                                                  cubes[amount - 1].x + 1, cubes[amount - 1].y + 1, cubes[amount - 1].z,
                                                                                  cubes[amount - 1].x + 1, cubes[amount - 1].y + 1, cubes[amount - 1].z + 1,
                                                                                  cubes[amount - 1].x + 1, cubes[amount - 1].y + 1, cubes[amount - 1].z,
                                                                                  cubes[amount - 1].x + 1, cubes[amount - 1].y + 1, cubes[amount - 1].z + 1,
                                                                                  cubes[amount - 1].x,     cubes[amount - 1].y + 1, cubes[amount - 1].z + 1,

                                                                                  cubes[amount - 1].x,     cubes[amount - 1].y,         cubes[amount - 1].z,
                                                                                  cubes[amount - 1].x,     cubes[amount - 1].y + 1, cubes[amount - 1].z,
                                                                                  cubes[amount - 1].x + 1, cubes[amount - 1].y,         cubes[amount - 1].z,
                                                                                  cubes[amount - 1].x + 1, cubes[amount - 1].y + 1, cubes[amount - 1].z,
                                                                                  cubes[amount - 1].x + 1, cubes[amount - 1].y,         cubes[amount - 1].z + 1,
                                                                                  cubes[amount - 1].x + 1, cubes[amount - 1].y + 1, cubes[amount - 1].z + 1,
                                                                                  cubes[amount - 1].x,     cubes[amount - 1].y,         cubes[amount - 1].z + 1,
                                                                                  cubes[amount - 1].x,     cubes[amount - 1].y + 1, cubes[amount - 1].z + 1};
                                        glx_draw_vertices_3d(vertices, 24, GL_LINES);
                                        amount--;
                                }
                                glEnable(GL_DEPTH_TEST);
                                glDepthMask(GL_TRUE);
                        }

                        if(window_time() - players[local_player_id].item_disabled < 0.3F) {
                                players[local_player_id].item_showup = window_time();
                                if(players[local_player_id].input.buttons.lmb)
                                        players[local_player_id].input.buttons.lmb_start = window_time() + 0.5F;
                                if(players[local_player_id].input.buttons.rmb)
                                        players[local_player_id].input.buttons.rmb_start = window_time() + 0.5F;
                                players[local_player_id].input.buttons.rmb = 0;
                        }
			if(1) {
				/* swap player models to interpolated render positions for the
				   ENTIRE scene pass (local viewmodel, player_render_all and
				   hud render_3D), then restore the true simulation state at
				   the end of display(). Previously this wrapper only covered
				   render_3D, so camera + grenades were interpolated while
				   player models (incl. the FPV gun block above) were not -
				   that mismatch was the movement judder. */
				player_render_interpolate_begin();
				if(hud_active->render_localplayer) {
                                        float tmp2 = players[local_player_id].physics.eye.y;
                                        players[local_player_id].physics.eye.y = last_cy;
                                        if(camera_mode == CAMERAMODE_FPS)
                                                glDepthRange(0.0F, 0.05F);
                                        matrix_push(matrix_projection);
                                        /* Without iron sights the viewmodel keeps its own
                                           frustum so the scope overlay can own the world view;
                                           it uses the same zoomed FOV as the world so the hands
                                           and weapon narrow along with it. */
                                        if(camera_mode == CAMERAMODE_FPS && !settings.iron_sight
                                           && camera_ads_progress > 0.0F) {
                                                matrix_identity(matrix_projection);
                                                matrix_perspective(matrix_projection, camera_viewmodel_fov(),
                                                        (float)scene_w / (float)scene_h, 0.1F,
                                                        settings.render_distance + CHUNK_SIZE * 4.0F);
                                        }
                                        matrix_translate(matrix_projection, 0.0F, -0.25F, 0.0F);
                                        matrix_upload_p();
#ifdef GLX_PROGRAMMABLE
                                        if(camera_mode == CAMERAMODE_FPS)
                                                glx_disable_sphericalfog();
#endif
                                        player_render(&players[local_player_id], local_player_id);
#ifdef GLX_PROGRAMMABLE
                                        if(camera_mode == CAMERAMODE_FPS)
                                                glx_enable_sphericalfog();
#endif
                                        matrix_pop(matrix_projection);
                                        glDepthRange(0.0F, 1.0F);
                                        players[local_player_id].physics.eye.y = tmp2;
                                }
                        }

                        matrix_upload_p();
                        matrix_upload();
                        player_render_all();

                        matrix_upload();
                        map_collapsing_render();
                        matrix_upload();

                        muzzleflash_explosion_render();
                        smoke_puff_render();

                        /* Camera inside (or poking into) a solid voxel:
                           black out the view instead of showing the fog
                           color or seeing through the block.  The old code
                           glClear()ed here, but the clear color is the fog
                           color -- so it showed fog, and it only triggered
                           for the center voxel, never for partial
                           penetration. */
                        camera_inside_block_render();

                        glx_disable_sphericalfog();
#if !defined(OPENGL_CORE)
                        if(settings.smooth_fog)
                                glDisable(GL_FOG);
#endif

                        if(needs_postproc) {
                                prof_stage_begin(PROF_POSTPROC);
                                postprocess_msaa_resolve(postproc.fbo);

                                mat4 saved_proj2, saved_view2, saved_model2;
                                memcpy(saved_proj2, matrix_projection, sizeof(mat4));
                                memcpy(saved_view2, matrix_view, sizeof(mat4));
                                memcpy(saved_model2, matrix_model, sizeof(mat4));
                                matrix_ortho(matrix_projection, 0.0, settings.window_width, 0.0, settings.window_height, -1.0, 1.0);
                                matrix_identity(matrix_view);
                                matrix_identity(matrix_model);
                                matrix_upload_p();
                                matrix_upload();

                                GLboolean depth_test_was_on = glIsEnabled(GL_DEPTH_TEST);
                                GLboolean depth_mask_was_on = GL_TRUE;
                                GLboolean blend_was_on = glIsEnabled(GL_BLEND);
                                GLboolean scissor_was_on = glIsEnabled(GL_SCISSOR_TEST);
                                GLboolean cull_was_on = glIsEnabled(GL_CULL_FACE);
                                GLint previous_program = 0;
                                GLint previous_active_texture = GL_TEXTURE0;
                                GLint previous_viewport[4] = {0, 0, settings.window_width, settings.window_height};
                                GLint previous_texture0 = 0;
                                GLint previous_texture1 = 0;
                                GLint previous_texture2 = 0;
                                GLint previous_blend_src_rgb = GL_ONE;
                                GLint previous_blend_dst_rgb = GL_ZERO;
                                GLint previous_blend_src_alpha = GL_ONE;
                                GLint previous_blend_dst_alpha = GL_ZERO;
                                GLint previous_blend_equation_rgb = GL_FUNC_ADD;
                                GLint previous_blend_equation_alpha = GL_FUNC_ADD;
                                glGetBooleanv(GL_DEPTH_WRITEMASK, &depth_mask_was_on);
                                previous_program = (GLint)glx_current_program();
                                glGetIntegerv(GL_ACTIVE_TEXTURE, &previous_active_texture);
                                glGetIntegerv(GL_VIEWPORT, previous_viewport);
                                glGetIntegerv(GL_BLEND_SRC_RGB, &previous_blend_src_rgb);
                                glGetIntegerv(GL_BLEND_DST_RGB, &previous_blend_dst_rgb);
                                glGetIntegerv(GL_BLEND_SRC_ALPHA, &previous_blend_src_alpha);
                                glGetIntegerv(GL_BLEND_DST_ALPHA, &previous_blend_dst_alpha);
                                glGetIntegerv(GL_BLEND_EQUATION_RGB, &previous_blend_equation_rgb);
                                glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &previous_blend_equation_alpha);
                                glActiveTexture(GL_TEXTURE0);
                                glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous_texture0);
                                glActiveTexture(GL_TEXTURE1);
                                glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous_texture1);
                                glActiveTexture(GL_TEXTURE2);
                                glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous_texture2);
                                glActiveTexture(GL_TEXTURE0);

                                glDisable(GL_DEPTH_TEST);
                                glDepthMask(GL_FALSE);
                                /* The world is rendered into postproc.texture with alpha=0 in
                                   many places (geometry colours use a=0). If GL_BLEND is still
                                   enabled from earlier rendering, the composite quad would blend
                                   using that 0 alpha and write NOTHING to the screen — the frame
                                   stays on whatever was last presented (the serverlist). That is
                                   the "frozen serverlist with shaders on" bug. The shader now
                                   also forces alpha=1, but disabling blend here makes it robust
                                   regardless of the sampled colour's alpha. */
                                glDisable(GL_BLEND);
                                glDisable(GL_SCISSOR_TEST);
                                glDisable(GL_CULL_FACE);
                                glViewport(0, 0, settings.window_width, settings.window_height);
                                glActiveTexture(GL_TEXTURE0);

                                postproc.flare_applied = 0;
                                unsigned int scene_texture = postproc.texture;
                                /* === Lens flare pass === */
                                if(settings.lens_flare
                                   && postproc.flare_shader && postproc.flare_fbo && postproc.flare_tex
                                   && postproc.fbo && postproc.depth_tex
                                   && !network_map_transfer) {

                                        mat4 fl_mv, fl_mvp;
                                        glmc_mat4_mul(saved_view2, saved_model2, fl_mv);
                                        glmc_mat4_mul(saved_proj2, fl_mv, fl_mvp);
                                        vec4 fl_sun_world = {
                                                camera_x + 10000.0F * sun_dir[0],
                                                camera_y + 10000.0F * sun_dir[1],
                                                camera_z + 10000.0F * sun_dir[2],
                                                1.0F
                                        };
                                        vec4 fl_sun_clip;
                                        glmc_mat4_mulv(fl_mvp, fl_sun_world, fl_sun_clip);
                                        float fl_sun_len = sqrtf(fl_sun_clip[0] * fl_sun_clip[0]
                                                                       + fl_sun_clip[1] * fl_sun_clip[1]
                                                                       + fl_sun_clip[2] * fl_sun_clip[2]);
                                        if(fl_sun_len > 0.0001F) {
                                                fl_sun_clip[0] /= fl_sun_len;
                                                fl_sun_clip[1] /= fl_sun_len;
                                                fl_sun_clip[2] /= fl_sun_len;
                                        }
                                        float fl_sun_brightness = 107.143F * sun_dir[1];
                                        if(fl_sun_brightness < 0.0F) fl_sun_brightness = 0.0F;
                                        if(fl_sun_brightness > 1.0F) fl_sun_brightness = 1.0F;
                                        fl_sun_brightness *= lighting_sunlight_scale();

                                        /* A no-op full-screen flare still paid for every fragment.
                                           Skip it entirely at night or while the sun is behind us. */
                                        if(fl_sun_brightness > 0.0F && fl_sun_clip[2] > 0.0F) {
                                                glBindFramebuffer(GL_FRAMEBUFFER, postproc.flare_fbo);
                                                glActiveTexture(GL_TEXTURE1);
                                                glBindTexture(GL_TEXTURE_2D, postproc.depth_tex);
                                                glActiveTexture(GL_TEXTURE0);
                                                glBindTexture(GL_TEXTURE_2D, scene_texture);

                                                glx_use_program(postproc.flare_shader);
                                                glUniform3f(postproc.uni_flare_sun_pos, fl_sun_clip[0], fl_sun_clip[1], fl_sun_clip[2]);
                                                glUniform1f(postproc.uni_flare_sun_brightness, fl_sun_brightness);
                                                glUniform1f(postproc.uni_flare_strength, 1.0F);
                                                glUniform1f(glx_uniform_location(postproc.flare_shader, "useCloudMask"),
                                                            sky_drawn && settings.sky_clouds ? 1.0F : 0.0F);

                                                if(postproc.flare_applied) {
                                                        glUniform1f(postproc.uni_flare_include_scene, 0.0F);
                                                        glEnable(GL_BLEND);
                                                        glBlendFunc(GL_ONE, GL_ONE);
                                                } else {
                                                        glUniform1f(postproc.uni_flare_include_scene, 1.0F);
                                                }

#if defined(GLX_PROGRAMMABLE)
                                                if(glx_version) {
                                                        glx_draw_screen_quad();
                                                } else {
#else
                                                glBegin(GL_QUADS);
                                                glTexCoord2f(0.0F, 0.0F); glVertex2f(0.0F, 0.0F);
                                                glTexCoord2f(1.0F, 0.0F); glVertex2f((float)settings.window_width, 0.0F);
                                                glTexCoord2f(1.0F, 1.0F); glVertex2f((float)settings.window_width, (float)settings.window_height);
                                                glTexCoord2f(0.0F, 1.0F); glVertex2f(0.0F, (float)settings.window_height);
                                                glEnd();
#endif
#if defined(GLX_PROGRAMMABLE)
                                                }
#endif

                                                if(postproc.flare_applied) glDisable(GL_BLEND);
                                                glx_use_program(0);
                                                glActiveTexture(GL_TEXTURE1);
                                                glBindTexture(GL_TEXTURE_2D, 0);
                                                glActiveTexture(GL_TEXTURE0);
                                                glBindTexture(GL_TEXTURE_2D, 0);
                                                postproc.flare_applied = 1;
                                        }
                                }

                                if(postproc.flare_applied) scene_texture = postproc.flare_tex;
                                if(postproc.fbo) {
                                        /* Off-screen-FBO path (desktop/non-iOS): bind the screen and
                                           sample the world texture we rendered into. */
                                        glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)live_screen_fbo);
                                        glActiveTexture(GL_TEXTURE0);
                                        glBindTexture(GL_TEXTURE_2D, scene_texture);
                                } else if(postproc.texture) {
                                        /* Copy mode (iOS): the world was just rendered straight to the
                                           screen. Copy it into postproc.texture (reads the currently
                                           bound framebuffer — no FBO id needed, no glReadBuffer which
                                           isn't in GLES2), then the shader quad below redraws it graded
                                           over the same screen. If the quad pass fails for any reason,
                                           the un-graded world is already visible — no more freeze. */
                                        glActiveTexture(GL_TEXTURE0);
                                        glBindTexture(GL_TEXTURE_2D, postproc.texture);
                                        /* Ensure we read from the screen/drawable, not a stale
                                           read framebuffer (iOS copy mode). GLES2 has a single
                                           framebuffer binding point and no GL_READ_FRAMEBUFFER,
                                           so bind the default framebuffer there instead: it
                                           selects the copy source and keeps the draw target for
                                           the grading pass below. */
#ifdef OPENGL_ES
                                        glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)live_screen_fbo);
#else
                                        glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)live_screen_fbo);
#endif
                                        glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, settings.window_width, settings.window_height);
                                }
                                if(postproc.depth_tex && postproc.fbo) {
                                        glActiveTexture(GL_TEXTURE2);
                                        glBindTexture(GL_TEXTURE_2D, postproc.depth_tex);
                                        glActiveTexture(GL_TEXTURE0);
                                }

                                if(postproc.shader) {
                                        // derive final shader factors on CPU once per frame
                                        /* Do not stack manual color adjustments on top of the neutral grade. */
                                        const bool use_cc = settings.color_correction != 0;
                                        float e = use_cc ? 1.0F : 1.0F + settings.exposure / 100.0F;
                                        float ct = use_cc ? 1.0F : 1.0F + settings.contrast / 100.0F;
                                        glx_use_program(postproc.shader);
                                        glUniform1f(postproc.uni_pp_sat, use_cc ? 1.0F : 1.0F + settings.saturation / 100.0F); // pp_sat
                                        glUniform1f(postproc.uni_pp_scale, e * ct);                            // pp_scale
                                        glUniform1f(postproc.uni_pp_bias, 0.5F * (1.0F - ct));                  // pp_bias
                                        glUniform1f(postproc.uni_pp_vig, (settings.vignette / 100.0F) * 4.0F); // pp_vig
                                        glUniform1f(postproc.uni_pp_ca_strength,
                                                    settings.chromatic_aberration ? settings.chromatic_aberration_strength * 0.01F : 0.0F);
                                        glUniform1f(postproc.uni_pp_cc_enabled,
                                                    use_cc ? 1.0F : 0.0F);
                                        /* One scalar uniform selects the optional grade. It adds no
                                           texture reads and no second post-process pass. */
                                        glUniform1f(postproc.uni_pp_enhanced_visuals, settings.enhanced_visuals ? 1.0F : 0.0F);
                                        glUniform2f(postproc.uni_pp_texel, 1.0F / (float)postproc.w, 1.0F / (float)postproc.h);
                                        glUniform1f(postproc.uni_pp_dmg, damagefx_vignette()); // pp_dmg
                                        glUniform1f(postproc.uni_pp_outlines,
                                                    settings.object_outlines && postproc.depth_tex && postproc.fbo ? 1.0F : 0.0F);
                                        glUniform1f(postproc.uni_pp_outline_thickness,
                                                    fmaxf(0.5F, fminf(8.0F, settings.object_outline_thickness)));
                                        glUniform1f(postproc.uni_pp_fog_range, outline_fog_range);
                                        glUniform1f(postproc.uni_pp_depth_near, 0.1F);
                                        glUniform1f(postproc.uni_pp_depth_far, outline_fog_range + CHUNK_SIZE * 4.0F);

#if defined(GLX_PROGRAMMABLE)
                                        if(glx_version) {
                                                glx_draw_screen_quad();
                                        } else {
#else
                                        glBegin(GL_QUADS);
                                        glTexCoord2f(0.0F, 0.0F); glVertex2f(0.0F, 0.0F);
                                        glTexCoord2f(1.0F, 0.0F); glVertex2f((float)settings.window_width, 0.0F);
                                        glTexCoord2f(1.0F, 1.0F); glVertex2f((float)settings.window_width, (float)settings.window_height);
                                        glTexCoord2f(0.0F, 1.0F); glVertex2f(0.0F, (float)settings.window_height);
                                        glEnd();
#endif
#if defined(GLX_PROGRAMMABLE)
                                        }
#endif

                                        glx_use_program(0);
                                }

                                /* Clear the newly presented depth buffer before restoring
                                   every state changed by the post-process pipeline. */
                                glDepthMask(GL_TRUE);
                                glClear(GL_DEPTH_BUFFER_BIT);
                                glDepthMask(depth_mask_was_on);
                                glBlendFuncSeparate((GLenum)previous_blend_src_rgb, (GLenum)previous_blend_dst_rgb,
                                                    (GLenum)previous_blend_src_alpha, (GLenum)previous_blend_dst_alpha);
                                glBlendEquationSeparate((GLenum)previous_blend_equation_rgb,
                                                        (GLenum)previous_blend_equation_alpha);
                                if(depth_test_was_on) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
                                if(blend_was_on) glEnable(GL_BLEND); else glDisable(GL_BLEND);
                                if(scissor_was_on) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);
                                if(cull_was_on) glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE);
                                glActiveTexture(GL_TEXTURE1);
                                glBindTexture(GL_TEXTURE_2D, (GLuint)previous_texture1);
                                glActiveTexture(GL_TEXTURE2);
                                glBindTexture(GL_TEXTURE_2D, (GLuint)previous_texture2);
                                glActiveTexture(GL_TEXTURE0);
                                glBindTexture(GL_TEXTURE_2D, (GLuint)previous_texture0);
                                glActiveTexture((GLenum)previous_active_texture);
                                glx_use_program((GLuint)previous_program);
                                glViewport(previous_viewport[0], previous_viewport[1],
                                           previous_viewport[2], previous_viewport[3]);

                                memcpy(matrix_projection, saved_proj2, sizeof(mat4));
                                memcpy(matrix_view, saved_view2, sizeof(mat4));
                                memcpy(matrix_model, saved_model2, sizeof(mat4));
                                matrix_upload_p();
                                matrix_upload();
                                prof_stage_end(PROF_POSTPROC);
                        }
                }
                /* Rebind the screen for the HUD. The world hold is a separate
                   reason from a map transfer: while awaiting the first Sky the
                   scene FBO is bound and the loading screen would otherwise be
                   drawn off-screen for the whole (up to 3 s) hold. */
                if(needs_postproc && (network_map_transfer || daytime_weather_awaiting_sky())
                   && postproc.fbo) {
                        glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)live_screen_fbo);
                }
        }

        glViewport(0, 0, settings.window_width, settings.window_height);

	if(hud_active->render_3D) {
		flashlight_glare_render(dt_float);
		/* (interpolated render positions were already swapped in before the
		   local player block; see above) */
		hud_active->render_3D();
	}
	player_render_interpolate_end();

        glDisable(GL_DEPTH_TEST);
        glDisable(GL_MULTISAMPLE);
        matrix_identity(matrix_projection);
        matrix_ortho(matrix_projection, 0.0F, settings.window_width, 0.0F, settings.window_height, -1.0F, 1.0F);
        matrix_identity(matrix_view);
        matrix_identity(matrix_model);
        matrix_upload();
        matrix_upload_p();
        float scalex = (settings.window_width / 800.0F);
        float scalef = (settings.window_height / 600.0F);

        if(hud_active->render_2D) {
                prof_stage_begin(PROF_HUD);
                mu_Context* ctx = hud_active->ctx;

                if(ctx) {
                        /* hud_ui_scale() enlarges touch targets and, through
                           Settings -> HUD/UI -> UI Scale, the whole menu. Read
                           live so a committed scale applies on the next frame. */
                        float us = hud_ui_scale();
                        /* Row HEIGHT for height==0 layout rows is style->size.y + padding*2,
                           so scaling size.y AND padding is what enlarges nav/menu buttons and
                           list rows. Base values match microui's default_style. */
                        hud_active->ctx->style->size.x = (int)(68 * us + 0.5F);
                        hud_active->ctx->style->size.y = (int)(10 * us + 0.5F);
                        /* UI Spacing / UI Padding are optional overrides of
                           microui's defaults (4 / 5); a config that never set
                           them leaves 0 and keeps the default. */
                        int ui_pad = (settings.ui_padding >= 1 && settings.ui_padding <= 32)
                                ? settings.ui_padding : 5;
                        int ui_spc = (settings.ui_spacing >= 1 && settings.ui_spacing <= 32)
                                ? settings.ui_spacing : 4;
                        hud_active->ctx->style->padding = (int)(ui_pad * us + 0.5F);
                        hud_active->ctx->style->spacing = (int)(ui_spc * us + 0.5F);
                        hud_active->ctx->style->title_height = (int)(24 * us + 0.5F);
                        hud_active->ctx->style->scrollbar_size = (int)(12 * us + 0.5F);
                        hud_active->ctx->style->thumb_size = (int)(8 * us + 0.5F);

                        ctx->style->corner_radius = (int)(4 * us + 0.5F);
                        ctx->time = window_time();
                        ctx->reduced_motion = settings.ui_reduced_motion;
                        mu_begin(ctx);
                }

                hud_active->render_2D(ctx, scalex, scalef);
                if(ctx) {
                        mu_end(ctx);
                        hud_ime_update();

                        glx_batch2d_flush();
                        glEnable(GL_BLEND);
                        glEnable(GL_SCISSOR_TEST);
                        glScissor(0, 0, settings.window_width, settings.window_height);
                        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                        mu_Command* cmd = NULL;
                        while(mu_next_command(ctx, &cmd)) {
                                switch(cmd->type) {
                                        case MU_COMMAND_TEXT:
                                                glColor4ub(cmd->text.color.r, cmd->text.color.g, cmd->text.color.b, cmd->text.color.a);
                                                font_render(cmd->text.pos.x, settings.window_height - cmd->text.pos.y - cmd->text.offset_y,
                                                                        ctx->text_height(cmd->text.font), cmd->text.str);
                                                glEnable(GL_BLEND);
                                                break;
                                        case MU_COMMAND_RECT:
                                                glColor4ub(cmd->rect.color.r, cmd->rect.color.g, cmd->rect.color.b, cmd->rect.color.a);
                                                texture_draw_empty(cmd->rect.rect.x, settings.window_height - cmd->rect.rect.y,
                                                                                   cmd->rect.rect.w, cmd->rect.rect.h);
                                                break;
                                        case MU_COMMAND_SURFACE:
                                                mu_render_surface(&cmd->surface, hud_emit_surface_strip, NULL);
                                                break;
                                        case MU_COMMAND_ICON:
                                                glColor4ub(cmd->icon.color.r, cmd->icon.color.g, cmd->icon.color.b, cmd->icon.color.a);
                                                int size = min(cmd->icon.rect.w, cmd->icon.rect.h);

                                                if(cmd->icon.id >= HUD_FLAG_INDEX_START - 1) {
                                                        float u, v;
                                                        texture_flag_offset(cmd->icon.id - HUD_FLAG_INDEX_START, &u, &v);

                                                        texture_draw_sector(&texture_ui_flags, cmd->icon.rect.x,
                                                                                                settings.window_height - cmd->icon.rect.y - cmd->icon.offset_y - size * 0.167F, size,
                                                                                                size * 0.667F, u, v, 18.0F / 256.0F, 12.0F / 256.0F);
                                                        glEnable(GL_BLEND);
                                                } else if(hud_active->ui_images) {
                                                        bool resize = false;
                                                        struct texture* img = hud_active->ui_images(cmd->icon.id, &resize);

                                                        if(img) {
                                                                texture_draw(img, cmd->icon.rect.x, settings.window_height - cmd->icon.rect.y - cmd->icon.offset_y,
                                                                                         resize ? size : cmd->icon.rect.w, resize ? size : cmd->icon.rect.h);
                                                                glEnable(GL_BLEND);
                                                        }
                                                }

                                                break;
                                        case MU_COMMAND_CLIP:
                                                glx_batch2d_flush();
                                                glScissor(cmd->clip.rect.x, settings.window_height - (cmd->clip.rect.y + cmd->clip.rect.h),
                                                                  cmd->clip.rect.w, cmd->clip.rect.h);
                                                break;
                                }
                        }
                        glx_batch2d_flush();
                        glDisable(GL_BLEND);
                        glDisable(GL_SCISSOR_TEST);
                }

                /* Post-UI overlay pass: HUD content that has to be composited ON
                   TOP of the menu (see struct hud::render_2D_overlay). This must
                   run here - after the whole microui command list above has been
                   replayed. Anything drawn from inside render_2D only *builds*
                   commands and happens before this loop, so direct GL issued
                   there ends up underneath every translucent panel/button tint.
                   Note the overlay is responsible for its own GL state and for
                   restoring the matrices (skins_render_preview does both). */
                if(hud_active->render_2D_overlay)
                        hud_active->render_2D_overlay(scalex, scalef);
                prof_stage_end(PROF_HUD);
        }

        if(screenshot_anim.active && screenshot_anim.texture) {
                double elapsed = window_time() - screenshot_anim.start_time;
                float t = (float)(elapsed / 1.5);
                if(t >= 1.0F) {
                        screenshot_anim.active = false;
                        glDeleteTextures(1, &screenshot_anim.texture);
                        screenshot_anim.texture = 0;
                } else {
                        float target_scale = 1.0F / 6.0F;
                        float margin = 10.0F;
                        float shrink_end = 0.2F;
                        float fade_start = 0.63F;
                        float ease = min(t / shrink_end, 1.0F);
                        float w = (float)settings.window_width * (1.0F + (target_scale - 1.0F) * ease);
                        float h = (float)settings.window_height * (1.0F + (target_scale - 1.0F) * ease);
                        float x = margin * ease;
                        float y = (float)settings.window_height - margin * ease;
                        float alpha = t <= fade_start ? 1.0F : 1.0F - (t - fade_start) / (1.0F - fade_start);

                        glEnable(GL_BLEND);
                        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                        glColor4f(1.0F, 1.0F, 1.0F, alpha);
                        struct texture screenshot_texture = {.texture_id = (GLuint)screenshot_anim.texture};
                        texture_draw_sector(&screenshot_texture, x, y, w, h, 0.0F, 0.0F, 1.0F, 1.0F);
                        glEnable(GL_BLEND);
                        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                        glx_set_line_width(2.0F);
                        glColor4f(1.0F, 1.0F, 1.0F, alpha);
                        glx_draw_line_2d(x, y, x + w, y);
                        glx_draw_line_2d(x + w, y, x + w, y - h);
                        glx_draw_line_2d(x + w, y - h, x, y - h);
                        glx_draw_line_2d(x, y - h, x, y);
                        glBindTexture(GL_TEXTURE_2D, 0);
                        glDisable(GL_BLEND);
                }
        }

        profiler_draw_overlay();
        /* Submit any solid 2D quads still queued (no-op unless --perf-2d-batch). */
        glx_batch2d_flush();

        if(settings.multisamples > 0)
                glEnable(GL_MULTISAMPLE);
}

void init() {
        glEnable(GL_DEPTH_TEST);
        glEnable(GL_CULL_FACE);
        glCullFace(GL_BACK);
        glFrontFace(GL_CCW);
#ifndef OPENGL_CORE
#ifdef OPENGL_ES
        glHint(GL_PERSPECTIVE_CORRECTION_HINT, GL_FASTEST);
#else
        glHint(GL_PERSPECTIVE_CORRECTION_HINT, GL_NICEST);
#endif
#endif
        glClearDepth(1.0F);
        glDepthFunc(GL_LEQUAL);
#ifndef OPENGL_CORE
        glShadeModel(GL_SMOOTH);
        glDisable(GL_FOG);
#endif

        map_init();

        glx_init();
        lighting_init();
        shadow_init();
        water_init();

        font_init();
        player_init();
        particle_init();
        network_init();
        ping_init();
        kv6_init();
        texture_init();
        sound_init();
        skins_init();
        tracer_init();
        rpc_init();
        hud_init();
        updater_init();
        chunk_init();
        grenade_init();
        bloodmarks_init();
        damagenumbers_init();

        weapon_set(false);
}

void reshape(struct window_instance* window, int width, int height) {
        font_reset();
        glViewport(0, 0, width, height);
        settings.window_width = width;
        settings.window_height = height;
        /* Keep the settings-menu working copy aligned, otherwise an OS resize
           looks like a pending edit there and gets reverted on commit. */
        settings_tmp.window_width = width;
        settings_tmp.window_height = height;
        if(settings.vsync < 2)
                window_swapping(settings.vsync);
        if(settings.vsync > 1)
                window_swapping(0);
}

static int mu_button_translate(int button) {
        switch(button) {
                case WINDOW_MOUSE_LMB: return MU_MOUSE_LEFT;
                case WINDOW_MOUSE_MMB: return MU_MOUSE_MIDDLE;
                case WINDOW_MOUSE_RMB: return MU_MOUSE_RIGHT;
                default: return 0;
        }
}

static int mu_key_translate(int key) {
        switch(key) {
                case WINDOW_KEY_BACKSPACE: return MU_KEY_BACKSPACE;
                case WINDOW_KEY_ENTER: return MU_KEY_RETURN;
                case WINDOW_KEY_SHIFT: return MU_KEY_SHIFT;
                case WINDOW_KEY_CURSOR_LEFT: return MU_KEY_LEFT;
                case WINDOW_KEY_CURSOR_RIGHT: return MU_KEY_RIGHT;
                case WINDOW_KEY_HOME: return MU_KEY_HOME;
                case WINDOW_KEY_END: return MU_KEY_END;
                case WINDOW_KEY_DELETE: return MU_KEY_DELETE;
                default: return 0;
        }
}

void text_input(struct window_instance* window, const char* utf8) {
        if(!utf8 || !utf8[0]) return;

        if(hud_active->ctx)
                mu_input_text(hud_active->ctx, utf8);

        /* Chatlog search has its own per-frame text buffer; route to it
           when the user is on the chatlog HUD with the search bar open.
           The HUD doesn't use a microui textbox (selection, context menu,
           and link modal are all hand-rolled there), so without this hook
           typed characters would feed mu_input_text above and then drop
           into the chat input branch below - which short-circuits anyway
           because chat_input_mode is always CHAT_NO_INPUT while the
           chatlog HUD is active. Net result: the search bar would render
           but never see a single character. */
        if(hud_active == &hud_chatlog && chatlog_search_active()) {
                chatlog_search_text_input(utf8);
                return;
        }

        if(chat_input_mode == CHAT_NO_INPUT)
                return;

        extern int chat_cursor;
        extern int chat_sel_anchor;

        /* Reject control bytes (0x01..0x07 are inline color codes, 0x08..0x1F
           non-printable). \n is allowed for multi-line input. */
        int add = (int)strlen(utf8);
        for(int i = 0; i < add; i++) {
                unsigned char c = (unsigned char)utf8[i];
                if(c < 0x20 && c != '\n') return;
        }

        /* Both indices may outlive a shorter replacement/history entry. */
        int current_len = (int)strlen(chat[0][0]);
        if(chat_cursor < 0) chat_cursor = 0;
        if(chat_cursor > current_len) chat_cursor = current_len;
        if(chat_sel_anchor > current_len) chat_sel_anchor = current_len;

        /* Replace selection if any. */
        if(chat_sel_anchor >= 0 && chat_sel_anchor != chat_cursor) {
                int lo = chat_sel_anchor < chat_cursor ? chat_sel_anchor : chat_cursor;
                int hi = chat_sel_anchor < chat_cursor ? chat_cursor : chat_sel_anchor;
                int len0 = (int)strlen(chat[0][0]);
                memmove(chat[0][0] + lo, chat[0][0] + hi, len0 - hi + 1);
                chat_cursor = lo;
                chat_sel_anchor = -1;
        }

        int len = (int)strlen(chat[0][0]);
        int cap = (int)sizeof(chat[0][0]);

        if(len + add >= cap - 1) return;
        if(chat_cursor < 0) chat_cursor = 0;
        if(chat_cursor > len) chat_cursor = len;
        memmove(chat[0][0] + chat_cursor + add,
                        chat[0][0] + chat_cursor,
                        len - chat_cursor + 1);
        memcpy(chat[0][0] + chat_cursor, utf8, add);
        chat_cursor += add;
}

void keys(struct window_instance* window, int key, int scancode, int action, int mods) {
        if(hud_active->ctx) {
                if(mu_key_translate(key)) {
                        switch(action) {
                                case WINDOW_RELEASE: mu_input_keyup(hud_active->ctx, mu_key_translate(key)); break;
                                case WINDOW_REPEAT:
                                case WINDOW_PRESS: mu_input_keydown(hud_active->ctx, mu_key_translate(key)); break;
                        }
                }

                /* Standard textbox shortcuts. Physical A/X have dedicated
                   internal aliases because those keys are also bound to Move
                   Left and Map Zoom respectively. Ctrl and Command both arrive
                   through `mods`, so this works on Windows/Linux/macOS. */
                if(action == WINDOW_PRESS && mods && mu_textbox_active(hud_active->ctx)) {
                        if(key == WINDOW_KEY_A)
                                mu_input_keydown(hud_active->ctx, MU_KEY_SELECT_ALL);
                        else if(key == WINDOW_KEY_C)
                                mu_input_keydown(hud_active->ctx, MU_KEY_COPY);
                        else if(key == WINDOW_KEY_X)
                                mu_input_keydown(hud_active->ctx, MU_KEY_CUT);
                        else if(key == WINDOW_KEY_V)
                                mu_input_keydown(hud_active->ctx, MU_KEY_PASTE);
                        if(key == WINDOW_KEY_A || key == WINDOW_KEY_C
                           || key == WINDOW_KEY_X || key == WINDOW_KEY_V)
                                return;
                }
        }

        if(action == WINDOW_PRESS) {
                if(show_exit && key != WINDOW_KEY_NO && key != WINDOW_KEY_YES && key != WINDOW_KEY_ESCAPE) {
                        return;
                }

                const struct config_key_pair* ck = config_key(key);
                if(ck && ck->toggle) {
                        if(chat_input_mode == CHAT_NO_INPUT) {
                                window_pressed_keys[key] = !window_pressed_keys[key];
                        }
                } else if(ck) {
                        window_pressed_keys[key] = 1;
                }
        }
        if(action == WINDOW_RELEASE) {
                const struct config_key_pair* ck = config_key(key);
                if(ck && !ck->toggle)
                        window_pressed_keys[key] = 0;
        }

        /* One toggle path for every backend: latch the new state and let
           window_apply() carry out the transition at the start of the next frame.
           The GLFW branch used to duplicate that logic inline, which meant leaving
           fullscreen always restored a hardcoded 800x600 window instead of the real
           windowed size, and it dereferenced glfwGetVideoMode() unchecked (it
           returns NULL when no output is reported, e.g. on Wayland). Routing through
           window_apply() also keeps the fullscreen request at the mode the monitor
           is already in, so F11 can never trigger a display mode switch. */
        if(key == WINDOW_KEY_FULLSCREEN && action == WINDOW_PRESS) { // switch between fullscreen
                settings.fullscreen = !settings.fullscreen;
                settings_tmp.fullscreen = settings.fullscreen;
                window_fromsettings();
        }

        if(key == WINDOW_KEY_SCREENSHOT && action == WINDOW_PRESS) { // take screenshot
                /* Only latch the request here: this callback fires from inside
                   glfwPollEvents()/SDL's event pump, i.e. at the top of the
                   frame before anything is drawn, so there is no finished frame
                   to read yet. screenshot_capture() grabs the frame this
                   request produces, which display() draws before the swap. */
                screenshot_capture_pending = true;
        }

        if(key == WINDOW_KEY_SAVE_MAP && action == WINDOW_PRESS) {
                time_t save_time;
                time(&save_time);
                char save_name[128];
                sprintf(save_name, "vxl/%ld.vxl", (long)save_time);

                if(map_save_file(save_name)) {
                        sprintf(save_name, "Saved map as vxl/%ld.vxl", (long)save_time);
                        chat_add(0, 0x00FFFF, save_name);
                } else {
                        sprintf(save_name, "Could not save map as vxl/%ld.vxl", (long)save_time);
                        chat_add(0, 0xFF4040, save_name);
                }
        } else if(key == WINDOW_KEY_RECORDING && action == WINDOW_PRESS) {
                recorder_toggle_recording();
        }
}

/* Read the frame that display() just finished and write it out as a PNG.
   ────────────────────────────────────────────────────────────────────────
   Called once per frame from the main loop, AFTER display() has drawn the
   whole frame and BEFORE window_present() swaps the buffers - exactly where
   recorder_capture_frame() reads its frames.

   Why it cannot be done from the key handler (which is where it used to
   live): keys() is dispatched by glfwPollEvents()/SDL's event pump, i.e. at
   the top of the frame. At that point nothing has been drawn yet for this
   frame, and the previous frame has already been swapped away, so there is no
   readable image. (The old order polled after the swap, where the back
   buffer's contents were undefined too - the only thing that was still "the
   visible image" was the front buffer, which is what the old code read.)

   Reading GL_FRONT only works where the window system actually hands the
   driver a front buffer. GLX does, so this worked on X11 and XWayland. EGL
   on native Wayland does not: Mesa's platform_wayland.c image loader sets
   image_mask = __DRI_IMAGE_BUFFER_BACK and returns only buffers->back, a
   __DRI_BUFFER_FRONT_LEFT request falls through to
   dri2_egl_surface_alloc_local_buffer() - a freshly allocated buffer that
   was never rendered to - and flushFrontBuffer() is an empty function. The
   readback therefore returns a zeroed buffer and every screenshot came out
   pure black (Debian 13 / GNOME / Wayland). Even on GLX, reading GL_FRONT
   right after a swap is racy (Mesa bug 38123).

   Reading the back buffer before the swap is the portable way to do this and
   needs no extension: the back buffer is by definition the frame we just
   drew. On GLES glReadBuffer is a no-op (common.h) and the readback comes
   from the back buffer anyway, so the mobile path is unaffected. */
static void screenshot_capture(void) {
        if(!screenshot_capture_pending)
                return;
        screenshot_capture_pending = false;

        int w = settings.window_width;
        int h = settings.window_height;
        if(w <= 0 || h <= 0) {
                log_warn("Screenshot skipped: no valid framebuffer size (%ix%i)", w, h);
                return;
        }

        time_t pic_time;
        time(&pic_time);
        char pic_name[128];
        snprintf(pic_name, sizeof(pic_name), "screenshots/%ld.png", (long)pic_time);

        /* Room for two frames: the readback lands in the first half, the
           vertically flipped copy that actually gets encoded in the second. */
        if((size_t)w > SIZE_MAX / 8 / (size_t)h) {
                log_warn("Screenshot skipped: framebuffer dimensions are too large (%ix%i)", w, h);
                return;
        }
        size_t frame_bytes = (size_t)w * (size_t)h * 4;
        unsigned char* pic_data = malloc(frame_bytes * 2);
        CHECK_ALLOCATION_ERROR(pic_data)
        unsigned char* flipped = pic_data + frame_bytes;

        /* Read the on-screen framebuffer and not whatever FBO a previous pass
           may have left bound (iOS uses a non-zero default FBO, and the
           post-processing passes bind away from the screen). display() already
           re-binds it, this just keeps the readback independent of that. */
        glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)window_gl_default_framebuffer);
        glReadBuffer(GL_BACK);
        glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pic_data);

        unsigned char rgb_or = 0;
        for(int y = 0; y < h; y++) { // mirror image (top-bottom)
                unsigned char* dst = flipped + (size_t)y * (size_t)w * 4;
                memcpy(dst, pic_data + (size_t)(h - y - 1) * (size_t)w * 4, (size_t)w * 4);

                for(int x = 0; x < w; x++) {
                        rgb_or |= (unsigned char)(dst[(size_t)x * 4] | dst[(size_t)x * 4 + 1] | dst[(size_t)x * 4 + 2]);
                        /* The alpha of the default framebuffer is meaningless
                           (EGL configs on Wayland commonly have 8 alpha bits
                           that the renderer never writes), so force opaque -
                           otherwise the PNG is fully transparent and image
                           viewers show it as black. */
                        dst[(size_t)x * 4 + 3] = 255;
                }
        }

        if(!rgb_or)
                log_warn("Screenshot readback is completely black (%ix%i) - either a genuinely black "
                         "frame or a driver that refused the back-buffer read", w, h);

        unsigned lodepng_err = lodepng_encode32_file(pic_name, flipped, w, h);

        if(screenshot_anim.texture)
                glDeleteTextures(1, &screenshot_anim.texture);
        glGenTextures(1, &screenshot_anim.texture);
        glBindTexture(GL_TEXTURE_2D, screenshot_anim.texture);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, flipped);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glBindTexture(GL_TEXTURE_2D, 0);
        screenshot_anim.active = true;
        screenshot_anim.start_time = window_time();

        free(pic_data);

        if(lodepng_err) {
                log_error("Could not write %s (lodepng error %u)", pic_name, lodepng_err);
                snprintf(pic_name, sizeof(pic_name), "Could not save screenshot (error %u)", lodepng_err);
                chat_add(0, 0xFF4040, pic_name);
        } else {
                snprintf(pic_name, sizeof(pic_name), "Saved screenshot as screenshots/%ld.png", (long)pic_time);
                chat_add(0, 0x00FFFF, pic_name);
        }

        sound_create(SOUND_LOCAL, &sound_screenshot, 0.0F, 0.0F, 0.0F);
}

void mouse_click(struct window_instance* window, int button, int action, int mods) {
        if(hud_active->input_mouseclick) {
                double x, y;
                window_mouseloc(&x, &y);
                hud_active->input_mouseclick(x, y, button, action, mods);
        }

        if(hud_active->ctx) {
                double x, y;
                window_mouseloc(&x, &y);
                switch(action) {
                        case WINDOW_PRESS: mu_input_mousedown(hud_active->ctx, x, y, mu_button_translate(button)); break;
                        case WINDOW_RELEASE: mu_input_mouseup(hud_active->ctx, x, y, mu_button_translate(button)); break;
                }
        }
}

void mouse(struct window_instance* window, double x, double y) {
        if(hud_active->input_mouselocation)
                hud_active->input_mouselocation(x, y);
        if(hud_active->ctx)
                mu_input_mousemove(hud_active->ctx, x, y);
}

void mouse_scroll(struct window_instance* window, double xoffset, double yoffset) {
        if(hud_active->input_mousescroll)
                hud_active->input_mousescroll(yoffset);
        if(hud_active->ctx)
                mu_input_scroll(hud_active->ctx, -xoffset * 50, -yoffset * 50);
}

void deinit() {
        prof_shutdown();

        recorder_shutdown();
        rpc_deinit();
        ping_deinit(); /* Join before freeing HUD state used by ping callbacks. */
        chathistory_reset(); /* Join the log reader before closing its state. */
        updater_deinit(); /* Join the update worker before the HUD it reads is freed. */
        postproc_release_all();
        /* Workers must stop before map/GL storage is released; keep the GL
           context alive through all texture, display-list and shader cleanup. */
        if(network_connected)
                network_disconnect();
        /* The tower defense host runs its own thread and calls back into
           the HUD roster when a map advances. Stop it before the HUD and
           the map storage go away, so the thread cannot touch them. */
        td_server_stop();
        /* The collapse worker may enqueue chunk work; stop it before joining
           chunk workers, and keep map/water/lighting storage alive until both. */
        map_stop_worker();
        chunk_deinit();
        water_deinit();
        hud_deinit();
        map_deinit();
        particle_deinit();
        muzzleflash_deinit();
        duststorm_deinit();
        snowstorm_deinit();
        tracer_deinit();
        grenade_deinit();
        sound_deinit();
        glowing_blocks_deinit();
        lighting_deinit();
        sky_deinit();
        shadow_deinit();
        texture_blocks_release_normal_map();
        glx_deinit();
        window_deinit();
}

void on_error(int i, const char* s) {
        log_fatal("Major error occured: [%i] %s", i, s);
}

#if defined(OS_APPLE)
/* ── iOS resource staging ─────────────────────────────────────────────────────
   Copies the read-only bundle assets into the writable prefs dir on first run
   (or after a version bump) so the rest of the engine can keep using relative
   paths verbatim. Pure POSIX + SDL filesystem; no Objective-C needed. */
#include <dirent.h>

static void ios_copy_file(const char* src, const char* dst) {
        struct stat ss, ds;
        if(stat(src, &ss) != 0) return;
        if(stat(dst, &ds) == 0 && ds.st_mtime >= ss.st_mtime) return;
        FILE* in = fopen(src, "rb");
        if(!in) return;
        FILE* out = fopen(dst, "wb");
        if(!out) { fclose(in); return; }
        char buf[1 << 16];
        size_t n;
        while((n = fread(buf, 1, sizeof(buf), in)) > 0)
                fwrite(buf, 1, n, out);
        fclose(out);
        fclose(in);
}

static void ios_copy_tree(const char* src, const char* dst) {
        ks_mkdir(dst, 0755);
        DIR* d = opendir(src);
        if(!d) return;
        struct dirent* e;
        while((e = readdir(d))) {
                const char* nm = e->d_name;
                if(!strcmp(nm, ".") || !strcmp(nm, ".."))
                        continue;
                /* Never copy bundle metadata or the executable itself. */
                if(!strcmp(nm, "client") || !strcmp(nm, "Info.plist")
                   || !strcmp(nm, "PkgInfo") || !strcmp(nm, "_CodeSignature")
                   || !strcmp(nm, "embedded.mobileprovision"))
                        continue;
                char s[2048], t[2048];
                snprintf(s, sizeof(s), "%s/%s", src, nm);
                snprintf(t, sizeof(t), "%s/%s", dst, nm);
                struct stat st;
                if(stat(s, &st) != 0)
                        continue;
                if(S_ISDIR(st.st_mode))
                        ios_copy_tree(s, t);
                else
                        ios_copy_file(s, t);
        }
        closedir(d);
}

static void ios_stage_resources_and_chdir(void) {
        char* base = SDL_GetBasePath();                       /* read-only bundle */
        char* pref = SDL_GetPrefPath("KyroSpades", "client"); /* writable sandbox */
        if(!pref) {
                if(base) SDL_free(base);
                return;
        }

        char stamp[2048];
        snprintf(stamp, sizeof(stamp), "%s.staged_version", pref);

        int need_stage = 1;
        FILE* sf = fopen(stamp, "r");
        if(sf) {
                char have[64] = {0};
                if(fgets(have, sizeof(have), sf))
                        need_stage = strcmp(have, KYROSPADES_VERSION) != 0;
                fclose(sf);
        }

        if(need_stage && base) {
                log_info("iOS: staging bundle resources into %s", pref);
                ios_copy_tree(base, pref);
                sf = fopen(stamp, "w");
                if(sf) { fputs(KYROSPADES_VERSION, sf); fclose(sf); }
        }

        if(chdir(pref) != 0)
                log_error("iOS: chdir to prefs dir failed");

        if(base) SDL_free(base);
        SDL_free(pref);
}
#endif /* OS_APPLE */

/* ── Diagnostic render presets ─────────────────────────────────────────────
   `--perf-preset=bs` forces this client onto ButterSpades' render profile so
   the two can be compared like-for-like. It is deliberately NOT written back
   to config.ini: it is a measurement tool, not a user preference. Anything the
   preset cannot change at runtime (pixel format/MSAA) is applied before
   window_init(), which is why the preset is resolved before that call. */
static void main_apply_perf_preset_bs(void) {
        settings.multisamples = 0;
        settings.render_scale = 100;
        settings.ambient_occlusion = 0;
        settings.ao_multiplier = 1.0F;
        settings.greedy_meshing = 0;
        settings.smooth_fog = 0;
        settings.force_displaylist = 0;

        /* ButterSpades renders straight to the back buffer: no off-screen
           target, no grading, no depth-based outlines. */
        settings.exposure = 0.0F;
        settings.saturation = 0.0F;
        settings.contrast = 0.0F;
        settings.vignette = 0.0F;
        settings.color_correction = 0;
        settings.chromatic_aberration = 0;
        settings.object_outlines = 0;
        settings.lens_flare = 0;
        settings.sky_gradient = 0;
        settings.muzzle_flash = 1;
        settings.sky_clouds = 0;
        settings.enhanced_visuals = 0;

        /* Upstream terrain is fixed-function with baked vertex colours. */
        settings.dynamic_lights = 0;
        settings.flash_lights = 0;
        settings.tracer_lights = 0;
        settings.shadow_quality = 0;
        settings.shadow_intensity = 0.0F;
        settings.textured_blocks = 0;

        /* Upstream water is static map geometry. */
        settings.water_shader = 0;
        settings.water_waves = 0;

        settings.camera_fov = CAMERA_DEFAULT_FOV;
        settings.render_distance = 128.0F;
        settings.spectator_fog_distance = 128.0F;

        log_info("Perf preset: butterSpades parity (MSAA off, no post-process, no dynamic lights, "
                 "no water mesh, no baked shadows, fov %.0f)", settings.camera_fov);
}

/* Frame-cap wait. Called at the TOP of the loop, before window_poll(), so the
   wait happens before input is read rather than after it. The old order slept
   at the end of the frame, i.e. right after glfwPollEvents()/SDL_PollEvent()
   had already collected the newest mouse and key state - so every event then
   sat through the rest of the sleep plus a whole update+draw before anything
   used it. At 420 fps that is small, but a 144 Hz or 240 Hz cap is 4-7 ms of
   pure added latency, worst felt in mouse look.

   settings.vsync > 1 means "software cap at that rate" (vsync itself is off;
   see window_swapping()). settings.vsync <= 1 means "no cap": vblank or
   nothing already paces us, so there is nothing to wait for. */
static double frame_pace_remaining(double now, double frame_start, int cap_hz) {
        if(cap_hz <= 1)
                return 0.0;
        double remain = frame_start + 1.0 / cap_hz - now;
        return remain > 0.0 ? remain : 0.0;
}

/* Wait out this frame's remaining slot. Precise pacing (the default) sleeps
   coarsely down to the last millisecond and spins the rest, because a plain
   nanosleep regularly overshoots by milliseconds - which shows up as judder. */
static void frame_pace_wait(double frame_start) {
        if(settings.vsync <= 1)
                return;
        double remain = frame_pace_remaining(window_time(), frame_start, settings.vsync);
        if(remain <= 0.0)
                return;

        if(!settings.precise_pacing) {
                struct timespec ts;
                ts.tv_sec = (int)remain;
                ts.tv_nsec = (remain - (double)ts.tv_sec) * 1000000000.0;
                nanosleep(&ts, NULL);
                return;
        }

        const double spin_window = 0.001;
        double deadline = frame_start + 1.0 / settings.vsync;
        while(remain > 0.0) {
                if(remain > spin_window * 1.2) {
                        double sl = remain - spin_window;
                        struct timespec ts;
                        ts.tv_sec = (int)sl;
                        ts.tv_nsec = (sl - (double)ts.tv_sec) * 1000000000.0;
                        nanosleep(&ts, NULL);
                }
                remain = deadline - window_time();
        }
}

int main(int argc, char** argv) {
        settings.multisamples = 2;
        settings.render_scale = 100;
        settings.ambient_occlusion = 1;
        settings.ao_multiplier = 1.0F;
        settings.shadow_quality = 1; /* directional terrain shadows */
        settings.shadow_intensity = 0.40F;
        settings.sky_gradient = 0;
        settings.sky_gradient_intensity = 0.5F;
        settings.sky_clouds = 0;
        settings.enhanced_visuals = 1;
        settings.sky_cloud_coverage = 0.5F;
        settings.water_waves = 1;
        settings.water_wave_intensity = 2.0F;
        settings.water_wave_speed = 1.0F;
        settings.water_wave_mode = 0;
        settings.water_wave_tile_size = 2;
        settings.render_distance = 128.0F;
        settings.spectator_fog_distance = 128.0F;
        settings.spectator_acceleration = 90.0F;
        settings.window_width = 800;
        settings.window_height = 600;
        settings.player_arms = 1;
        settings.camera_movement = 0;
        settings.fullscreen = 0;
        settings.ui_accent_r = 200;
        settings.ui_accent_g = 200;
        settings.ui_accent_b = 200;
        settings.ui_rgb = 0;
        settings.ui_rgb_speed = 1.0F;
        settings.hud_shadows = 0;
        settings.healthbar = 0;
        settings.ammo_crosshair = 0;
        settings.free_aim = 0;
        settings.free_aim_deadzone_h = 6.0F;
        settings.free_aim_deadzone_v = 4.0F;
        settings.greedy_meshing = 0;
        /* The look formula is `setting / 5.0F * MOUSE_SENSITIVITY`, so the
           neutral value of this setting is 5 — NOT the raw radians/pixel
           constant MOUSE_SENSITIVITY (0.002), which would render the camera
           effectively frozen. */
        settings.mouse_sensitivity = 5.0F;
        settings.show_news = 1;
        settings.show_fps = 0;
        settings.discord_rpc = 1;
        settings.volume = 10;
        settings.voxlap_models = 0;
        settings.force_displaylist = 0;
        settings.invert_y = 0;
        settings.smooth_fog = 0;
        settings.water_shader = 1;
        settings.particle_animations = 1;
        /* The gameplay default is wider; keep the 70-degree minimum and ADS defaults. */
        settings.camera_fov = 90.0F;
        settings.rifle_ads_fov = CAMERA_DEFAULT_FOV;
        settings.shotgun_ads_fov = CAMERA_DEFAULT_FOV;
        settings.smg_ads_fov = CAMERA_DEFAULT_FOV;
        settings.ads_zoom_animation = 0;
        settings.disable_dynamic_fov = 0;
        settings.textured_blocks = 0;
        settings.minimap_zoom = 3;
        settings.skin_spade = 0;
        settings.skin_grenade = 0;
        settings.skin_rifle = 0;
        settings.skin_smg = 0;
        settings.skin_shotgun = 0;
        settings.skin_player = 0;
        settings.skin_intel = 0;
        settings.skin_tent = 0;
        /* Default colour settings; saved user preferences override these. */
        settings.lighten_colors = 120;
        settings.exposure = 3.0F;
        settings.saturation = 1.0F;
        settings.contrast = 0.0F;
        settings.vignette = 0.0F;
        /* ── Post-processing ───────────────────────────────────────────────── */
        settings.object_outlines = 0; /* off: the antialiased scene reads well without contours */
        settings.object_outline_thickness = 0.7F; /* kept for anyone who turns outlines back on */
        settings.chromatic_aberration = 0; /* off by default; user can enable it */
        settings.chromatic_aberration_strength = 1.5F;
        settings.color_correction = 1;
        settings.dynamic_lights = 1;
        settings.all_player_flashlights = 0; /* Opt-in: never alter remote visuals on upgrade. */
        settings.flash_lights = 1;
        settings.tracer_lights = 1;
        settings.dynamic_light_intensity = 3.0F;
        settings.chat_mention_r = 255;
        settings.chat_mention_g = 255;
        /* Movement-feel / network smoothing defaults: all on, each can be
           toggled independently in settings for A/B comparison. */
        settings.net_smooth_corrections = 1;
        settings.net_fast_position = 1;
        settings.net_early_opt = 1;
        settings.net_unsequenced_orient = 1;
        settings.render_interpolation = 1;
        settings.precise_pacing = 1;
        /* Opt-in: glFinish() after the swap. Off by default because it costs
           some fps; it only buys anything on top of the frame order above. */
        settings.present_finish = 0;
        settings.raw_aim = 1;
        settings.crouch_instant = 1;
        settings.view_bob = 1;
        settings.view_bob_intensity = 2.0F;
        settings.land_dip = 1;
        settings.camera_shake = 1;
        settings.damage_feedback = 1;
        /* Signature client defaults, enabled out of the box (each can be
           disabled individually in settings): floating damage numbers,
           session/technical stats, the live player counter and spectator ESP. */
        settings.damage_numbers = 1;
        settings.boss_xray = 1;
        settings.killfeed_distance = 1; /* killfeed says how far the kill came from */
        settings.player_stats = 1;
        settings.player_technical_stats = 1;
        settings.show_live_player_count = 1;
        settings.esp_in_spec = 1;
        strcpy(settings.name, "DEV_CLIENT");
        strcpy(settings.ui_language, "en_US");

#if defined(__ANDROID__)
        /* The process CWD on Android is "/" (read-only). Switch to the app's
           private external storage dir (writable, needs no permission, removed on
           uninstall) so every relative write path below resolves correctly. */
        {
                const char* base = SDL_AndroidGetExternalStoragePath();
                if(!base || chdir(base) != 0) {
                        const char* internal = SDL_AndroidGetInternalStoragePath();
                        if(internal) chdir(internal);
                }
        }
#elif defined(OS_IOS)
        /* iOS sandboxes every app: the .app bundle is read-only and the process
           CWD is not writable. We copy the read-only assets out of the bundle
           into the writable prefs dir once (re-staged when the version changes),
           then chdir there so all the existing relative paths — both reads and
           writes — resolve exactly like they do on desktop. */
        ios_stage_resources_and_chdir();
#elif defined(OS_APPLE)
        {
                char* base = SDL_GetBasePath();
                char* pref = SDL_GetPrefPath("KyroSpades", "client");
                if(pref) {
                        if(base) {
                                char res[2048];
                                snprintf(res, sizeof(res), "%s../Resources", base);
                                ios_copy_tree(res, pref);
                        }
                        chdir(pref);
                        SDL_free(pref);
                }
                if(base) SDL_free(base);
        }
#endif
        /* Create the writable subdirs on every platform. "demos" is included now —
           it was never created before, which is why the Demos screen failed. */
        if(!file_dir_exists("logs"))
                file_dir_create("logs");
        if(!file_dir_exists("demos"))
                file_dir_create("demos");
        if(!file_dir_exists("cache"))
                file_dir_create("cache");
        if(!file_dir_exists("screenshots"))
                file_dir_create("screenshots");
        if(!file_dir_exists("vxl"))
                file_dir_create("vxl");

        log_set_level(LOG_INFO);

        time_t t = time(NULL);
        char buf[32];
        strftime(buf, 32, "logs/%Y-%m-%d.log", localtime(&t));
        FILE* logfp = fopen(buf, "a");
        if(logfp) {
                /* Match the log content's ISO-8601 date and keep the file
                   line-buffered so messages survive a crash / hard quit. */
                setvbuf(logfp, NULL, _IOLBF, 0);
                log_set_fp(logfp);
        }

        srand(t);

        log_info("Game started!");
        log_info("KyroSpades %s %s", KYROSPADES_VERSION, BS_VER_INFO);

        settings.replay_enabled = -1;

        /* ── Command line ─────────────────────────────────────────────────────
           Parsed before config_reload()/window_init() so the diagnostic preset
           and the profiler influence window creation (MSAA) and the very first
           frame. Unknown flags are ignored; the first bare argument is still a
           server address, as before. */
        const char* connect_arg = NULL;
        int perf_preset_bs = 0;
        int batch2d_requested = 0;
        int prof_requested = 0;
        int started_by_updater = 0;
        char prof_csv[400] = {0};

        for(int i = 1; i < argc; i++) {
                if(!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
                        log_info("Usage: client                       [server browser]");
                        log_info("       client -aos://<ip>:<port>    [custom address]");
                        log_info("       client <XXXX-XXXX>[/password] [a friend's room, by its code]");
                        log_info("       client --perf-preset=bs|default [diagnostic render presets]");
                        log_info("       client --prof                [CPU frame profiler overlay, toggle with F9]");
                        log_info("       client --prof-log[=file.csv] [also write per-frame samples to CSV]");
                        log_info("       client --perf-2d-batch     [batch solid 2D quads into shared draws]");
                        exit(0);
                } else if(!strcmp(argv[i], "--updated")) {
                        started_by_updater = 1;
                } else if(!strcmp(argv[i], "--perf-2d-batch")) {
                        batch2d_requested = 1;
                } else if(!strcmp(argv[i], "--prof")) {
                        prof_requested = 1;
                } else if(!strncmp(argv[i], "--prof-log", 10)) {
                        prof_requested = 1;
                        if(argv[i][10] == '=' && argv[i][11])
                                snprintf(prof_csv, sizeof(prof_csv), "%s", argv[i] + 11);
                        else
                                snprintf(prof_csv, sizeof(prof_csv), "logs/profiler.csv");
                } else if(!strcmp(argv[i], "--perf-preset=bs")
                          || !strcmp(argv[i], "--perf-preset=butterspades")) {
                        perf_preset_bs = 1;
                } else if(!strncmp(argv[i], "--perf-preset=default", 21)) {
                        perf_preset_bs = 0;
                } else if(!strncmp(argv[i], "-aos://", 7)) {
                        connect_arg = argv[i] + 1;
                } else if(argv[i][0] != '-') {
                        connect_arg = argv[i];
                }
        }

        config_reload();

        /* The updater starts the new client with --updated. The published
           release can look newer than the commit it was built from, so the
           fresh client waits before it checks again. */
        if(started_by_updater)
                updater_delay_check_after_update();

        if(perf_preset_bs)
                main_apply_perf_preset_bs();

        /* The profiler is initialised once the log directory exists (it does by
           now) and before the loop, so the very first frames are sampled. */
        if(batch2d_requested) {
                glx_batch2d_enable(true);
                log_info("2D quad batching enabled (experimental)");
        }

        prof_init(prof_requested != 0, prof_csv[0] ? prof_csv : NULL);
        if(prof_enabled())
                log_info("CPU frame profiler enabled%s%s", prof_csv[0] ? ", csv: " : "", prof_csv);

        if(settings.recording_fps == 0) settings.recording_fps = 60;
        if(settings.recording_bitrate_kbps == 0) settings.recording_bitrate_kbps = 2000;
        if(settings.replay_enabled == -1) {
                settings.replay_enabled = 0;
                if(settings.replay_duration == 0) settings.replay_duration = 30;
        }
        settings_tmp.recording_fps = settings.recording_fps;
        settings_tmp.recording_bitrate_kbps = settings.recording_bitrate_kbps;

        if(settings.debug_log) {
                log_set_level(LOG_TRACE);
                log_info("Debug logging enabled (LOG_TRACE)");
        }

        window_init();
        window_fromsettings();

#ifndef OPENGL_ES
#ifdef OPENGL_CORE
        /* GLEW otherwise filters extension entry points that are exposed by a
           strict Core context without appearing in the legacy extension list. */
        glewExperimental = GL_TRUE;
#endif
        if(glewInit()) {
#ifdef OPENGL_CORE
                log_fatal("Could not load the OpenGL 3.3 Core entry points");
                window_deinit();
                exit(1);
#else
                log_error("Could not load extended OpenGL functions!");
#endif
        } else {
                log_debug("GLEW initialized successfully");
        }
#endif

        {
                const char* vendor = (const char*)glGetString(GL_VENDOR);
                const char* renderer = (const char*)glGetString(GL_RENDERER);
                const char* version = (const char*)glGetString(GL_VERSION);
                const char* glsl = (const char*)glGetString(GL_SHADING_LANGUAGE_VERSION);
                log_info("Vendor: %s", vendor ? vendor : "(null)");
                log_info("Renderer: %s", renderer ? renderer : "(null)");
                log_info("Version: %s", version ? version : "(null)");
                log_debug("GLSL: %s", glsl ? glsl : "(null)");
        }

        if(settings.multisamples > 0) {
                glEnable(GL_MULTISAMPLE);
                log_info("MSAAx%i on", settings.multisamples);
        }

        int gl_errors_drained = 0;
        while(gl_errors_drained < 64 && glGetError() != GL_NO_ERROR)
                gl_errors_drained++;
        if(gl_errors_drained == 64)
                log_warn("GL error queue did not drain after 64 reads");

        init();
        recorder_init();
        atexit(deinit);

        if(settings.replay_enabled)
                recorder_buffer_start();

        if(settings.vsync < 2)
                window_swapping(settings.vsync);
        if(settings.vsync > 1)
                window_swapping(0);

        if(connect_arg) {
                /* "HK4M-7TRW" or "HK4M-7TRW/password": a friend's match by its room code */
                char room_code[16], room_password[64];
                int connected = network_room_parse(connect_arg, room_code, room_password, sizeof room_password)
                        ? network_connect_room(room_code, room_password)
                        : network_connect_string(connect_arg);
                if(!connected) {
                        log_error("Error: Connection failed (use --help for instructions)");
                        exit(1);
                } else {
                        log_info("Connection to %s successful", connect_arg);
                        hud_change(&hud_ingame);
                }
        }

        double last_frame_start = window_time();
        double physics_time_fixed = 0.0F;
        double physics_time_fast = 0.0F;

        int first_frame = 1;
        while(!window_closed()) {
                /* The updater asks the game to close when the update was
                   applied. The worker cannot close the game itself:
                   exit() would run the cleanup handlers on the worker
                   thread while this thread is still drawing the picture. */
                if(updater_exit_requested())
                        break;

                /* Frame cap first, then input: the pacing wait now happens
                   before the newest events are read instead of after them, so
                   this frame uses the input the player just produced. The very
                   first frame has no previous start to pace against. */
                if(!first_frame)
                        frame_pace_wait(last_frame_start);
                first_frame = 0;

                prof_frame_begin();
                glx_frame_stats_reset();

                double frame_start = window_time();
                double dt = fmax(frame_start - last_frame_start, 0.0);
                last_frame_start = frame_start;
                dt_float = (float)dt;

                /* Read this frame's input as late as possible before it is
                   used: network service, physics, camera and display below all
                   work from the state polled here. */
                window_poll();
                hud_process_aimtrainer_request();
                aimtrainer_update_clock();
                if(window_closed() || updater_exit_requested())
                        break;

                /* Process incoming network events as early as possible so
                   this frame's physics, input and render see them (instead
                   of only at end-of-frame). */
                if(settings.net_early_opt) {
                        prof_stage_begin(PROF_NETWORK_IN);
                        network_service();
                        prof_stage_end(PROF_NETWORK_IN);
                }

                /* Menus can cover an active multiplayer game. Rendering a HUD
                   must not pause its simulation or send frozen positions to
                   the server. Clear gameplay controls before the fixed tick;
                   preserve crouch as the chat input path does. */
                if(network_connected && !hud_active->render_world) {
                        /* Bit 5 is crouch; keep its collision state across menus. */
                        players[local_player_id].input.keys.packed &= 0b00100000;
                        players[local_player_id].input.buttons.packed = 0;
                        button_map[0] = button_map[1] = button_map[2] = 0;
                }
                bool weather_world_ready = !network_map_transfer
                        && !daytime_weather_awaiting_sky()
                        && (hud_active->render_world || network_connected);
                if(hud_active->render_world || network_connected) {
                        prof_stage_begin(PROF_PHYSICS);

                        physics_time_fast += dt;
                        physics_time_fixed += dt;

// these run at exactly ~60fps
#define PHYSICS_STEP_TIME (1.0 / 60.0)
                        int fixed_catchup_count = 0;
                        while(physics_time_fixed >= PHYSICS_STEP_TIME && fixed_catchup_count < 4) {
                                physics_time_fixed -= PHYSICS_STEP_TIME;
                                fixed_catchup_count++;
                                if(!demo_is_frozen()) {
                                        /* snapshot pre-tick state for the
                                           partial-tick render interpolation */
                                        player_snapshot_prev();
                                        player_update(PHYSICS_STEP_TIME, 1);
                                        if(hud_active == &hud_ingame)
                                                aimtrainer_tick(PHYSICS_STEP_TIME);
                                        grenade_update(PHYSICS_STEP_TIME);
                                        smoke_ext_render(PHYSICS_STEP_TIME);
                                        smoke_ext_turrets_update(PHYSICS_STEP_TIME);
                                        smoke_ext_boss_update(PHYSICS_STEP_TIME);
                                        apply_smoke_core();
                                }
                        }

                // these run at min. ~60fps but as fast as possible
                // cap catch-up iterations to prevent spiral of death:
                // if a frame is slow (high dt), the loop would run many times,
                // each calling expensive camera updates (e.g. bodyview ray-march),
                // making the next frame even slower in a feedback loop.
                double step = fmin(dt, PHYSICS_STEP_TIME);
                int max_catchup = 4;
                int catchup_count = 0;
                while(step > 0 && physics_time_fast >= step && catchup_count < max_catchup) {
                        physics_time_fast -= step;
                        if(!demo_is_frozen())
                                player_update(step, 0);
                        /* FPS camera follows the falling player behind menus;
                           other controllers can read movement keys directly. */
                        if(hud_active->render_world || camera_mode == CAMERAMODE_FPS)
                                camera_update(step);
                        tracer_update(step);
                        particle_update(step);
                        bloodmarks_update(step);
                        damagenumbers_update(step);
                        int storm_weather = settings.snow_storm || settings.dust_storm;
                        if(settings.rain && !storm_weather) {
                                particle_create_rain();
                        }
                        if(settings.snow && !storm_weather) {
                                particle_create_snow();
                        }
                        if(weather_world_ready) {
                                duststorm_update(step);
                                snowstorm_update(step);
                        }

                        if(weather_world_ready && settings.rain && !weather_rain_sound_active) {
                                sound_rain_start();
                                weather_rain_sound_active = 1;
                        } else if((!weather_world_ready || !settings.rain) && weather_rain_sound_active) {
                                sound_rain_stop();
                                weather_rain_sound_active = 0;
                        }
                        // Advance rain sound fade (Mineclonia-style -0.5/s fade-out when stopping).
                        sound_rain_update(step);
                        if(weather_world_ready && settings.snow_storm && !weather_snow_sound_active) {
                                sound_snow_start();
                                weather_snow_sound_active = 1;
                        } else if((!weather_world_ready || !settings.snow_storm) && weather_snow_sound_active) {
                                sound_snow_stop();
                                weather_snow_sound_active = 0;
                        }
                        sound_snow_update(step);
                        if(weather_world_ready && settings.dust_storm && !weather_dust_sound_active) {
                                sound_dust_start();
                                weather_dust_sound_active = 1;
                        } else if((!weather_world_ready || !settings.dust_storm) && weather_dust_sound_active) {
                                sound_dust_stop();
                                weather_dust_sound_active = 0;
                        }
                        sound_dust_update(step);
                        map_collapsing_update(step);
                        catchup_count++;
                }
                // discard excess accumulated time to prevent buildup.
                // Apply the same clamp to BOTH accumulators so the fixed-step
                // physics loop and the fast loop stay in sync; otherwise a
                // stutter causes fixed-step player_update to keep catching up
                // in slow-mo while particles/tracers jump ahead.
                if(physics_time_fast > PHYSICS_STEP_TIME * 2)
                        physics_time_fast = PHYSICS_STEP_TIME;
                if(physics_time_fixed > PHYSICS_STEP_TIME * 2)
                        physics_time_fixed = PHYSICS_STEP_TIME;

                /* partial-tick fraction for render interpolation: how far we
                   are into the current, still-unfinished physics tick */
                physics_tick_alpha = settings.render_interpolation
                        ? (float)fmin(fmax(physics_time_fixed / PHYSICS_STEP_TIME, 0.0), 1.0)
                        : 1.0F;
                        prof_stage_end(PROF_PHYSICS);
                } else {
                        physics_tick_alpha = 1.0F;
                        /* Leaving the world must silence weather loops and lightning. */
                        if(weather_rain_sound_active) { sound_rain_stop(); weather_rain_sound_active = 0; }
                        if(weather_snow_sound_active) { sound_snow_stop(); weather_snow_sound_active = 0; }
                        if(weather_dust_sound_active) { sound_dust_stop(); weather_dust_sound_active = 0; }
                        sound_rain_update(dt_float);
                        sound_snow_update(dt_float);
                        sound_dust_update(dt_float);
                }

                /* Pending jump builds must be checked even after a short click
                   is released, and outside the render/interpolation pass. */
                player_update_pending_block();
                player_edit_mode_update();

                /* Damage-feedback vignette fades out every frame, including
                   while a menu is open over the world. */
                damagefx_update(dt_float);
                if(weather_world_ready)
                        lightning_update(dt_float);
                 display();

                 /* F9: toggle the CPU frame profiler overlay. Lets a settings
                    change be A/B-ed without relaunching the client. */
                 {
                         static bool prof_key_down = false;
                         if(window_key_down(WINDOW_KEY_F9)) {
                                 if(!prof_key_down)
                                         prof_toggle();
                                 prof_key_down = true;
                         } else {
                                 prof_key_down = false;
                         }
                 }
 
                  static bool replay_save_key_pressed = false;
                    if (window_key_down(WINDOW_KEY_REPLAY_SAVE)) {
                            if (!replay_save_key_pressed) {
                                    if(recorder_save_replay()) {
                                            recorder_trigger_replay_flash();
                                    } else {
                                            recorder_trigger_error_flash();
                                    }
                                    replay_save_key_pressed = true;
                            }
                    } else {
                            replay_save_key_pressed = false;
                    }

 
                 recorder_capture_frame();

                 /* Screenshot readback. Sits between display() and
                    window_present(): the back buffer still holds the frame we
                    just drew, and the swap is what discards it. Still correct
                    with the key handled at the top of the frame - the request
                    latched there is served by this frame's readback. */
                 screenshot_capture();
 
#ifndef OPENGL_ES
                if(recorder_is_flashing()) {
                        glColor4f(0.0F, 1.0F, 0.0F, 0.5F);
                        glx_set_line_width(5.0F);
                        glx_draw_line_2d(0.0F, 0.0F, (float)settings.window_width, 0.0F);
                        glx_draw_line_2d((float)settings.window_width, 0.0F,
                                         (float)settings.window_width, (float)settings.window_height);
                        glx_draw_line_2d((float)settings.window_width, (float)settings.window_height,
                                         0.0F, (float)settings.window_height);
                        glx_draw_line_2d(0.0F, (float)settings.window_height, 0.0F, 0.0F);
                        glx_set_line_width(1.0F);
                }
                if(recorder_is_error_flashing()) {
                        glColor4f(1.0F, 0.3F, 0.0F, 0.5F);
                        glx_set_line_width(5.0F);
                        glx_draw_line_2d(0.0F, 0.0F, (float)settings.window_width, 0.0F);
                        glx_draw_line_2d((float)settings.window_width, 0.0F,
                                         (float)settings.window_width, (float)settings.window_height);
                        glx_draw_line_2d((float)settings.window_width, (float)settings.window_height,
                                         0.0F, (float)settings.window_height);
                        glx_draw_line_2d(0.0F, (float)settings.window_height, 0.0F, 0.0F);
                        glx_set_line_width(1.0F);
                }
 
                 if(recorder_is_recording_active()) {
                         float blink = sin(window_time() * 3.0F) * 0.5F + 0.5F;
                         if(blink > 0.0F) {
#ifndef OPENGL_CORE
                                 glDisable(GL_TEXTURE_2D);
#endif
                                 glEnable(GL_BLEND);
                                 glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                                 glColor4f(1.0F, 0.0F, 0.0F, 0.7F);
                                 glx_set_line_width(2.0F);
                                 float rx = (float)settings.window_width - 0.5F;
                                 float ry = (float)settings.window_height - 0.5F;
                                 glx_draw_line_2d(0.5F, 0.5F, rx, 0.5F);
                                 glx_draw_line_2d(rx, 0.5F, rx, ry);
                                 glx_draw_line_2d(rx, ry, 0.5F, ry);
                                 glx_draw_line_2d(0.5F, ry, 0.5F, 0.5F);
                                 glx_set_line_width(1.0F);
                                 glDisable(GL_BLEND);
#ifndef OPENGL_CORE
                                 glEnable(GL_TEXTURE_2D);
#endif
                         }
                 }
#endif
 
                 if(network_map_transfer_end) {
                         static float loading_screen_seen_time = 0.0F;
                         if(loading_screen_seen_time == 0.0F)
                                 loading_screen_seen_time = window_time();
                         if(window_time() - loading_screen_seen_time >= 0.5F) {
                                 network_map_transfer = 0;
                                 teamplay_apply_pending();
                                 network_map_transfer_end = 0;
                                 loading_screen_seen_time = 0.0F;
                                 /* The map is in; if the server negotiated Daytime and
                                    Weather it still owes us the Sky before the world may
                                    be drawn. */
                                 daytime_weather_world_entered();
                         }
                 }
                 prof_stage_begin(PROF_SOUND);
                 sound_update();
                 prof_stage_end(PROF_SOUND);

                 prof_stage_begin(PROF_NETWORK_OUT);
                 network_update();
                 prof_stage_end(PROF_NETWORK_OUT);

                 prof_stage_begin(PROF_SWAP);
                 window_present();
                 /* Opt-in: block until the driver has really finished the
                    frame. With vsync on, a driver may queue a frame or two
                    ahead, which hides more latency than the ordering above
                    fixes; it costs fps, so it is a setting (off by default). */
                 if(settings.present_finish)
                         glFinish();
                 prof_stage_end(PROF_SWAP);
                 rpc_update();

                 /* The sample ends here: this is the cost of producing and
                    presenting a frame, not how long we waited for one. That
                    wait is frame_pace_wait() at the top of the next
                    iteration, just before window_poll(). */
                 prof_frame_end();
                 fps = dt > 0.0 ? (int)fmin(1.0 / dt, (double)INT_MAX) : 0;

        }
}
