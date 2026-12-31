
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
#include <float.h>
#include <ctype.h>
#include <string.h>
#include <limits.h>
#include <math.h>

#include "log.h"
#include "window.h"
#include "file.h"
#include "ini.h"
#include "config.h"
#include "sound.h"
#include "model.h"
#include "camera.h"

/* Selected defaults matter for configs written before a setting existed:
   an absent key keeps the value here. */
struct RENDER_OPTIONS settings = {.sunlight_intensity = 100, .client_key_login = 1,
                                  .smoke_extension = 1,
                                  .killfeed_distance = 1, .iron_sight = 0,
                                  .ui_scale = 125, .hud_scale = 100,
                                  .ui_spacing = 4, .ui_padding = 5,
                                  .render_scale = 100, .muzzle_flash = 1, .enhanced_visuals = 1,
                                  .custom_crosshair = 0, .custom_crosshair_lines = 1,
                                  .custom_crosshair_color = 0,
                                  .custom_crosshair_color_r = 255, .custom_crosshair_color_g = 255,
                                  .custom_crosshair_color_b = 255, .custom_crosshair_alpha = 255,
                                  .custom_crosshair_gap = 4,
                                  .custom_crosshair_size_h = 5, .custom_crosshair_size_v = 5,
                                  .custom_crosshair_thickness = 1, .custom_crosshair_t_style = 0,
                                  .custom_crosshair_dot = 0,
                                  .custom_crosshair_dot_r = 255, .custom_crosshair_dot_g = 255,
                                  .custom_crosshair_dot_b = 255, .custom_crosshair_dot_alpha = 255,
                                  .custom_crosshair_dot_thickness = 1,
                                  .custom_crosshair_outline = 1,
                                  .custom_crosshair_outline_r = 0, .custom_crosshair_outline_g = 0,
                                  .custom_crosshair_outline_b = 0, .custom_crosshair_outline_alpha = 255,
                                  .custom_crosshair_outline_thickness = 1,
                                  .custom_crosshair_outline_rounded = 0,
                                  .custom_crosshair_dynamic = 1,
                                  .custom_crosshair_dynamic_splitdist = 7,
                                  .camera_shake = 1, .camera_shake_intensity = 100.0F,
                                  .free_aim_follow = 0, .free_aim_follow_speed = 1.0F}, settings_tmp;
/* Settings controls use window-manager points, not drawable pixels. */
int settings_windowed_width, settings_windowed_height;
struct list config_keys;
struct list config_macros;
struct list config_settings;

struct list config_file;

#ifdef USE_SDL
#define CONFIG_BACKEND "sdl"
#else
#define CONFIG_BACKEND "glfw"
#endif

/* Backend that wrote the config file currently being parsed.  Defaults to
   "glfw" because pre-backend-tag config files were all written by GLFW
   builds. */
static char config_file_backend[8] = "glfw";

/* Tracks, by index into config_keys, whether a control binding was read from a
   symbolic key name rather than a raw integer.  Name-resolved bindings already
   hold the current backend's key code, so the legacy integer migration pass
   below must leave them untouched.  Sized well above the number of registered
   keys; entries past the cap simply fall through to the (safe) integer path. */
#define CONFIG_KEYS_MAX 256
static unsigned char config_key_named[CONFIG_KEYS_MAX];

#ifdef USE_SDL
/* Map a raw GLFW key code (as found in a legacy config.ini written by a GLFW
   build) to the equivalent SDL keysym.  Only used when migrating a GLFW config
   into an SDL build.  Covers every key bound by default in config_reload();
   unknown codes are returned unchanged and reported by the caller. */
static int config_glfw_to_sdl(int code) {
        switch(code) {
                case 32:  return SDLK_SPACE;
                case 44:  return SDLK_COMMA;
                case 45:  return SDLK_MINUS;
                case 46:  return SDLK_PERIOD;
                case 47:  return SDLK_SLASH;
                case 49:  return SDLK_1;
                case 50:  return SDLK_2;
                case 51:  return SDLK_3;
                case 52:  return SDLK_4;
                case 61:  return SDLK_EQUALS;
                case 65:  return SDLK_a;
                case 66:  return SDLK_b;
                case 67:  return SDLK_c;
                case 68:  return SDLK_d;
                case 69:  return SDLK_e;
                case 70:  return SDLK_f;
                case 71:  return SDLK_g;
                case 72:  return SDLK_h;
                case 74:  return SDLK_j;
                case 77:  return SDLK_m;
                case 78:  return SDLK_n;
                case 80:  return SDLK_p;
                case 81:  return SDLK_q;
                case 82:  return SDLK_r;
                case 83:  return SDLK_s;
                case 84:  return SDLK_t;
                case 86:  return SDLK_v;
                case 87:  return SDLK_w;
                case 89:  return SDLK_y;
                case 90:  return SDLK_z;
                case 256: return SDLK_ESCAPE;
                case 257: return SDLK_RETURN;
                case 258: return SDLK_TAB;
                case 259: return SDLK_BACKSPACE;
                case 262: return SDLK_RIGHT;
                case 263: return SDLK_LEFT;
                case 264: return SDLK_DOWN;
                case 265: return SDLK_UP;
                case 290: return SDLK_F1;
                case 291: return SDLK_F2;
                case 292: return SDLK_F3;
                case 293: return SDLK_F4;
                case 294: return SDLK_F5;
                case 295: return SDLK_F6;
                case 298: return SDLK_F9;
                case 300: return SDLK_F11;
                case 301: return SDLK_F12;
                case 333: return SDLK_KP_MINUS;
                case 334: return SDLK_KP_PLUS;
                case 340: return SDLK_LSHIFT;
                case 341: return SDLK_LCTRL;
                default:  return code;
        }
}
#endif

/* Human-readable key names written to / read from config.ini, replacing the
   old raw integer key codes.  This is the single source of truth for both
   backends: each row pairs a token with its GLFW and SDL symbol suffix, and the
   macro below selects the column for whichever backend is being compiled (only
   that backend's headers are present, so only its column is ever referenced).
   Because the tokens match across backends, a config written on one backend is
   also understood by the other — moving config.ini between a GLFW machine and
   an SDL one "just works".  Format:  KEY(token, GLFW suffix, SDL suffix). */
#define CONFIG_KEY_NAMES(KEY)                                  \
        KEY("a", A, a) KEY("b", B, b) KEY("c", C, c) KEY("d", D, d) \
        KEY("e", E, e) KEY("f", F, f) KEY("g", G, g) KEY("h", H, h) \
        KEY("i", I, i) KEY("j", J, j) KEY("k", K, k) KEY("l", L, l) \
        KEY("m", M, m) KEY("n", N, n) KEY("o", O, o) KEY("p", P, p) \
        KEY("q", Q, q) KEY("r", R, r) KEY("s", S, s) KEY("t", T, t) \
        KEY("u", U, u) KEY("v", V, v) KEY("w", W, w) KEY("x", X, x) \
        KEY("y", Y, y) KEY("z", Z, z)                               \
        KEY("0", 0, 0) KEY("1", 1, 1) KEY("2", 2, 2) KEY("3", 3, 3) \
        KEY("4", 4, 4) KEY("5", 5, 5) KEY("6", 6, 6) KEY("7", 7, 7) \
        KEY("8", 8, 8) KEY("9", 9, 9)                               \
        KEY("f1", F1, F1)   KEY("f2", F2, F2)   KEY("f3", F3, F3)   \
        KEY("f4", F4, F4)   KEY("f5", F5, F5)   KEY("f6", F6, F6)   \
        KEY("f7", F7, F7)   KEY("f8", F8, F8)   KEY("f9", F9, F9)   \
        KEY("f10", F10, F10) KEY("f11", F11, F11) KEY("f12", F12, F12) \
        KEY("space", SPACE, SPACE)                                 \
        KEY("escape", ESCAPE, ESCAPE)                              \
        KEY("enter", ENTER, RETURN)                                \
        KEY("tab", TAB, TAB)                                       \
        KEY("backspace", BACKSPACE, BACKSPACE)                     \
        KEY("delete", DELETE, DELETE)                              \
        KEY("insert", INSERT, INSERT)                              \
        KEY("home", HOME, HOME) KEY("end", END, END)               \
        KEY("page_up", PAGE_UP, PAGEUP)                            \
        KEY("page_down", PAGE_DOWN, PAGEDOWN)                      \
        KEY("left", LEFT, LEFT)   KEY("right", RIGHT, RIGHT)       \
        KEY("up", UP, UP)         KEY("down", DOWN, DOWN)          \
        KEY("left_shift", LEFT_SHIFT, LSHIFT)                      \
        KEY("right_shift", RIGHT_SHIFT, RSHIFT)                    \
        KEY("left_control", LEFT_CONTROL, LCTRL)                   \
        KEY("right_control", RIGHT_CONTROL, RCTRL)                 \
        KEY("left_alt", LEFT_ALT, LALT)                            \
        KEY("right_alt", RIGHT_ALT, RALT)                          \
        KEY("left_super", LEFT_SUPER, LGUI)                        \
        KEY("right_super", RIGHT_SUPER, RGUI)                      \
        KEY("caps_lock", CAPS_LOCK, CAPSLOCK)                      \
        KEY("comma", COMMA, COMMA)                                 \
        KEY("period", PERIOD, PERIOD)                              \
        KEY("slash", SLASH, SLASH)                                 \
        KEY("minus", MINUS, MINUS)                                 \
        KEY("equals", EQUAL, EQUALS)                               \
        KEY("semicolon", SEMICOLON, SEMICOLON)                     \
        KEY("apostrophe", APOSTROPHE, QUOTE)                       \
        KEY("grave", GRAVE_ACCENT, BACKQUOTE)                      \
        KEY("left_bracket", LEFT_BRACKET, LEFTBRACKET)             \
        KEY("right_bracket", RIGHT_BRACKET, RIGHTBRACKET)          \
        KEY("backslash", BACKSLASH, BACKSLASH)                     \
        KEY("kp_0", KP_0, KP_0) KEY("kp_1", KP_1, KP_1)            \
        KEY("kp_2", KP_2, KP_2) KEY("kp_3", KP_3, KP_3)            \
        KEY("kp_4", KP_4, KP_4) KEY("kp_5", KP_5, KP_5)            \
        KEY("kp_6", KP_6, KP_6) KEY("kp_7", KP_7, KP_7)            \
        KEY("kp_8", KP_8, KP_8) KEY("kp_9", KP_9, KP_9)            \
        KEY("kp_add", KP_ADD, KP_PLUS)                             \
        KEY("kp_subtract", KP_SUBTRACT, KP_MINUS)                  \
        KEY("kp_multiply", KP_MULTIPLY, KP_MULTIPLY)               \
        KEY("kp_divide", KP_DIVIDE, KP_DIVIDE)                     \
        KEY("kp_enter", KP_ENTER, KP_ENTER)                        \
        KEY("kp_decimal", KP_DECIMAL, KP_PERIOD)

#ifdef USE_SDL
#define CONFIG_KEY_ROW(tok, g, s) { tok, SDLK_##s },
#else
#define CONFIG_KEY_ROW(tok, g, s) { tok, GLFW_KEY_##g },
#endif

static const struct {
        const char* name;
        int code;
} config_key_table[] = {
        CONFIG_KEY_NAMES(CONFIG_KEY_ROW)
};

#undef CONFIG_KEY_ROW

#define CONFIG_KEY_TABLE_LEN ((int)(sizeof(config_key_table) / sizeof(config_key_table[0])))

/* Symbolic key name (e.g. "w", "left_shift") -> current backend key code, or
   -1 if the token is not a known name.  Case-insensitive. */
static int config_keyname_to_code(const char* name) {
        for(int i = 0; i < CONFIG_KEY_TABLE_LEN; i++) {
                const char* a = config_key_table[i].name;
                const char* b = name;
                while(*a && *b && tolower((unsigned char)*a) == tolower((unsigned char)*b)) {
                        a++;
                        b++;
                }
                if(*a == 0 && *b == 0)
                        return config_key_table[i].code;
        }
        return -1;
}

/* Current backend key code -> canonical symbolic name, or NULL if the code has
   no name (the binding is then saved as a raw integer to avoid losing it). */
static const char* config_keyname_from_code(int code) {
        for(int i = 0; i < CONFIG_KEY_TABLE_LEN; i++)
                if(config_key_table[i].code == code)
                        return config_key_table[i].name;
        return NULL;
}

#define IMPORT_SETTING(key, ini, _value)        \
    if(!strcmp(name, #ini)) {                   \
        key = _value;                           \
        return 0;                               \
    }                                           \

#define IMPORT_SETTING_STR(key, ini)            \
    if(!strcmp(name, #ini)) {                   \
        strncpy(key, value, sizeof(key) - 1);   \
        key[sizeof(key) - 1] = 0;               \
        return 0;                               \
    }                                           \

static void config_sets(const char* section, const char* name, const char* value) {
        int name_only = -1;
        for(int k = 0; k < list_size(&config_file); k++) {
                struct config_file_entry* e = list_get(&config_file, k);
                /* Both fields have to match: matching on the name alone let a
                   hand-edited file update the wrong section's copy. The
                   name-only index is remembered as a fallback so a section
                   that was renamed still finds its old row. */
                if(strcmp(e->name, name) == 0 && strcmp(e->section, section) == 0) {
                        strncpy(e->value, value, sizeof(e->value) - 1);
                        e->value[sizeof(e->value) - 1] = 0;
                        return;
                }
                if(name_only < 0 && strcmp(e->name, name) == 0)
                        name_only = k;
        }

        if(name_only >= 0) {
                struct config_file_entry* e = list_get(&config_file, name_only);
                strncpy(e->value, value, sizeof(e->value) - 1);
                e->value[sizeof(e->value) - 1] = 0;
                return;
        }

        struct config_file_entry e;
        strncpy(e.section, section, sizeof(e.section) - 1);
        e.section[sizeof(e.section) - 1] = 0;
        strncpy(e.name, name, sizeof(e.name) - 1);
        e.name[sizeof(e.name) - 1] = 0;
        strncpy(e.value, value, sizeof(e.value) - 1);
        e.value[sizeof(e.value) - 1] = 0;
        list_add(&config_file, &e);
}

static void config_seti(const char* section, const char* name, int value) {
        char tmp[32];
        sprintf(tmp, "%i", value);
        config_sets(section, name, tmp);
}

static void config_setf(const char* section, const char* name, float value) {
        char tmp[32];
        sprintf(tmp, "%0.6f", value);
        config_sets(section, name, tmp);
}

void config_save() {
        kv6_rebuild_complete();

        config_sets("client", "name", settings.name);
        config_sets("client", "last_address", settings.last_address);
        config_sets("client", "towerdefense_dir", settings.towerdefense_dir);
        /* xres/yres mean "the size of the window when it is NOT fullscreen", so
           persist the windowed size rather than settings.window_width/height:
           those track the LIVE drawable, which is the monitor's resolution while
           fullscreen. Worse, this function runs from the settings menu *before*
           window_apply() has carried out a pending fullscreen transition (it is
           deferred to the next frame), which used to write the old, small windowed
           size together with windowed=0. On the next launch GLFW was then asked for
           a fullscreen window of that size - a real RandR mode switch that dropped
           the whole desktop to it, and under Wayland/XWayland could take the
           compositor session down with it. */
        int xres = settings.window_width;
        int yres = settings.window_height;
        window_windowed_size(&xres, &yres);
        config_seti("client", "xres", xres);
        config_seti("client", "yres", yres);
        config_seti("client", "windowed", !settings.fullscreen);
        config_seti("client", "bg_tile", settings.bg_tile);
        config_setf("client", "bg_tile_speed", settings.bg_tile_speed);
        config_seti("client", "ui_accent_r", settings.ui_accent_r);
        config_seti("client", "ui_accent_g", settings.ui_accent_g);
        config_seti("client", "ui_accent_b", settings.ui_accent_b);
        config_seti("client", "ui_rgb", settings.ui_rgb);
        config_setf("client", "ui_rgb_speed", settings.ui_rgb_speed);
        config_seti("client", "lighten_colors", settings.lighten_colors);
        config_seti("client", "show_names_in_spec", settings.show_names_in_spec);
        config_seti("client", "esp_in_spec", settings.esp_in_spec);
        config_seti("client", "hud_shadows", settings.hud_shadows);
        config_seti("client", "healthbar", settings.healthbar);
        config_seti("client", "ammo_crosshair", settings.ammo_crosshair);
        config_seti("client", "free_aim", settings.free_aim);
        config_setf("client", "free_aim_deadzone_h", settings.free_aim_deadzone_h);
        config_setf("client", "free_aim_deadzone_v", settings.free_aim_deadzone_v);
        config_seti("client", "free_aim_follow", settings.free_aim_follow);
        config_setf("client", "free_aim_follow_speed", settings.free_aim_follow_speed);
        config_seti("client", "multisamples", settings.multisamples);
        config_seti("client", "render_scale", settings.render_scale);
        config_seti("client", "greedy_meshing", settings.greedy_meshing);
        config_seti("client", "vsync", settings.vsync);
        config_setf("client", "mouse_sensitivity", settings.mouse_sensitivity);
        config_seti("client", "show_news", settings.show_news);
        config_seti("client", "ui_reduced_motion", settings.ui_reduced_motion);
        config_seti("client", "vol", settings.volume);
        config_seti("client", "show_fps", settings.show_fps);
        config_seti("client", "voxlap_models", settings.voxlap_models);
        config_seti("client", "force_displaylist", settings.force_displaylist);
        config_seti("client", "inverty", settings.invert_y);
        config_seti("client", "smooth_fog", settings.smooth_fog);
        config_seti("client", "water_shader", settings.water_shader);
        config_seti("client", "ambient_occlusion", settings.ambient_occlusion);
        config_seti("client", "shadow_quality", settings.shadow_quality);
        config_setf("client", "shadow_intensity", settings.shadow_intensity);
        config_seti("client", "sunlight_intensity", settings.sunlight_intensity);
        config_seti("client", "sky_gradient", settings.sky_gradient);
        config_setf("client", "sky_gradient_intensity", settings.sky_gradient_intensity);
        config_seti("client", "sky_clouds", settings.sky_clouds);
        config_setf("client", "sky_cloud_coverage", settings.sky_cloud_coverage);
        config_seti("client", "water_waves", settings.water_waves);
        config_setf("client", "water_wave_intensity", settings.water_wave_intensity);
        config_setf("client", "water_wave_speed", settings.water_wave_speed);
        config_seti("client", "water_wave_mode", settings.water_wave_mode);
        config_seti("client", "water_wave_tile_size", settings.water_wave_tile_size);
        config_setf("client", "camera_fov", settings.camera_fov);
        config_seti("client", "hold_down_sights", settings.hold_down_sights);
        config_setf("client", "chat_shadow", settings.chat_shadow);
        config_seti("client", "chat_flip_on_open", settings.chat_flip_on_open);
        config_seti("client", "show_player_arms", settings.player_arms);
        config_seti("client", "camera_movement", settings.camera_movement);
        config_seti("client", "chat_spacing", settings.chat_spacing);
        config_sets("client", "chat_mention_words", settings.chat_mention_words);
        config_seti("client", "chat_mention_r", settings.chat_mention_r);
        config_seti("client", "chat_mention_g", settings.chat_mention_g);
        config_seti("client", "chat_mention_b", settings.chat_mention_b);
        config_setf("client", "spectator_speed", settings.spectator_speed);
        config_setf("client", "spectator_acceleration", settings.spectator_acceleration);
        config_setf("client", "spectator_fog_distance", settings.spectator_fog_distance);
        config_seti("client", "iron_sight_opt_in", settings.iron_sight);
        config_seti("client", "hide_weapon_model_during_ads", settings.hide_weapon_model_during_ads);
        config_seti("client", "disable_raw_input", settings.disable_raw_input);
        config_seti("client", "ui_spacing", settings.ui_spacing);
        config_seti("client", "ui_padding", settings.ui_padding);
        config_seti("client", "ui_scale", settings.ui_scale);
        config_seti("client", "hud_scale", settings.hud_scale);
        config_seti("client", "custom_crosshair", settings.custom_crosshair);
        config_seti("client", "custom_crosshair_lines", settings.custom_crosshair_lines);
        config_seti("client", "custom_crosshair_color", settings.custom_crosshair_color);
        config_seti("client", "custom_crosshair_color_r", settings.custom_crosshair_color_r);
        config_seti("client", "custom_crosshair_color_g", settings.custom_crosshair_color_g);
        config_seti("client", "custom_crosshair_color_b", settings.custom_crosshair_color_b);
        config_seti("client", "custom_crosshair_alpha", settings.custom_crosshair_alpha);
        config_seti("client", "custom_crosshair_gap", settings.custom_crosshair_gap);
        config_seti("client", "custom_crosshair_size_h", settings.custom_crosshair_size_h);
        config_seti("client", "custom_crosshair_size_v", settings.custom_crosshair_size_v);
        config_seti("client", "custom_crosshair_thickness", settings.custom_crosshair_thickness);
        config_seti("client", "custom_crosshair_t_style", settings.custom_crosshair_t_style);
        config_seti("client", "custom_crosshair_dot", settings.custom_crosshair_dot);
        config_seti("client", "custom_crosshair_dot_r", settings.custom_crosshair_dot_r);
        config_seti("client", "custom_crosshair_dot_g", settings.custom_crosshair_dot_g);
        config_seti("client", "custom_crosshair_dot_b", settings.custom_crosshair_dot_b);
        config_seti("client", "custom_crosshair_dot_alpha", settings.custom_crosshair_dot_alpha);
        config_seti("client", "custom_crosshair_dot_thickness", settings.custom_crosshair_dot_thickness);
        config_seti("client", "custom_crosshair_outline", settings.custom_crosshair_outline);
        config_seti("client", "custom_crosshair_outline_r", settings.custom_crosshair_outline_r);
        config_seti("client", "custom_crosshair_outline_g", settings.custom_crosshair_outline_g);
        config_seti("client", "custom_crosshair_outline_b", settings.custom_crosshair_outline_b);
        config_seti("client", "custom_crosshair_outline_alpha", settings.custom_crosshair_outline_alpha);
        config_seti("client", "custom_crosshair_outline_thickness", settings.custom_crosshair_outline_thickness);
        config_seti("client", "custom_crosshair_outline_rounded", settings.custom_crosshair_outline_rounded);
        config_seti("client", "custom_crosshair_dynamic", settings.custom_crosshair_dynamic);
        config_seti("client", "custom_crosshair_dynamic_splitdist", settings.custom_crosshair_dynamic_splitdist);
        config_setf("client", "ao_multiplier", settings.ao_multiplier);
        config_setf("client", "exposure", settings.exposure);
        config_setf("client", "saturation", settings.saturation);
        config_setf("client", "contrast", settings.contrast);
        config_setf("client", "vignette", settings.vignette);
        config_seti("client", "lens_flare", settings.lens_flare);
        config_seti("client", "object_outlines", settings.object_outlines);
        config_setf("client", "object_outline_thickness", settings.object_outline_thickness);
        config_seti("client", "chromatic_aberration", settings.chromatic_aberration);
        config_setf("client", "chromatic_aberration_strength", settings.chromatic_aberration_strength);
        config_seti("client", "color_correction", settings.color_correction);
        config_seti("client", "enhanced_visuals", settings.enhanced_visuals);
        config_seti("client", "dynamic_lights", settings.dynamic_lights);
        config_seti("client", "all_player_flashlights", settings.all_player_flashlights);
        config_seti("client", "flash_lights", settings.flash_lights);
        config_seti("client", "tracer_lights", settings.tracer_lights);
        config_setf("client", "dynamic_light_intensity", settings.dynamic_light_intensity);
        config_seti("client", "show_live_player_count", settings.show_live_player_count);
        config_seti("client", "ads_zoom_animation", settings.ads_zoom_animation);
        config_seti("client", "muzzle_flash", settings.muzzle_flash);
        config_seti("client", "auto_demo_recording", settings.auto_demo_recording);
        config_seti("client", "blood_marks", settings.blood_marks);
        config_seti("client", "damage_numbers", settings.damage_numbers);
        config_seti("client", "boss_xray", settings.boss_xray);
        config_seti("client", "client_key_login", settings.client_key_login);
        config_seti("client", "smoke_extension", settings.smoke_extension);
        config_seti("client", "killfeed_distance", settings.killfeed_distance);
        config_seti("client", "damage_feedback", settings.damage_feedback);
        config_seti("client", "player_stats", settings.player_stats);
        config_seti("client", "player_technical_stats", settings.player_technical_stats);
        config_seti("client", "rain", settings.rain);
        config_seti("client", "snow", settings.snow);
        config_seti("client", "snow_storm", settings.snow_storm);
        config_seti("client", "dust_storm", settings.dust_storm);
        config_seti("client", "rain_snow_3d", settings.rain_snow_3d);
        config_seti("client", "particle_animations", settings.particle_animations);
        config_setf("client", "rifle_ads_fov", settings.rifle_ads_fov);
        config_setf("client", "shotgun_ads_fov", settings.shotgun_ads_fov);
        config_setf("client", "smg_ads_fov", settings.smg_ads_fov);
        config_seti("client", "disable_corpse_despawn", settings.disable_corpse_despawn);
        config_seti("client", "disable_dynamic_fov", settings.disable_dynamic_fov);
        config_seti("client", "net_smooth_corrections", settings.net_smooth_corrections);
        config_seti("client", "net_fast_position", settings.net_fast_position);
        config_seti("client", "net_early_opt", settings.net_early_opt);
        config_seti("client", "net_unsequenced_orient", settings.net_unsequenced_orient);
        config_seti("client", "render_interpolation", settings.render_interpolation);
        config_seti("client", "precise_pacing", settings.precise_pacing);
        config_seti("client", "present_finish", settings.present_finish);
        config_seti("client", "raw_aim", settings.raw_aim);
        config_seti("client", "crouch_instant", settings.crouch_instant);
        config_seti("client", "view_bob", settings.view_bob);
        config_setf("client", "view_bob_intensity", settings.view_bob_intensity);
        config_seti("client", "land_dip", settings.land_dip);
        config_seti("client", "camera_shake", settings.camera_shake);
        config_setf("client", "camera_shake_intensity", settings.camera_shake_intensity);
        config_seti("client", "textured_blocks", settings.textured_blocks);
        config_seti("client", "skin_spade", settings.skin_spade);
        config_seti("client", "skin_grenade", settings.skin_grenade);
        config_seti("client", "skin_rifle", settings.skin_rifle);
        config_seti("client", "skin_smg", settings.skin_smg);
        config_seti("client", "skin_shotgun", settings.skin_shotgun);
        config_seti("client", "skin_player", settings.skin_player);
        config_seti("client", "skin_intel", settings.skin_intel);
        config_seti("client", "skin_tent", settings.skin_tent);
        config_seti("client", "debug_log", settings.debug_log);
        config_seti("client", "discord_rpc", settings.discord_rpc);
        config_seti("client", "recording_fps", settings.recording_fps);
        config_seti("client", "recording_bitrate", settings.recording_bitrate_kbps);
        config_seti("client", "replay_enabled", settings.replay_enabled);
        config_seti("client", "replay_duration", settings.replay_duration);
        config_seti("client", "replay_save_hotkey", settings.replay_save_hotkey);
        config_sets("client", "audio_monitor_source", settings.audio_monitor_source);
        config_sets("client", "ui_language", settings.ui_language);

        config_sets("meta", "backend", CONFIG_BACKEND);

        for(int k = 0; k < list_size(&config_macros); k++) {
                struct config_macro* m = list_get(&config_macros, k);
                char buf[64];
                snprintf(buf, sizeof(buf), "macro_%d_key", k);
                const char* kn = config_keyname_from_code(m->key);
                if(kn)
                        config_sets("macros", buf, kn);
                else
                        config_seti("macros", buf, m->key);
                snprintf(buf, sizeof(buf), "macro_%d_text", k);
                config_sets("macros", buf, m->text);
        }

        for(int k = 0; k < list_size(&config_keys); k++) {
                struct config_key_pair* e = list_get(&config_keys, k);
                if(strlen(e->name) > 0) {
                        const char* kn = config_keyname_from_code(e->def);
                        if(kn)
                                config_sets("controls", e->name, kn);
                        else
                                config_seti("controls", e->name, e->def); /* exotic key: keep raw code */
                }
        }

        void* f = file_open("config.ini", "w");
        if(f) {
                char last_section[32] = {0};
                for(int k = 0; k < list_size(&config_file); k++) {
                        struct config_file_entry* e = list_get(&config_file, k);
                        /* Drop obsolete client settings when rewriting existing configs. */
                        if(strcmp(e->section, "client") == 0
                           && (!strcmp(e->name, "height_fog_density")
                               || !strcmp(e->name, "height_fog_top")
                               || !strcmp(e->name, "filmic_tonemapping")
                               || !strcmp(e->name, "hdr_rendering")
                               || !strcmp(e->name, "bloom")
                               || !strcmp(e->name, "bloom_strength")
                               || !strcmp(e->name, "bloom_threshold")
                               || !strcmp(e->name, "voxel_reflectivity")
                               || !strcmp(e->name, "flashlight_beams")
                               || !strcmp(e->name, "sky_cloud_speed")
                               || !strcmp(e->name, "volumetric_fog")
                               || !strcmp(e->name, "volumetric_fog_quality")
                               || !strcmp(e->name, "volumetric_fog_density")
                               || !strcmp(e->name, "volumetric_fog_top")))
                                continue;
                        if(strcmp(e->section, last_section) != 0) {
                                file_printf(f, "\r\n[%s]\r\n", e->section);
                                strcpy(last_section, e->section);
                        }
                        file_printf(f, "%s", e->name);
                        for(int l = 0; l < 31 - strlen(e->name); l++)
                                file_printf(f, " ");
                        file_printf(f, "= %s\r\n", e->value);
                }
                file_close(f);
        }
}

static int config_read_key(void* user, const char* section, const char* name, const char* value) {
        if(!strcmp(section, "client")) {
                IMPORT_SETTING_STR(settings.name, name);
                IMPORT_SETTING(settings.window_width, xres, atoi(value));
                IMPORT_SETTING(settings.window_height, yres, atoi(value));
                IMPORT_SETTING(settings.fullscreen, windowed, !atoi(value));
                IMPORT_SETTING(settings.multisamples, multisamples, atoi(value));
                IMPORT_SETTING(settings.render_scale, render_scale, max(50, min(100, atoi(value))));
                IMPORT_SETTING(settings.greedy_meshing, greedy_meshing, atoi(value));
                IMPORT_SETTING(settings.vsync, vsync, atoi(value));
                IMPORT_SETTING(settings.mouse_sensitivity, mouse_sensitivity, atof(value));
                /* Migrate configs written while the default was the raw 0.002F
                   constant; such values are meaningless for the `setting / 5`
                   formula and would freeze the camera. */
                if(settings.mouse_sensitivity > 0.0F && settings.mouse_sensitivity < 0.01F)
                        settings.mouse_sensitivity = 5.0F;
                IMPORT_SETTING(settings.show_news, show_news, atoi(value));
                IMPORT_SETTING(settings.ui_reduced_motion, ui_reduced_motion, atoi(value) != 0);
                if(!strcmp(name, "vol")) { settings.volume = max(min(atoi(value), 10), 0); sound_volume(settings.volume / 10.0F); }
                IMPORT_SETTING(settings.show_fps, show_fps, atoi(value));
                IMPORT_SETTING(settings.voxlap_models, voxlap_models, atoi(value));
                IMPORT_SETTING(settings.force_displaylist, force_displaylist, atoi(value));
                IMPORT_SETTING(settings.invert_y, inverty, atoi(value));
                IMPORT_SETTING(settings.smooth_fog, smooth_fog, atoi(value));
                IMPORT_SETTING(settings.water_shader, water_shader, atoi(value));
                IMPORT_SETTING(settings.ambient_occlusion, ambient_occlusion, atoi(value));
                IMPORT_SETTING(settings.camera_fov, camera_fov, fmax(fmin(atof(value), CAMERA_MAX_FOV), CAMERA_DEFAULT_FOV));
                IMPORT_SETTING(settings.hold_down_sights, hold_down_sights, atoi(value));
                IMPORT_SETTING(settings.chat_shadow, chat_shadow, fmax(0, fmin(1.f, atof(value))));
                IMPORT_SETTING(settings.chat_flip_on_open, chat_flip_on_open, atoi(value));
                IMPORT_SETTING(settings.player_arms, show_player_arms, atoi(value));
IMPORT_SETTING(settings.camera_movement, camera_movement, atoi(value));
                IMPORT_SETTING(settings.chat_spacing, chat_spacing, atoi(value));
                IMPORT_SETTING_STR(settings.chat_mention_words, chat_mention_words);
                IMPORT_SETTING(settings.chat_mention_r, chat_mention_r, max(0, min(255, atoi(value))));
                IMPORT_SETTING(settings.chat_mention_g, chat_mention_g, max(0, min(255, atoi(value))));
                IMPORT_SETTING(settings.chat_mention_b, chat_mention_b, max(0, min(255, atoi(value))));
                IMPORT_SETTING_STR(settings.last_address, last_address);
                IMPORT_SETTING_STR(settings.towerdefense_dir, towerdefense_dir);
                IMPORT_SETTING(settings.bg_tile, bg_tile, atoi(value));
                IMPORT_SETTING(settings.show_names_in_spec, show_names_in_spec, atoi(value));
                IMPORT_SETTING(settings.esp_in_spec, esp_in_spec, atoi(value));
                IMPORT_SETTING(settings.bg_tile_speed, bg_tile_speed, fmax(0.0F, atof(value)));
                IMPORT_SETTING(settings.ui_accent_r, ui_accent_r, max(0, min(255, atoi(value))));
                IMPORT_SETTING(settings.ui_accent_g, ui_accent_g, max(0, min(255, atoi(value))));
                IMPORT_SETTING(settings.ui_accent_b, ui_accent_b, max(0, min(255, atoi(value))));
                IMPORT_SETTING(settings.ui_rgb, ui_rgb, atoi(value) ? 1 : 0);
                IMPORT_SETTING(settings.ui_rgb_speed, ui_rgb_speed, fmaxf(1.0F, fminf(10.0F, atof(value))));
                IMPORT_SETTING(settings.lighten_colors, lighten_colors, max(0, min(255, atoi(value))));
                IMPORT_SETTING(settings.hud_shadows, hud_shadows, atoi(value));
                IMPORT_SETTING(settings.healthbar, healthbar, atoi(value) ? 1 : 0);
                IMPORT_SETTING(settings.ammo_crosshair, ammo_crosshair, atoi(value) ? 1 : 0);
                IMPORT_SETTING(settings.free_aim, free_aim, atoi(value) ? 1 : 0);
                IMPORT_SETTING(settings.free_aim_deadzone_h, free_aim_deadzone_h, fmaxf(0.0F, fminf(45.0F, atof(value))));
                IMPORT_SETTING(settings.free_aim_deadzone_v, free_aim_deadzone_v, fmaxf(0.0F, fminf(45.0F, atof(value))));
                IMPORT_SETTING(settings.free_aim_follow, free_aim_follow, atoi(value) ? 1 : 0);
                IMPORT_SETTING(settings.free_aim_follow_speed, free_aim_follow_speed,
                               fmaxf(0.0F, fminf(4.0F, atof(value))));
                IMPORT_SETTING(settings.spectator_speed, spectator_speed, max(0.1F, min(4.F, atof(value))));
                IMPORT_SETTING(settings.spectator_acceleration, spectator_acceleration, max(10.0F, min(200.0F, atof(value))));
                IMPORT_SETTING(settings.spectator_fog_distance, spectator_fog_distance, max(5.f, min(512.f, atof(value))));
                /* Old builds automatically saved iron_sight=1 even if the
                   user never enabled it. Only honor opt-ins saved from now on. */
                IMPORT_SETTING(settings.iron_sight, iron_sight_opt_in, atoi(value) != 0);
                IMPORT_SETTING(settings.hide_weapon_model_during_ads, hide_weapon_model_during_ads, atoi(value) != 0);
                IMPORT_SETTING(settings.disable_raw_input, disable_raw_input, atoi(value));
                IMPORT_SETTING(settings.ui_spacing, ui_spacing, atoi(value));
                IMPORT_SETTING(settings.ui_padding, ui_padding, atoi(value));
                IMPORT_SETTING(settings.ui_scale, ui_scale, max(100, min(200, atoi(value))));
                IMPORT_SETTING(settings.hud_scale, hud_scale, max(50, min(200, atoi(value))));
                IMPORT_SETTING(settings.custom_crosshair, custom_crosshair, atoi(value) ? 1 : 0);
                IMPORT_SETTING(settings.custom_crosshair_lines, custom_crosshair_lines, atoi(value) ? 1 : 0);
                IMPORT_SETTING(settings.custom_crosshair_color, custom_crosshair_color, max(0, min(6, atoi(value))));
                IMPORT_SETTING(settings.custom_crosshair_color_r, custom_crosshair_color_r, max(0, min(255, atoi(value))));
                IMPORT_SETTING(settings.custom_crosshair_color_g, custom_crosshair_color_g, max(0, min(255, atoi(value))));
                IMPORT_SETTING(settings.custom_crosshair_color_b, custom_crosshair_color_b, max(0, min(255, atoi(value))));
                IMPORT_SETTING(settings.custom_crosshair_alpha, custom_crosshair_alpha, max(0, min(255, atoi(value))));
                IMPORT_SETTING(settings.custom_crosshair_gap, custom_crosshair_gap, max(-10, min(10, atoi(value))));
                IMPORT_SETTING(settings.custom_crosshair_size_h, custom_crosshair_size_h, max(1, min(10, atoi(value))));
                IMPORT_SETTING(settings.custom_crosshair_size_v, custom_crosshair_size_v, max(1, min(10, atoi(value))));
                IMPORT_SETTING(settings.custom_crosshair_thickness, custom_crosshair_thickness, max(1, min(4, atoi(value))));
                IMPORT_SETTING(settings.custom_crosshair_t_style, custom_crosshair_t_style, atoi(value) ? 1 : 0);
                IMPORT_SETTING(settings.custom_crosshair_dot, custom_crosshair_dot, atoi(value) ? 1 : 0);
                IMPORT_SETTING(settings.custom_crosshair_dot_r, custom_crosshair_dot_r, max(0, min(255, atoi(value))));
                IMPORT_SETTING(settings.custom_crosshair_dot_g, custom_crosshair_dot_g, max(0, min(255, atoi(value))));
                IMPORT_SETTING(settings.custom_crosshair_dot_b, custom_crosshair_dot_b, max(0, min(255, atoi(value))));
                IMPORT_SETTING(settings.custom_crosshair_dot_alpha, custom_crosshair_dot_alpha, max(0, min(255, atoi(value))));
                IMPORT_SETTING(settings.custom_crosshair_dot_thickness, custom_crosshair_dot_thickness, max(1, min(4, atoi(value))));
                IMPORT_SETTING(settings.custom_crosshair_outline, custom_crosshair_outline, atoi(value) ? 1 : 0);
                IMPORT_SETTING(settings.custom_crosshair_outline_r, custom_crosshair_outline_r, max(0, min(255, atoi(value))));
                IMPORT_SETTING(settings.custom_crosshair_outline_g, custom_crosshair_outline_g, max(0, min(255, atoi(value))));
                IMPORT_SETTING(settings.custom_crosshair_outline_b, custom_crosshair_outline_b, max(0, min(255, atoi(value))));
                IMPORT_SETTING(settings.custom_crosshair_outline_alpha, custom_crosshair_outline_alpha, max(0, min(255, atoi(value))));
                IMPORT_SETTING(settings.custom_crosshair_outline_thickness, custom_crosshair_outline_thickness, max(1, min(4, atoi(value))));
                IMPORT_SETTING(settings.custom_crosshair_outline_rounded, custom_crosshair_outline_rounded, atoi(value) ? 1 : 0);
                IMPORT_SETTING(settings.custom_crosshair_dynamic, custom_crosshair_dynamic, atoi(value) ? 1 : 0);
                IMPORT_SETTING(settings.custom_crosshair_dynamic_splitdist, custom_crosshair_dynamic_splitdist, max(1, min(20, atoi(value))));
                IMPORT_SETTING(settings.ao_multiplier, ao_multiplier, fmaxf(0.0F, fminf(5.0F, atof(value))));
                IMPORT_SETTING(settings.shadow_quality, shadow_quality, atoi(value));
                IMPORT_SETTING(settings.shadow_intensity, shadow_intensity, fmaxf(0.0F, fminf(1.0F, atof(value))));
                IMPORT_SETTING(settings.sunlight_intensity, sunlight_intensity, max(0, min(100, atoi(value))));
                IMPORT_SETTING(settings.sky_gradient, sky_gradient, atoi(value));
                IMPORT_SETTING(settings.sky_gradient_intensity, sky_gradient_intensity, fmaxf(0.0F, fminf(1.0F, atof(value))));
                IMPORT_SETTING(settings.sky_clouds, sky_clouds, atoi(value) ? 1 : 0);
                IMPORT_SETTING(settings.sky_cloud_coverage, sky_cloud_coverage, fmaxf(0.0F, fminf(1.0F, atof(value))));
                IMPORT_SETTING(settings.water_waves, water_waves, atoi(value));
                IMPORT_SETTING(settings.water_wave_intensity, water_wave_intensity,
                               fmaxf(1.0F, fminf(5.0F, atof(value))));
                IMPORT_SETTING(settings.water_wave_speed, water_wave_speed,
                               fmaxf(0.0F, fminf(5.0F, atof(value))));
                IMPORT_SETTING(settings.water_wave_mode, water_wave_mode, atoi(value));
                IMPORT_SETTING(settings.water_wave_tile_size, water_wave_tile_size, atoi(value));
                IMPORT_SETTING(settings.exposure, exposure, fmaxf(-100.0F, fminf(100.0F, atof(value))));
                IMPORT_SETTING(settings.saturation, saturation, fmaxf(-100.0F, fminf(100.0F, atof(value))));
                IMPORT_SETTING(settings.contrast, contrast, fmaxf(-100.0F, fminf(100.0F, atof(value))));
                IMPORT_SETTING(settings.vignette, vignette, fmaxf(0.0F, fminf(100.0F, atof(value))));
                IMPORT_SETTING(settings.lens_flare, lens_flare, atoi(value));
                IMPORT_SETTING(settings.object_outlines, object_outlines, atoi(value));
                IMPORT_SETTING(settings.object_outline_thickness, object_outline_thickness,
                               fmaxf(0.5F, fminf(8.0F, atof(value))));
                IMPORT_SETTING(settings.chromatic_aberration, chromatic_aberration, atoi(value));
                IMPORT_SETTING(settings.chromatic_aberration_strength, chromatic_aberration_strength,
                               fmaxf(0.0F, fminf(10.0F, atof(value))));
                IMPORT_SETTING(settings.color_correction, color_correction, atoi(value) ? 1 : 0);
                IMPORT_SETTING(settings.enhanced_visuals, enhanced_visuals, atoi(value) ? 1 : 0);
                IMPORT_SETTING(settings.dynamic_lights, dynamic_lights, atoi(value) ? 1 : 0);
                IMPORT_SETTING(settings.all_player_flashlights, all_player_flashlights, atoi(value) ? 1 : 0);
                IMPORT_SETTING(settings.flash_lights, flash_lights, atoi(value) ? 1 : 0);
                IMPORT_SETTING(settings.tracer_lights, tracer_lights, atoi(value) ? 1 : 0);
                IMPORT_SETTING(settings.dynamic_light_intensity, dynamic_light_intensity,
                               fmaxf(1.0F, fminf(10.0F, atof(value))));
                IMPORT_SETTING(settings.show_live_player_count, show_live_player_count, atoi(value));
                IMPORT_SETTING(settings.ads_zoom_animation, ads_zoom_animation, atoi(value));
                IMPORT_SETTING(settings.muzzle_flash, muzzle_flash, atoi(value) ? 1 : 0);
                IMPORT_SETTING(settings.auto_demo_recording, auto_demo_recording, atoi(value));
                IMPORT_SETTING(settings.blood_marks, blood_marks, atoi(value));
                IMPORT_SETTING(settings.damage_numbers, damage_numbers, atoi(value));
                IMPORT_SETTING(settings.boss_xray, boss_xray, atoi(value) ? 1 : 0);
                IMPORT_SETTING(settings.client_key_login, client_key_login, atoi(value) ? 1 : 0);
                IMPORT_SETTING(settings.smoke_extension, smoke_extension, atoi(value) ? 1 : 0);
                IMPORT_SETTING(settings.killfeed_distance, killfeed_distance, atoi(value) ? 1 : 0);
                IMPORT_SETTING(settings.damage_feedback, damage_feedback, atoi(value));
                IMPORT_SETTING(settings.player_stats, player_stats, atoi(value));
                IMPORT_SETTING(settings.player_technical_stats, player_technical_stats, atoi(value));
                IMPORT_SETTING(settings.rain, rain, atoi(value));
                IMPORT_SETTING(settings.snow, snow, atoi(value));
                IMPORT_SETTING(settings.snow_storm, snow_storm, atoi(value) ? 1 : 0);
                IMPORT_SETTING(settings.dust_storm, dust_storm, atoi(value) ? 1 : 0);
                IMPORT_SETTING(settings.rain_snow_3d, rain_snow_3d, atoi(value));
                IMPORT_SETTING(settings.particle_animations, particle_animations, atoi(value));
                IMPORT_SETTING(settings.rifle_ads_fov, rifle_ads_fov, fmaxf(5.0F, fminf(atof(value), CAMERA_DEFAULT_FOV)));
                IMPORT_SETTING(settings.shotgun_ads_fov, shotgun_ads_fov, fmaxf(5.0F, fminf(atof(value), CAMERA_DEFAULT_FOV)));
                IMPORT_SETTING(settings.smg_ads_fov, smg_ads_fov, fmaxf(5.0F, fminf(atof(value), CAMERA_DEFAULT_FOV)));
                IMPORT_SETTING(settings.disable_corpse_despawn, disable_corpse_despawn, atoi(value));
                IMPORT_SETTING(settings.disable_dynamic_fov, disable_dynamic_fov, atoi(value));
                IMPORT_SETTING(settings.net_smooth_corrections, net_smooth_corrections, atoi(value));
                IMPORT_SETTING(settings.net_fast_position, net_fast_position, atoi(value));
                IMPORT_SETTING(settings.net_early_opt, net_early_opt, atoi(value));
                IMPORT_SETTING(settings.net_unsequenced_orient, net_unsequenced_orient, atoi(value));
                IMPORT_SETTING(settings.render_interpolation, render_interpolation, atoi(value));
                IMPORT_SETTING(settings.precise_pacing, precise_pacing, atoi(value));
                IMPORT_SETTING(settings.present_finish, present_finish, atoi(value));
                IMPORT_SETTING(settings.raw_aim, raw_aim, atoi(value));
                IMPORT_SETTING(settings.crouch_instant, crouch_instant, atoi(value));
				IMPORT_SETTING(settings.view_bob, view_bob, atoi(value));
                IMPORT_SETTING(settings.view_bob_intensity, view_bob_intensity, fmaxf(0.0F, fminf(10.0F, atof(value))));
                IMPORT_SETTING(settings.land_dip, land_dip, atoi(value));
                IMPORT_SETTING(settings.camera_shake, camera_shake, atoi(value));
                IMPORT_SETTING(settings.camera_shake_intensity, camera_shake_intensity,
                               fmaxf(0.0F, fminf(200.0F, atof(value))));
                IMPORT_SETTING(settings.textured_blocks, textured_blocks, atoi(value));
                IMPORT_SETTING(settings.skin_spade, skin_spade, max(0, atoi(value)));
                IMPORT_SETTING(settings.skin_grenade, skin_grenade, max(0, atoi(value)));
                IMPORT_SETTING(settings.skin_rifle, skin_rifle, max(0, atoi(value)));
                IMPORT_SETTING(settings.skin_smg, skin_smg, max(0, atoi(value)));
                IMPORT_SETTING(settings.skin_shotgun, skin_shotgun, max(0, atoi(value)));
                IMPORT_SETTING(settings.skin_player, skin_player, max(0, atoi(value)));
                IMPORT_SETTING(settings.skin_intel, skin_intel, max(0, atoi(value)));
                IMPORT_SETTING(settings.skin_tent, skin_tent, max(0, atoi(value)));
                IMPORT_SETTING(settings.debug_log, debug_log, atoi(value));
                IMPORT_SETTING(settings.discord_rpc, discord_rpc, atoi(value));
                IMPORT_SETTING(settings.recording_fps, recording_fps, atoi(value));
                IMPORT_SETTING(settings.recording_bitrate_kbps, recording_bitrate, atoi(value));
                IMPORT_SETTING(settings.replay_enabled, replay_enabled, atoi(value));
                IMPORT_SETTING(settings.replay_duration, replay_duration, atoi(value));
                IMPORT_SETTING(settings.replay_save_hotkey, replay_save_hotkey, atoi(value));
                IMPORT_SETTING_STR(settings.audio_monitor_source, audio_monitor_source);
                IMPORT_SETTING_STR(settings.ui_language, ui_language);
        }
        if(!strcmp(section, "meta")) {
                if(!strcmp(name, "backend")) {
                        strncpy(config_file_backend, value, sizeof(config_file_backend) - 1);
                        config_file_backend[sizeof(config_file_backend) - 1] = 0;
                }
        }
        if(!strcmp(section, "macros")) {
                int idx;
                char type;
                if(sscanf(name, "macro_%d_%c", &idx, &type) == 2) {
                        /* A planted macro_<n>_key line would otherwise grow
                           the list to n entries before the window opens. */
                        if(idx < 0 || idx > CONFIG_MACROS_MAX)
                                return 0;
                        while(list_size(&config_macros) <= idx && list_size(&config_macros) < CONFIG_MACROS_MAX)
                                list_add(&config_macros, &(struct config_macro){0});
                        if(idx >= list_size(&config_macros))
                                return 0;
                        struct config_macro* m = list_get(&config_macros, idx);
                        if(type == 'k') {
                                int code = config_keyname_to_code(value);
                                if(code >= 0)
                                        m->key = code;
                                else
                                        m->key = atoi(value);
                        } else if(type == 't') {
                                strncpy(m->text, value, sizeof(m->text) - 1);
                                m->text[sizeof(m->text) - 1] = '\0';
                        }
                }
                return 0;
        }
        if(!strcmp(section, "controls")) {
                for(int k = 0; k < list_size(&config_keys); k++) {
                        struct config_key_pair* key = list_get(&config_keys, k);
                        if(!strcmp(name, key->name)) {
                                int named = config_keyname_to_code(value);
                                if(named >= 0) {
                                        /* Symbolic name: already expressed in this backend's key
                                           codes, so it must not be touched by the migration pass. */
                                        key->def = named;
                                        if(k < CONFIG_KEYS_MAX)
                                                config_key_named[k] = 1;
                                } else {
                                        /* Legacy raw integer code; migrated post-parse if the file
                                           was written by a different backend. */
                                        key->def = strtol(value, NULL, 0);
                                }
                                log_debug("found override for %s -> %i (%s)", key->name, key->def,
                                                  named >= 0 ? "name" : "legacy code");
                                break;
                        }
                }
        }
        return 1;
}

void config_register_key(int internal, int def, const char* name, int toggle, const char* display,
                                                 const char* category) {
        struct config_key_pair key;
        key.internal = internal;
        key.def = def;
        key.original = def;
        key.toggle = toggle;
        key.order = list_size(&config_keys);
        if(display) {
                strncpy(key.display, display, sizeof(key.display) - 1);
                key.display[sizeof(key.display) - 1] = 0;
        } else
                *key.display = 0;

        if(name) {
                strncpy(key.name, name, sizeof(key.name) - 1);
                key.name[sizeof(key.name) - 1] = 0;
        } else
                *key.name = 0;

        if(category) {
                strncpy(key.category, category, sizeof(key.category) - 1);
                key.category[sizeof(key.category) - 1] = 0;
        } else
                *key.category = 0;
        list_add(&config_keys, &key);
}

int config_key_translate(int key, int dir, int* results) {
        int count = 0;

        for(int k = 0; k < list_size(&config_keys); k++) {
                struct config_key_pair* a = list_get(&config_keys, k);

                if(dir && a->internal == key) {
                        if(results)
                                results[count] = a->def;
                        count++;
                } else if(!dir && a->def == key) {
                        if(results)
                                results[count] = a->internal;
                        count++;
                }
        }

        return count;
}

struct config_key_pair* config_key(int key) {
        /* Multiple registrations may share an internal id: the named binding
           plus unnamed aliases for classic keys (e.g. view_map=B with a
           silent M alias). config_reload() re-sorts the list by category for
           the controls menu, and nameless aliases (category "") always sort
           before named entries. Taking the raw first match here therefore
           returned the alias and silently dropped the named entry's
           properties — `toggle` for view_map, which degraded it to a
           hold-key that also fired while typing in chat. Prefer the named
           registration; fall back to any match for alias-only internals. */
        struct config_key_pair* fallback = NULL;
        for(int k = 0; k < list_size(&config_keys); k++) {
                struct config_key_pair* a = list_get(&config_keys, k);
                if(a->internal == key) {
                        if(a->name[0])
                                return a;
                        if(!fallback)
                                fallback = a;
                }
        }
        return fallback;
}

void config_key_reset_togglestates() {
        for(int k = 0; k < list_size(&config_keys); k++) {
                struct config_key_pair* a = list_get(&config_keys, k);
                if(a->toggle)
                        window_pressed_keys[a->internal] = 0;
        }
}

static int config_key_cmp(const void* a, const void* b) {
        const struct config_key_pair* A = (const struct config_key_pair*)a;
        const struct config_key_pair* B = (const struct config_key_pair*)b;

        /* Sort by category first, then by the order the bindings were
           registered in, so movement keys appear as Forward, Backward,
           Left, Right (i.e. how they sit on the keyboard) instead of in
           alphabetical order. */
        int cmp = strcmp(A->category, B->category);
        return cmp ? cmp : (A->order - B->order);
}

static void config_label_pixels(char* buffer, size_t length, int value, size_t index) {
        if(value == 800 || value == 600) {
                snprintf(buffer, length, "default: %ipx", value);
        } else {
                snprintf(buffer, length, "%ipx", value);
        }
}

static void config_label_vsync(char* buffer, size_t length, int value, size_t index) {
        if(value == 0) {
                snprintf(buffer, length, "disabled");
        } else if(value == 1) {
                snprintf(buffer, length, "enabled");
        } else {
                snprintf(buffer, length, "max %i fps", value);
        }
}

static void config_label_msaa(char* buffer, size_t length, int value, size_t index) {
        if(index == 0) {
                snprintf(buffer, length, "No MSAA");
        } else {
                snprintf(buffer, length, "%ix MSAA", value);
        }
}

void config_label_percent(char* buffer, size_t length, int value, size_t index) {
        (void)index;
        snprintf(buffer, length, "%i%%", value);
}

void config_reload() {
        if(!list_created(&config_file))
                list_create(&config_file, sizeof(struct config_file_entry));
        else
                list_clear(&config_file);

        if(!list_created(&config_keys))
                list_create(&config_keys, sizeof(struct config_key_pair));
        else
                list_clear(&config_keys);

        if(!list_created(&config_macros))
                list_create(&config_macros, sizeof(struct config_macro));
        else
                list_clear(&config_macros);

/* The bindings themselves: one table for both backends.  A key wears the
   backend's own name for it - SDL's keysym or GLFW's key code - and the
   two name them differently, so every row carries both and the macro
   below picks the one this build speaks.  The tables used to stand side
   by side, one for each backend, and had to be edited in step by hand: a
   binding added to one and forgotten in the other was simply missing from
   that build.  They had already drifted - the screenshot sat under
   "Information" in the SDL copy and under "Game" in the GLFW one.  It is
   settled under "Game", beside the other things one does to the session
   (recording, replay save), which is where the desktop build had it.  One
   table cannot drift from itself.

   Format: BINDING(action, SDL key, GLFW key, ini name, toggle, label,
   category). */
#define CONFIG_BINDING_ROWS(B)                                                                                          \
        B(WINDOW_KEY_UP, SDLK_w, GLFW_KEY_W, "move_forward", 0, "Forward", "Movement")                                  \
        B(WINDOW_KEY_DOWN, SDLK_s, GLFW_KEY_S, "move_backward", 0, "Backward", "Movement")                              \
        B(WINDOW_KEY_LEFT, SDLK_a, GLFW_KEY_A, "move_left", 0, "Left", "Movement")                                      \
        B(WINDOW_KEY_RIGHT, SDLK_d, GLFW_KEY_D, "move_right", 0, "Right", "Movement")                                   \
        B(WINDOW_KEY_SPACE, SDLK_SPACE, GLFW_KEY_SPACE, "jump", 0, "Jump", "Movement")                                  \
        B(WINDOW_KEY_SPRINT, SDLK_LSHIFT, GLFW_KEY_LEFT_SHIFT, "sprint", 0, "Sprint", "Movement")                       \
        B(WINDOW_KEY_SHIFT, SDLK_LSHIFT, GLFW_KEY_LEFT_SHIFT, NULL, 0, NULL, NULL)                                      \
        B(WINDOW_KEY_CURSOR_UP, SDLK_UP, GLFW_KEY_UP, "cube_color_up", 0, "Color up", "Block")                          \
        B(WINDOW_KEY_CURSOR_DOWN, SDLK_DOWN, GLFW_KEY_DOWN, "cube_color_down", 0, "Color down", "Block")                \
        B(WINDOW_KEY_CURSOR_LEFT, SDLK_LEFT, GLFW_KEY_LEFT, "cube_color_left", 0, "Color left", "Block")                \
        B(WINDOW_KEY_CURSOR_RIGHT, SDLK_RIGHT, GLFW_KEY_RIGHT, "cube_color_right", 0, "Color right", "Block")           \
        B(WINDOW_KEY_BACKSPACE, SDLK_BACKSPACE, GLFW_KEY_BACKSPACE, NULL, 0, NULL, NULL)                                \
        B(WINDOW_KEY_HOME, SDLK_HOME, GLFW_KEY_HOME, NULL, 0, NULL, NULL)                                               \
        B(WINDOW_KEY_END, SDLK_END, GLFW_KEY_END, NULL, 0, NULL, NULL)                                                  \
        B(WINDOW_KEY_DELETE, SDLK_DELETE, GLFW_KEY_DELETE, NULL, 0, NULL, NULL)                                         \
        B(WINDOW_KEY_A, SDLK_a, GLFW_KEY_A, NULL, 0, NULL, NULL)                                                        \
        B(WINDOW_KEY_X, SDLK_x, GLFW_KEY_X, NULL, 0, NULL, NULL)                                                        \
        B(WINDOW_KEY_TOOL1, SDLK_1, GLFW_KEY_1, "tool_spade", 0, "Select spade", "Tools & Weapons")                     \
        B(WINDOW_KEY_TOOL2, SDLK_2, GLFW_KEY_2, "tool_block", 0, "Select block", "Tools & Weapons")                     \
        B(WINDOW_KEY_TOOL3, SDLK_3, GLFW_KEY_3, "tool_gun", 0, "Select gun", "Tools & Weapons")                         \
        B(WINDOW_KEY_TOOL4, SDLK_4, GLFW_KEY_4, "tool_grenade", 0, "Select grenade", "Tools & Weapons")                 \
        B(WINDOW_KEY_TAB, SDLK_TAB, GLFW_KEY_TAB, "view_score", 0, "Score", "Information")                              \
        B(WINDOW_KEY_ESCAPE, SDLK_ESCAPE, GLFW_KEY_ESCAPE, "quit_game", 0, "Quit", "Game")                              \
        CONFIG_BINDING_ANDROID_BACK()                                                                                   \
        B(WINDOW_KEY_MAP, SDLK_b, GLFW_KEY_B, "view_map", 1, "Map", "Information")                                      \
        B(WINDOW_KEY_MAP, SDLK_m, GLFW_KEY_M, NULL, 0, NULL, NULL)                                                      \
        B(WINDOW_KEY_MAP_ZOOM, SDLK_x, GLFW_KEY_X, "map_zoom", 0, "Map zoom", "Information")                            \
        B(WINDOW_KEY_CROUCH, SDLK_LCTRL, GLFW_KEY_LEFT_CONTROL, "crouch", 0, "Crouch", "Movement")                      \
        B(WINDOW_KEY_SNEAK, SDLK_v, GLFW_KEY_V, "sneak", 0, "Sneak", "Movement")                                        \
        B(WINDOW_KEY_ENTER, SDLK_RETURN, GLFW_KEY_ENTER, NULL, 0, NULL, NULL)                                           \
        B(WINDOW_KEY_F1, SDLK_F1, GLFW_KEY_F1, NULL, 0, NULL, NULL)                                                     \
        B(WINDOW_KEY_F2, SDLK_F2, GLFW_KEY_F2, NULL, 0, NULL, NULL)                                                     \
        B(WINDOW_KEY_F3, SDLK_F3, GLFW_KEY_F3, NULL, 0, NULL, NULL)                                                     \
        B(WINDOW_KEY_F4, SDLK_F4, GLFW_KEY_F4, NULL, 0, NULL, NULL)                                                     \
        B(WINDOW_KEY_YES, SDLK_y, GLFW_KEY_Y, NULL, 0, NULL, NULL)                                                      \
        B(WINDOW_KEY_YES, SDLK_z, GLFW_KEY_Z, NULL, 0, NULL, NULL)                                                      \
        B(WINDOW_KEY_NO, SDLK_n, GLFW_KEY_N, NULL, 0, NULL, NULL)                                                       \
        B(WINDOW_KEY_VOLUME_UP, SDLK_KP_PLUS, GLFW_KEY_KP_ADD, "volume_up", 0, "Volume up", "Game")                     \
        B(WINDOW_KEY_VOLUME_DOWN, SDLK_KP_MINUS, GLFW_KEY_KP_SUBTRACT, "volume_down", 0, "Volume down", "Game")         \
        B(WINDOW_KEY_V, SDLK_v, GLFW_KEY_V, NULL, 0, NULL, NULL)                                                        \
        B(WINDOW_KEY_C, SDLK_c, GLFW_KEY_C, NULL, 0, NULL, NULL)                                                        \
        B(WINDOW_KEY_RELOAD, SDLK_r, GLFW_KEY_R, "reload", 0, "Reload", "Tools & Weapons")                              \
        B(WINDOW_KEY_FLASHLIGHT, SDLK_f, GLFW_KEY_F, "flashlight", 0, "Flashlight", "Game")                             \
        B(WINDOW_KEY_CHAT, SDLK_t, GLFW_KEY_T, "chat_global", 0, "Chat", "Game")                                        \
        B(WINDOW_KEY_FULLSCREEN, SDLK_F11, GLFW_KEY_F11, "fullscreen", 0, "Fullscreen", "Game")                         \
        B(WINDOW_KEY_SCREENSHOT, SDLK_F5, GLFW_KEY_F5, "screenshot", 0, "Screenshot", "Game")                           \
        B(WINDOW_KEY_CHANGETEAM, SDLK_COMMA, GLFW_KEY_COMMA, "change_team", 0, "Team select", "Game")                   \
        B(WINDOW_KEY_CHANGEWEAPON, SDLK_PERIOD, GLFW_KEY_PERIOD, "change_weapon", 0, "Gun select", "Tools & Weapons")   \
        B(WINDOW_KEY_PICKCOLOR, SDLK_e, GLFW_KEY_E, "cube_color_sample", 0, "Pick color", "Block")                      \
        B(WINDOW_KEY_COLORPICKER, SDLK_c, GLFW_KEY_C, "color_picker", 0, "Color selector", "Block")                     \
        B(WINDOW_KEY_COMMAND, SDLK_SLASH, GLFW_KEY_SLASH, "chat_command", 0, "Command", "Game")                         \
        B(WINDOW_KEY_HIDEHUD, SDLK_F6, GLFW_KEY_F6, "hide_hud", 1, "Hide HUD", "Game")                                  \
        B(WINDOW_KEY_PIE_MENU, SDLK_g, GLFW_KEY_G, "pie_menu", 0, "Pie menu / next page", "Game")                       \
        B(WINDOW_KEY_TEAM_OVERLAY, SDLK_j, GLFW_KEY_J, "team_overlay", 0, "Show teammates (hold)", "Game")              \
        B(WINDOW_KEY_LASTTOOL, SDLK_h, GLFW_KEY_H, "last_tool", 0, "Last tool", "Tools & Weapons")                      \
        B(WINDOW_KEY_NETWORKSTATS, SDLK_F12, GLFW_KEY_F12, "network_stats", 1, "Network stats", "Information")          \
        B(WINDOW_KEY_SAVE_MAP, SDLK_F9, GLFW_KEY_F9, "save_map", 0, "Save map", "Game")                                 \
        B(WINDOW_KEY_SELECT1, SDLK_1, GLFW_KEY_1, NULL, 0, NULL, NULL)                                                  \
        B(WINDOW_KEY_SELECT2, SDLK_2, GLFW_KEY_2, NULL, 0, NULL, NULL)                                                  \
        B(WINDOW_KEY_SELECT3, SDLK_3, GLFW_KEY_3, NULL, 0, NULL, NULL)                                                  \
        B(WINDOW_KEY_SELECT4, SDLK_4, GLFW_KEY_4, NULL, 0, NULL, NULL)                                                  \
        B(WINDOW_KEY_HISTORY_PREVIOUS, SDLK_UP, GLFW_KEY_UP, "history_previous", 0, "Previous message", "Chat history") \
        B(WINDOW_KEY_HISTORY_NEXT, SDLK_DOWN, GLFW_KEY_DOWN, "history_next", 0, "Next message", "Chat history")         \
        B(WINDOW_KEY_SWITCH_CAMERA, SDLK_v, GLFW_KEY_V, "switch_camera", 0, "Toggle 1st/3rd person view", "Spectator")  \
        B(WINDOW_KEY_NEXT_PLAYER, SDLK_p, GLFW_KEY_P, "next_player", 0, "Next alive player", "Spectator")               \
        B(WINDOW_KEY_ROLL_CW, SDLK_e, GLFW_KEY_E, "roll_cw", 0, "Roll clockwise", "Spectator")                          \
        B(WINDOW_KEY_DEMO_PAUSE, SDLK_r, GLFW_KEY_R, "demo_pause",      0, "Play / pause",            "Watch Demo")     \
        B(WINDOW_KEY_DEMO_SEEK_BACK, SDLK_LEFT, GLFW_KEY_LEFT, "demo_seek_back",  0, "Skip back 10 seconds",    "Watch Demo")\
        B(WINDOW_KEY_DEMO_SEEK_FWD, SDLK_RIGHT, GLFW_KEY_RIGHT, "demo_seek_fwd",   0, "Skip forward 10 seconds", "Watch Demo")\
        B(WINDOW_KEY_DEMO_SPEED_DOWN, SDLK_MINUS, GLFW_KEY_MINUS, "demo_speed_down", 0, "Half playback speed",     "Watch Demo")\
        B(WINDOW_KEY_DEMO_SPEED_UP, SDLK_EQUALS, GLFW_KEY_EQUAL, "demo_speed_up",   0, "Double playback speed",   "Watch Demo")\
        B(WINDOW_KEY_ROLL_CCW, SDLK_q, GLFW_KEY_Q, "roll_ccw", 0, "Roll counter-clockwise", "Spectator")                \
        B(WINDOW_KEY_RECORDING, SDLK_F7, GLFW_KEY_F7, "recording", 0, "Start/Stop recording", "Game")                   \
        B(WINDOW_KEY_REPLAY_SAVE, SDLK_F8, GLFW_KEY_F8, "replay_save", 0, "Save Replay", "Game")

#if defined(USE_SDL)
/* Android's own back button, which has no GLFW counterpart: it is the
   way out of the game on a phone. */
#define CONFIG_BINDING_ANDROID_BACK() \
        config_register_key(WINDOW_KEY_ESCAPE, SDLK_AC_BACK, NULL, 0, NULL, NULL);
#define CONFIG_BINDING_ROW(action, s, g, ini, toggle, label, cat) \
        config_register_key(action, s, ini, toggle, label, cat);
#elif defined(USE_GLFW)
#define CONFIG_BINDING_ANDROID_BACK()
#define CONFIG_BINDING_ROW(action, s, g, ini, toggle, label, cat) \
        config_register_key(action, g, ini, toggle, label, cat);
#else
#define CONFIG_BINDING_ANDROID_BACK()
#define CONFIG_BINDING_ROW(action, s, g, ini, toggle, label, cat)
#endif

        CONFIG_BINDING_ROWS(CONFIG_BINDING_ROW)

        list_sort(&config_keys, config_key_cmp);

        strcpy(config_file_backend, "glfw");
        memset(config_key_named, 0, sizeof(config_key_named));

        char* s = file_load("config.ini");
        if(s) {
                log_debug("Loading config.ini (%zu bytes)", strlen(s));
                ini_parse_string(s, config_read_key, NULL);
                free(s);
        } else {
                log_debug("No config.ini found, using defaults");
        }

#ifdef USE_SDL
        /* Single post-parse migration: now that the whole file has been read,
           config_file_backend is final, so [meta] and [controls] order in the file
           no longer matters.  Convert legacy raw GLFW key codes to SDL keysyms once.
           Bindings that were read as symbolic names are already correct and skipped. */
        if(strcmp(config_file_backend, CONFIG_BACKEND) != 0) {
                for(int k = 0; k < list_size(&config_keys); k++) {
                        if(k < CONFIG_KEYS_MAX && config_key_named[k])
                                continue;
                        struct config_key_pair* key = list_get(&config_keys, k);
                        int converted = config_glfw_to_sdl(key->def);
                        if(converted == key->def && key->def != key->original)
                                log_warn("config: no %s->%s mapping for key code %i (%s), kept as-is",
                                                 config_file_backend, CONFIG_BACKEND, key->def,
                                                 key->name[0] ? key->name : "<unnamed>");
                        key->def = converted;
                }
        }
#endif

        /* An existing config may still contain the previous shipped H-menu /
           G-last-tool pair. Give G to the menu on upgrade, including configs
           with no explicit pie_menu entry, and leave last-tool usable on H.
           This runs after backend key-code migration so SDL and GLFW agree. */
        struct config_key_pair* pie_key = config_key(WINDOW_KEY_PIE_MENU);
        struct config_key_pair* last_key = config_key(WINDOW_KEY_LASTTOOL);
#ifdef USE_SDL
        const int old_pie_key = SDLK_h, requested_pie_key = SDLK_g;
#else
        const int old_pie_key = GLFW_KEY_H, requested_pie_key = GLFW_KEY_G;
#endif
        if(pie_key && pie_key->def == old_pie_key)
                pie_key->def = requested_pie_key;
        if(last_key && pie_key && pie_key->def == requested_pie_key
           && last_key->def == requested_pie_key)
                last_key->def = old_pie_key;

        if(!list_created(&config_settings))
                list_create(&config_settings, sizeof(struct config_setting));
        else
                list_clear(&config_settings);

        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = settings_tmp.name,
                                 .type = CONFIG_TYPE_STRING,
                                 .max = sizeof(settings.name) - 1,
                                 .name = "Name",
                                 .help = "Ingame player name",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.mouse_sensitivity,
                                 .type = CONFIG_TYPE_FLOAT,
                                 .min = 0,
                                 .max = INT_MAX,
                                 .name = "Mouse sensitivity",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.camera_fov,
                                 .type = CONFIG_TYPE_FLOAT,
                                 .min = CAMERA_DEFAULT_FOV,
                                 .max = CAMERA_MAX_FOV,
                                 .name = "Camera FOV",
                                 .help = "Field of View in degrees",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.volume,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 10,
                                 .name = "Volume",
                         });
#ifdef USE_RPC
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.discord_rpc,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .name = "Discord Rich Presence",
                                 .help = "Show the game as your Discord activity",
                         });
#endif
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_windowed_width,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = INT_MAX,
                                 .name = "Game width",
                                 .help = "Default: 960",
                                 .category = "Graphic Settings",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_windowed_height,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = INT_MAX,
                                 .name = "Game height",
                                 .help = "Default: 540",
                                 .category = "Graphic Settings",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.vsync,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = INT_MAX,
                                 .name = "V-Sync",
                                 .help = "Limits your game's fps",
                                 .defaults = 0,
                                 1,
                                 60,
                                 120,
                                 144,
                                 240,
                                 .defaults_length = 6,
                                 .label_callback = config_label_vsync,
                                 .category = "Graphic Settings",
                                 .subcategory = "Display",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.fullscreen,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .name = "Fullscreen",
                                 .category = "Graphic Settings",
                                 .subcategory = "Display",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.multisamples,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 16,
                                 .name = "Multisamples",
                                 .help = "Scene MSAA applies live when supported; default framebuffer MSAA may require restart",
                                 .defaults = 0,
                                 2,
                                 4,
                                 8,
                                 16,
                                 .defaults_length = 5,
                                 .label_callback = config_label_msaa,
                                 .category = "Graphic Settings",
                                 .subcategory = "Display",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.render_scale,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 50,
                                 .max = 100,
                                 .name = "Render resolution",
                                 .help = "Internal 3D render resolution; UI stays at full window resolution",
                                 .defaults = 100,
                                 75,
                                 67,
                                 50,
                                 .defaults_length = 4,
                                 .label_callback = config_label_percent,
                                 .category = "Graphic Settings",
                                 .subcategory = "Display",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.voxlap_models,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Render models like in voxlap",
                                 .name = "Voxlap models",
                                 .category = "Graphic Settings",
                                 .subcategory = "Display",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.player_arms,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Render player hand during gameplay",
                                 .name = "Render hand",
                                 .category = "Graphic Settings",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.hold_down_sights,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Only aim while pressing RMB",
                                 .name = "Hold down sights",
                                 .category = "Weapon Settings",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.greedy_meshing,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Join similar mesh faces",
                                 .name = "Greedy meshing",
                                 .category = "Graphic Settings",
                                 .subcategory = "Meshing",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.force_displaylist,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Enable this on buggy drivers",
                                 .name = "Force Displaylist",
                                 .category = "Graphic Settings",
                                 .subcategory = "Display",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.smooth_fog,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Enable this on buggy drivers",
                                 .name = "Smooth fog",
                                 .category = "Graphic Settings",
                                 .subcategory = "Meshing",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.water_shader,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                  .help = "Enhanced reflective water with a safe fallback",
                                  .name = "Water shader",
                                  .category = "Visual Effects",
                                  .subcategory = "Water",
                          });
         list_add(&config_settings,
                          &(struct config_setting) {
                                  .value = &settings_tmp.ambient_occlusion,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "(won't work with greedy mesh)",
                                 .name = "Ambient occlusion",
                                 .category = "Graphic Settings",
                                 .subcategory = "Meshing",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.ao_multiplier,
                                 .type = CONFIG_TYPE_FLOAT,
                                 .min = 0,
                                 .max = 5,
                                 .help = "Multiplier for ambient occlusion strength",
                                 .name = "AO multiplier",
                                 .category = "Graphic Settings",
                                 .subcategory = "Meshing",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.shadow_quality,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                  .help = "Cached live terrain shadows on Core; baked fallback elsewhere",
                                  .name = "Directional shadows",
                                  .category = "Visual Effects",
                                  .subcategory = "Lighting",
                          });
         list_add(&config_settings,
                          &(struct config_setting) {
                                  .value = &settings_tmp.shadow_intensity,
                                  .type = CONFIG_TYPE_FLOAT,
                                  .min = 0,
                                  .max = 1,
                                  .help = "How dark sun shadows are",
                                  .name = "Shadow intensity",
                                  .category = "Visual Effects",
                                  .subcategory = "Lighting",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.sunlight_intensity,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 100,
                                 .help = "Sun and ambient daylight (0 = dark, 100 = default)",
                                 .name = "Sunlight intensity",
                                 .category = "Visual Effects",
                                 .subcategory = "Lighting",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.particle_animations,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Animated sprite particles when breaking or hitting blocks",
                                 .name = "Particle animations",
                                 .category = "Visual Effects",
                                 .subcategory = "Particles",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.sky_gradient,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Camera-aware sky gradient instead of flat color",
                                 .name = "Sky gradient",
                                 .category = "Visual Effects",
                                 .subcategory = "Sky",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.sky_gradient_intensity,
                                 .type = CONFIG_TYPE_FLOAT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Intensity of the sky gradient effect",
                                 .name = "Sky gradient intensity",
                                 .category = "Visual Effects",
                                 .subcategory = "Sky",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.sky_clouds,
                                 .type = CONFIG_TYPE_INT, .min = 0, .max = 1,
                                 .help = "Procedural visual clouds; requires shader support",
                                 .name = "Sky clouds", .category = "Weather", .subcategory = "Clouds",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.sky_cloud_coverage,
                                 .type = CONFIG_TYPE_FLOAT, .min = 0, .max = 1,
                                 .help = "Amount of cloud cover (zero removes clouds)",
                                 .name = "Cloud coverage", .category = "Weather", .subcategory = "Clouds",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.water_waves,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Animated waves on the water surface",
                                 .name = "Water waves",
                                 .category = "Visual Effects",
                                 .subcategory = "Water",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.water_wave_intensity,
                                 .type = CONFIG_TYPE_FLOAT,
                                 .min = 1,
                                 .max = 5,
                                 .help = "Height of water waves (1=normal, 5=extreme)",
                                 .name = "Wave intensity",
                                 .category = "Visual Effects",
                                 .subcategory = "Water",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.water_wave_speed,
                                 .type = CONFIG_TYPE_FLOAT,
                                 .min = 0,
                                 .max = 5,
                                 .help = "Wave speed (0=frozen, 1=normal, 5=fast)",
                                 .name = "Wave speed",
                                 .category = "Visual Effects",
                                 .subcategory = "Water",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.water_wave_mode,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Enable tile-based wave mode",
                                 .name = "Tile mode",
                                 .category = "Visual Effects",
                                 .subcategory = "Water",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.water_wave_tile_size,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 1,
                                 .max = 4,
                                 .help = "Tile size (1, 2, or 4)",
                                 .name = "Wave tile size",
                                 .category = "Visual Effects",
                                 .subcategory = "Water",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.lens_flare,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Enable lens flare from the sun",
                                 .name = "Lens flare",
                                 .category = "Visual Effects",
                                 .subcategory = "Lighting",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.object_outlines,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Draw dark contours around map and player depth edges; unavailable on iOS",
                                 .name = "Object outlines",
                                 .category = "Visual Effects",
                                 .subcategory = "Post Processing",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.object_outline_thickness,
                                 .type = CONFIG_TYPE_FLOAT,
                                 .min = 0,
                                 .max = 8,
                                 .float_min = 0.5F,
                                 .float_max = 8.0F,
                                 .numeric_input = 1,
                                 .help = "Enter 0.5 to 8 pixels; edges fade with scene fog",
                                 .name = "Outline thickness (px)",
                                 .category = "Visual Effects",
                                 .subcategory = "Post Processing",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.chromatic_aberration,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Enable subtle RGB split at screen edges (lens effect)",
                                 .name = "Chromatic aberration",
                                 .category = "Visual Effects",
                                 .subcategory = "Post Processing",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.chromatic_aberration_strength,
                                 .type = CONFIG_TYPE_FLOAT,
                                 .min = 0,
                                 .max = 10,
                                 .help = "Chromatic aberration strength (0=none, 10=extreme)",
                                 .name = "Chromatic aberration strength",
                                 .category = "Visual Effects",
                                 .subcategory = "Post Processing",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.color_correction,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Lift shadows and enrich muted colors without a tint; replaces manual color adjustments",
                                 .name = "Color Correction",
                                 .category = "Visual Effects",
                                 .subcategory = "Post Processing",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.dynamic_lights,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Enable forward point lighting and material-aware terrain shading",
                                 .name = "Dynamic lights",
                                 .category = "Visual Effects",
                                 .subcategory = "Lighting",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.all_player_flashlights,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "On legacy servers, give all living players lamps; negotiated Flashlight V1 always follows server state (needs Dynamic lights)",
                                 .name = "Enable flashlights for all players",
                                 .category = "Visual Effects",
                                 .subcategory = "Lighting",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.flash_lights,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Muzzle flashes and explosions cast light (needs Dynamic lights)",
                                 .name = "Flash & explosion lights",
                                 .category = "Visual Effects",
                                 .subcategory = "Lighting",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.tracer_lights,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Moving projectile tracers cast light (requires Dynamic lights)",
                                 .name = "Tracer lights",
                                 .category = "Visual Effects",
                                 .subcategory = "Lighting",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.dynamic_light_intensity,
                                 .type = CONFIG_TYPE_FLOAT,
                                 .min = 1.0F,
                                 .max = 10.0F,
                                 .help = "Scales flash, explosion and tracer brightness from 1x to 10x",
                                 .name = "Light intensity multiplier",
                                 .category = "Visual Effects",
                                 .subcategory = "Lighting",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.damage_feedback,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Red screen vignette and mild camera shake when you take damage",
                                 .name = "Damage feedback",
                                 .category = "Visual Effects",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.show_fps,
                                 .category = "HUD/UI Settings",
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .name = "Show fps",
                                 .help = "Show current fps and ping ingame",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = settings_tmp.ui_language,
                                 .type = CONFIG_TYPE_STRING,
                                 .max = sizeof(settings.ui_language) - 1,
                                 .name = "UI Language",
                                 .help = "Locale reported to servers (e.g. en_US, de_DE)",
                                 .category = "HUD/UI Settings",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.ui_reduced_motion,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .name = "Reduce Motion",
                                 .help = "Disable menu entrance and button movement, and make wheel scrolling immediate",
                                 .category = "HUD/UI Settings",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.invert_y,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .name = "Invert y",
                                 .help = "Invert vertical mouse movement",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.show_news,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .name = "Show news",
                                 .help = "Show news on server list",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.chat_shadow,
                                 .type = CONFIG_TYPE_FLOAT,
                                 .min = 0.f,
                                 .max = 1.f,
                                 .help = "Chat background opacity",
                                 .name = "Chat background opacity",
                                 .category = "Chat Settings",
                                 .subcategory = "Chat",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.ui_rgb,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .name = "RGB",
                                 .help = "Smoothly cycle the UI accent through RGB colors",
                                 .category = "HUD/UI Settings",
                                 .subcategory = "RGB",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.ui_rgb_speed,
                                 .type = CONFIG_TYPE_FLOAT,
                                 .min = 1,
                                 .max = 10,
                                 .name = "RGB Speed",
                                 .help = "Speed of the animated RGB UI accent",
                                 .category = "HUD/UI Settings",
                                 .subcategory = "RGB",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.ui_accent_r,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 255,
                                 .name = "UI Accent: Red",
                                 .help = "Static UI accent color (red), used when RGB is disabled",
                                 .category = "HUD/UI Settings",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.ui_accent_g,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 255,
                                 .name = "UI Accent: Green",
                                 .help = "Static UI accent color (green), used when RGB is disabled",
                                 .category = "HUD/UI Settings",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.ui_accent_b,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 255,
                                 .name = "UI Accent: Blue",
                                 .help = "Static UI accent color (blue), used when RGB is disabled",
                                 .category = "HUD/UI Settings",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.lighten_colors,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 255,
                                 .name = "Lighten colors",
                                 .help = "Makes in-game team colors in the HUD brighter",
                                 .category = "Graphic Settings",
                                 .subcategory = "Color",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.show_names_in_spec,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .name = "Spectator Player Names",
                                 .help = "Displays player names in spectator",
                                 .category = "Spectator Mode Settings",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.esp_in_spec,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .name = "Spectator ESP",
                                 .help = "See players through walls in spectator mode",
                                 .category = "Spectator Mode Settings",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.hud_shadows,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .name = "HUD shadows",
                                 .help = "Enables text shadows in various UI elements",
                                 .category = "HUD/UI Settings",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.healthbar,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .name = "Healthbar",
                                 .help = "Show a smooth segmented health bar below the health display",
                                 .category = "HUD/UI Settings",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.ammo_crosshair,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .name = "Display ammo around crosshair",
                                 .help = "Show segmented magazine ammo around the crosshair",
                                 .category = "HUD/UI Settings",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.chat_spacing,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 8,
                                 .help = "Spacing between messages in chat",
                                 .name = "Chat spacing",
                                 .category = "Chat Settings",
                                 .subcategory = "Chat",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.chat_flip_on_open,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Reverse chat order, newest messages at the bottom",
                                 .name = "Reverse chat on open",
                                 .category = "Chat Settings",
                                 .subcategory = "Chat",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.chat_mention_words,
                                 .type = CONFIG_TYPE_STRING,
                                 .max = sizeof(settings.chat_mention_words) - 1,
                                 .name = "Mention words",
                                 .help = "Words separated by commas that highlight chat messages",
                                 .category = "Chat Settings",
                                 .subcategory = "Mentions",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.chat_mention_r,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 255,
                                 .name = "Mention Highlight: Red",
                                 .help = "Mention highlight color (red)",
                                 .category = "Chat Settings",
                                 .subcategory = "Mentions",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.chat_mention_g,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 255,
                                 .name = "Mention Highlight: Green",
                                 .help = "Mention highlight color (green)",
                                 .category = "Chat Settings",
                                 .subcategory = "Mentions",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.chat_mention_b,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 255,
                                 .name = "Mention Highlight: Blue",
                                 .help = "Mention highlight color (blue)",
                                 .category = "Chat Settings",
                                 .subcategory = "Mentions",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.spectator_speed,
                                 .type = CONFIG_TYPE_FLOAT,
                                 .min = 0.1F,
                                 .max = 4.F,
                                 .help = "Speed of movement in spectator",
                                 .name = "Spectator Speed",
                                 .category = "Spectator Mode Settings",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.spectator_acceleration,
                                 .type = CONFIG_TYPE_FLOAT,
                                 .min = 10,
                                 .max = 200,
                        .help = "Rate of acceleration and deceleration for spectator camera",
                         .name = "Spectator Camera Acceleration",
                         .category = "Spectator Mode Settings",
                 });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.spectator_fog_distance,
                                 .type = CONFIG_TYPE_FLOAT,
                                 .min = 5,
                                 .max = 512,
                                 .help = "Fog distance in spectator mode (also increases render distance)",
                                 .name = "Spectator Fog Distance",
                                 .category = "Spectator Mode Settings",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.iron_sight,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Use weapon-specific iron sights instead of a dot",
                                 .name = "Iron sight",
                                 .category = "Weapon Settings",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.hide_weapon_model_during_ads,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Hide the first-person weapon and hands while aiming, even without the iron sight overlay",
                                 .name = "Hide weapon model during ADS",
                                 .category = "Weapon Settings",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.show_live_player_count,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Show live player count in the HUD",
                                 .name = "Show live player count",
                                 .category = "HUD/UI Settings",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.disable_raw_input,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Disables raw mouse input. Can help with buggy mice",
                                 .name = "Disable raw input",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.ui_spacing,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 4,
                                 .max = 32,
                                 .help = "Spacing between UI elements",
                                 .name = "UI Spacing",
                                 .category = "HUD/UI Settings",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.ui_padding,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 5,
                                 .max = 32,
                                 .help = "Added padding for UI elements",
                                 .name = "UI Padding",
                                 .category = "HUD/UI Settings",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.ui_scale,
                                 .type = CONFIG_TYPE_INT,
                                 .numeric_input = 1,
                                 .min = 100,
                                 .max = 200,
                                 .help = "Scales menu text and controls for your screen: 125% default, 200% largest",
                                 .name = "UI Scale",
                                 .defaults = 100,
                                 110,
                                 125,
                                 150,
                                 175,
                                 200,
                                 .defaults_length = 6,
                                 .label_callback = config_label_percent,
                                 .category = "HUD/UI Settings",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.hud_scale,
                                 .type = CONFIG_TYPE_INT,
                                 .numeric_input = 1,
                                 .min = 50,
                                 .max = 200,
                                 .defaults = 50, 75, 100, 125, 150, 175, 200,
                                 .defaults_length = 7,
                                 .label_callback = config_label_percent,
                                 .name = "HUD Scale",
                                 .help = "Scales the in-game HUD (health, ammo, minimap, stats and overlays)",
                                 .category = "HUD/UI Settings",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.custom_crosshair,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .name = "Enable Custom Crosshair",
                                 .help = "Use the customizable crosshair defined below",
                                 .category = "Custom Crosshair",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.custom_crosshair_lines,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .name = "Lines",
                                 .help = "Draw the four crosshair lines",
                                 .category = "Custom Crosshair",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.custom_crosshair_color,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 6,
                                 .name = "Color",
                                 .help = "Crosshair color preset: 0 custom, 1 red, 2 green, 3 blue, 4 yellow, 5 cyan, 6 pink",
                                 .category = "Custom Crosshair",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.custom_crosshair_color_r,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 255,
                                 .name = "Custom Color: Red",
                                 .help = "Red component of the custom crosshair color",
                                 .category = "Custom Crosshair",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.custom_crosshair_color_g,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 255,
                                 .name = "Custom Color: Green",
                                 .help = "Green component of the custom crosshair color",
                                 .category = "Custom Crosshair",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.custom_crosshair_color_b,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 255,
                                 .name = "Custom Color: Blue",
                                 .help = "Blue component of the custom crosshair color",
                                 .category = "Custom Crosshair",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.custom_crosshair_alpha,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 255,
                                 .name = "Opacity",
                                 .help = "Crosshair line opacity (0-255)",
                                 .category = "Custom Crosshair",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.custom_crosshair_size_h,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 1,
                                 .max = 10,
                                 .name = "Length Horizontal",
                                 .help = "Horizontal line length",
                                 .category = "Custom Crosshair",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.custom_crosshair_size_v,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 1,
                                 .max = 10,
                                 .name = "Length Vertical",
                                 .help = "Vertical line length",
                                 .category = "Custom Crosshair",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.custom_crosshair_thickness,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 1,
                                 .max = 4,
                                 .name = "Thickness",
                                 .help = "Crosshair line thickness in pixels",
                                 .category = "Custom Crosshair",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.custom_crosshair_gap,
                                 .type = CONFIG_TYPE_INT,
                                 .min = -10,
                                 .max = 10,
                                 .name = "Gap",
                                 .help = "Gap between the crosshair lines and center",
                                 .category = "Custom Crosshair",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.custom_crosshair_dynamic,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .name = "Dynamic",
                                 .help = "Open the gap while sprinting, firing or raising the weapon",
                                 .category = "Custom Crosshair",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.custom_crosshair_dynamic_splitdist,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 1,
                                 .max = 20,
                                 .name = "Dynamic Split Dist",
                                 .help = "Maximum extra gap added while moving or firing",
                                 .category = "Custom Crosshair",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.custom_crosshair_outline,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .name = "Outline",
                                 .help = "Draw an outline around the crosshair lines and dot",
                                 .category = "Custom Crosshair",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.custom_crosshair_outline_r,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 255,
                                 .name = "Outline Color: Red",
                                 .help = "Red component of the outline color",
                                 .category = "Custom Crosshair",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.custom_crosshair_outline_g,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 255,
                                 .name = "Outline Color: Green",
                                 .help = "Green component of the outline color",
                                 .category = "Custom Crosshair",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.custom_crosshair_outline_b,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 255,
                                 .name = "Outline Color: Blue",
                                 .help = "Blue component of the outline color",
                                 .category = "Custom Crosshair",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.custom_crosshair_outline_alpha,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 255,
                                 .name = "Outline Opacity",
                                 .help = "Outline opacity (0-255)",
                                 .category = "Custom Crosshair",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.custom_crosshair_outline_thickness,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 1,
                                 .max = 4,
                                 .name = "Outline Thickness",
                                 .help = "Outline thickness in pixels",
                                 .category = "Custom Crosshair",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.custom_crosshair_outline_rounded,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .name = "Rounded Corners Style",
                                 .help = "Use rounded outer corners for the outline",
                                 .category = "Custom Crosshair",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.custom_crosshair_dot,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .name = "Center Dot",
                                 .help = "Draw a dot in the center of the crosshair",
                                 .category = "Custom Crosshair",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.custom_crosshair_dot_r,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 255,
                                 .name = "Center Dot Color: Red",
                                 .help = "Red component of the center dot color",
                                 .category = "Custom Crosshair",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.custom_crosshair_dot_g,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 255,
                                 .name = "Center Dot Color: Green",
                                 .help = "Green component of the center dot color",
                                 .category = "Custom Crosshair",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.custom_crosshair_dot_b,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 255,
                                 .name = "Center Dot Color: Blue",
                                 .help = "Blue component of the center dot color",
                                 .category = "Custom Crosshair",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.custom_crosshair_dot_alpha,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 255,
                                 .name = "Center Dot Opacity",
                                 .help = "Center dot opacity (0-255)",
                                 .category = "Custom Crosshair",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.custom_crosshair_dot_thickness,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 1,
                                 .max = 4,
                                 .name = "Center Dot Thickness",
                                 .help = "Center dot thickness in pixels",
                                 .category = "Custom Crosshair",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.custom_crosshair_t_style,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .name = "T Style",
                                 .help = "Use a T-shaped crosshair without the top line",
                                 .category = "Custom Crosshair",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.ads_zoom_animation,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Enable zoom animation when aiming down sights (ADS)",
                                 .name = "ADS zoom animation",
                                 .category = "Weapon Settings",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.muzzle_flash,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Show muzzle flashes for all players and muzzle smoke for your own gun",
                                 .name = "Muzzle flash",
                                 .category = "Weapon Settings",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.camera_shake,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Camera shake from gunfire and explosions (view-only)",
                                 .name = "Camera shake",
                                 .category = "Weapon Settings",
                                 .subcategory = "Camera Shake",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.camera_shake_intensity,
                                 .type = CONFIG_TYPE_FLOAT,
                                 .min = 0,
                                 .max = 200,
                                 .help = "Camera shake strength in percent (100 = default)",
                                 .name = "Camera shake intensity",
                                 .category = "Weapon Settings",
                                 .subcategory = "Camera Shake",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.free_aim,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Move the crosshair inside a deadzone before the view follows",
                                 .name = "Free aim",
                                 .category = "Weapon Settings",
                                 .subcategory = "Free Aim",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.free_aim_follow,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Camera slowly turns toward the crosshair while in free aim",
                                 .name = "Camera follows crosshair",
                                 .category = "Weapon Settings",
                                 .subcategory = "Free Aim",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.free_aim_follow_speed,
                                 .type = CONFIG_TYPE_FLOAT,
                                 .min = 0,
                                 .max = 4,
                                 .help = "How quickly the camera turns toward the crosshair in free aim",
                                 .name = "Crosshair follow speed",
                                 .category = "Weapon Settings",
                                 .subcategory = "Free Aim",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.free_aim_deadzone_h,
                                 .type = CONFIG_TYPE_FLOAT,
                                 .min = 0,
                                 .max = 45,
                                 .help = "Horizontal free-aim deadzone in degrees",
                                 .name = "Horizontal deadzone",
                                 .category = "Weapon Settings",
                                 .subcategory = "Free Aim",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.free_aim_deadzone_v,
                                 .type = CONFIG_TYPE_FLOAT,
                                 .min = 0,
                                 .max = 45,
                                 .help = "Vertical free-aim deadzone in degrees",
                                 .name = "Vertical deadzone",
                                 .category = "Weapon Settings",
                                 .subcategory = "Free Aim",
                         });

        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.disable_corpse_despawn,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Dead player models remain permanently on the map",
                                 .name = "Disable corpse despawn",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.camera_shake,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Camera shake from gunfire and explosions (view-only)",
                                 .name = "Camera shake",
                                 .category = "General",
                                 .subcategory = "Camera Shake",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.camera_shake_intensity,
                                 .type = CONFIG_TYPE_FLOAT,
                                 .min = 0,
                                 .max = 200,
                                 .help = "Camera shake strength in percent (100 = default)",
                                 .name = "Camera shake intensity",
                                 .category = "General",
                                 .subcategory = "Camera Shake",
                         });

        /* ── Gameplay feel / network smoothing (all client-side, view-only) ── */
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.net_smooth_corrections,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Glide through server corrections; no visible rubberband",
                                 .name = "Smooth server corrections",
                                 .category = "Gameplay Feel",
                                 .subcategory = "Network",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.net_fast_position,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Position updates every ~0.9 s, above the 0.7 s reject floor",
                                 .name = "Faster position updates",
                                 .category = "Gameplay Feel",
                                 .subcategory = "Network",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.net_early_opt,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Service network at frame start; flush sends immediately",
                                 .name = "Network latency optimizations",
                                 .category = "Gameplay Feel",
                                 .subcategory = "Network",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.net_unsequenced_orient,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Aim sync as latest-wins packets; smoother on packet loss",
                                 .name = "Loss-tolerant aim sync",
                                 .category = "Gameplay Feel",
                                 .subcategory = "Network",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.render_interpolation,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Render between 60 Hz physics ticks; smooth at any fps",
                                 .name = "Motion interpolation",
                                 .category = "Gameplay Feel",
                                 .subcategory = "Rendering",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.precise_pacing,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Sleep+spin to hit frame-cap deadlines exactly",
                                 .name = "Precise frame pacing",
                                 .category = "Gameplay Feel",
                                 .subcategory = "Rendering",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.present_finish,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Finish each frame after the swap: less driver queueing, lower latency, "
                                         "costs some fps",
                                 .name = "Low-latency present (glFinish)",
                                 .category = "Gameplay Feel",
                                 .subcategory = "Rendering",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.raw_aim,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "1:1 aim, no low-pass filter; shots follow crosshair",
                                 .name = "Raw aim input",
                                 .category = "Gameplay Feel",
                                 .subcategory = "Input",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.crouch_instant,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Instant crouch physics; enable to ease the camera transition",
                                 .name = "Smooth crouch camera",
                                 .category = "Gameplay Feel",
                                 .subcategory = "Input",
                         });
		/* View bob / landing dip / camera shake are intentionally NOT
		   exposed here: they are signature features of this client and
		   stay always-on for everyone (config defaults = 1, no import). */

        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.auto_demo_recording,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Automatically record demo files when connecting to a server",
                                 .name = "Auto Demo Recording",
                         });

        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.blood_marks,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Leaves persistent blood decals on surfaces near player hits",
                                 .name = "Blood Marks",
                         });

        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.damage_numbers,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Shows floating damage numbers when you hit a player",
                                 .name = "Damage Numbers",
                         });

        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.client_key_login,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Proves your identity to servers that ask (client key); "
                                         "one key per server, stored in client_key.dat",
                                 .name = "Client Key Login",
                         });

        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.killfeed_distance,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Shows how far each kill was made from, in blocks",
                                 .name = "Killfeed distance",
                                 .category = "HUD/UI Settings",
                         });

        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.player_stats,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Displays player statistics",
                                 .name = "Player stats display",
                                 .category = "HUD/UI Settings",
                         });

        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.player_technical_stats,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                         .help = "Displays technical statistics (particles, vertices)",
                                 .name = "Technical stats display",
                                 .category = "HUD/UI Settings",
                 });

        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.disable_dynamic_fov,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Disable FOV changes on sprint/crouch and makes crouch instant",
                                 .name = "Disable Dynamic FOV",
                 });

        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.textured_blocks,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Enables multitextured blocks with texture atlas blending",
                                 .name = "Textured Blocks",
                                 .category = "Graphic Settings",
                         });

        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.rain,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Enable rain weather effect",
                                 .name = "Rain",
                                 .category = "Weather",
                         });

        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.snow,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Enable snow weather effect",
                                 .name = "Snow",
                                 .category = "Weather",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.snow_storm,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Fast wind-driven snow storm with steep slanted flakes",
                                 .name = "Snow storm",
                                 .category = "Weather",
                         });
        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.dust_storm,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Blowing dust with dynamic swirls and dust devils",
                                 .name = "Dust storm",
                                 .category = "Weather",
                         });

        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.rain_snow_3d,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Render all weather particles as 3D cubes instead of billboards",
                                 .name = "3D Particles",
                                 .category = "Weather",
                         });

        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.exposure,
                                 .type = CONFIG_TYPE_FLOAT,
                                 .min = -100,
                                 .max = 100,
                                 .help = "Adjust image exposure when Color Correction is off (-100 to +100)",
                                 .name = "Exposure",
                                 .category = "Graphic Settings",
                                 .subcategory = "Color",
                         });

        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.saturation,
                                 .type = CONFIG_TYPE_FLOAT,
                                 .min = -100,
                                 .max = 100,
                                 .help = "Adjust image saturation when Color Correction is off (-100 to +100)",
                                 .name = "Saturation",
                                 .category = "Graphic Settings",
                                 .subcategory = "Color",
                         });

        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.contrast,
                                 .type = CONFIG_TYPE_FLOAT,
                                 .min = -100,
                                 .max = 100,
                                 .help = "Adjust image contrast when Color Correction is off (-100 to +100)",
                                 .name = "Contrast",
                                 .category = "Graphic Settings",
                                 .subcategory = "Color",
                         });

        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.enhanced_visuals,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .help = "Bundles the richer colour grade with the sky gradient and clouds",
                                 .name = "Enhanced Visuals",
                                 .category = "Graphic Settings",
                                 .subcategory = "Color",
                         });

        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.vignette,
                                 .type = CONFIG_TYPE_FLOAT,
                                 .min = 0,
                                 .max = 100,
                                 .help = "Darkens edges of the screen (0 to 100)",
                                 .name = "Vignette",
                                 .category = "Graphic Settings",
                                 .subcategory = "Color",
                         });

        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.rifle_ads_fov,
                                 .type = CONFIG_TYPE_FLOAT,
                                 .min = 5,
                                 .max = CAMERA_DEFAULT_FOV,
                                 .help = "Base field of view used to calculate 2x rifle sight zoom",
                                 .name = "Rifle ADS FOV",
                                 .category = "Weapon Settings",
                                 .subcategory = "ADS FOV",
                         });

        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.shotgun_ads_fov,
                                 .type = CONFIG_TYPE_FLOAT,
                                 .min = 5,
                                 .max = CAMERA_DEFAULT_FOV,
                                 .help = "Base field of view used to calculate 2x shotgun sight zoom",
                                 .name = "Shotgun ADS FOV",
                                 .category = "Weapon Settings",
                                 .subcategory = "ADS FOV",
                         });

        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.smg_ads_fov,
                                 .type = CONFIG_TYPE_FLOAT,
                                 .min = 5,
                                 .max = CAMERA_DEFAULT_FOV,
                                 .help = "Base field of view used to calculate 2x SMG sight zoom",
                                 .name = "SMG ADS FOV",
                                 .category = "Weapon Settings",
                                 .subcategory = "ADS FOV",
                         });

        list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.recording_fps,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 30,
                                 .max = 60,
                                 .name = "Recording FPS",
                                 .help = "Frames per second for video recording",
                                    .category = "Recording & Replay",

                        });
                list_add(&config_settings,
                                 &(struct config_setting) {
                                         .value = &settings_tmp.recording_bitrate_kbps,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 500,
                                 .max = 50000,
                                 .name = "Recording bitrate (kbps)",
                                  .help = "Higher bitrate improves quality but creates larger files",
                                    .category = "Recording & Replay",

                        });
                list_add(&config_settings,
                                 &(struct config_setting) {
                                         .value = &settings_tmp.replay_enabled,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = 1,
                                 .name = "Replay Enabled",
                                 .help = "Continuously record segments for replay",
                                   .category = "Recording & Replay",

                         });
                list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.replay_duration,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 1,
                                 .max = 300,
                                 .name = "Replay Duration (s)",
                                 .help = "Number of seconds of buffer to keep",
                                   .category = "Recording & Replay",

                         });
                list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = &settings_tmp.replay_save_hotkey,
                                 .type = CONFIG_TYPE_INT,
                                 .min = 0,
                                 .max = INT_MAX,
                                 .name = "Replay Save Hotkey",
                                 .help = "Hotkey to save the current replay buffer",
                                   .category = "Recording & Replay",

                         });
                list_add(&config_settings,
                         &(struct config_setting) {
                                 .value = settings_tmp.audio_monitor_source,
                                 .type = CONFIG_TYPE_STRING,
                                 .max = sizeof(settings.audio_monitor_source) - 1,
                                 .name = "Audio Monitor Source",
                                 .help = "PulseAudio monitor source for system audio capture",
                                 .category = "Video Record/Replay",
                         });

        /* Storm modes are complete weather systems: never overlap two storm
           renderers or the ordinary rain/snow emitter on top of them. */
        if(settings.snow_storm && settings.dust_storm)
                settings.dust_storm = 0;
        if(settings.snow_storm || settings.dust_storm) {
                settings.rain = 0;
                settings.snow = 0;
        }
}
