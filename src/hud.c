
#include "gles_immediate_stubs.h"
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
#include <math.h>
#include <string.h>
#include <stdio.h>
#include <float.h>
#include <limits.h>
#include <ctype.h>
#include <pthread.h>
#if defined(USE_SDL)
#include <SDL.h> /* SDL_GetBasePath: the TD maps travel with the exe */
#endif

#ifdef _WIN32
#include <direct.h>
/* Local prototype only: windows.h would drag min/max macros everywhere.
   It must match winbase.h exactly (HMODULE = struct HINSTANCE__*,
   DWORD = unsigned long, WINAPI = __stdcall), because ENet pulls the
   real windows.h in later through winsock2.h. */
struct HINSTANCE__;
__declspec(dllimport) unsigned long __stdcall GetModuleFileNameA(struct HINSTANCE__* module, char* out, unsigned long cap);
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#include <sys/stat.h>
#elif defined(__linux__)
#include <unistd.h>
#include <sys/stat.h>
#else
#include <sys/stat.h>
#endif

#include "lodepng/lodepng.h"
#include "aimtrainer.h"
#include "td_server.h"
#include "main.h"
#include "file.h"
#include "common.h"
#include "glx.h"
#include "lighting.h"
#include "flashlight_ext.h"
#include "shadow.h"
#include "glowing_blocks.h"
#include "list.h"
#include "matrix.h"
#include "texture.h"
#include "player.h"
extern float tactical_sprint_amount;
#include "localserver.h"
#include "mapsearch.h"
#include "httpclient.h"
#include "hud.h"
#include "recorder.h"
#include "http.h"
#include "parson.h"
#include "config.h"
#include "daytime_weather.h"
#include "network.h"
#include "pie_menu.h"
#include "teamplay.h"
#include "teamplay_draw.h"
#include "edit_mode.h"
#include "demo.h"
#include "rpc.h"
#include "map.h"
#include "player.h"
#include "scoreboard.h"
#include "camera.h"
#include "cameracontroller.h"
#include "ping.h"
#include "updater.h"
#include "window.h"
#include "chunk.h"
#include "utils.h"
#include "weapon.h"
#include "tracer.h"
#include "font.h"
#include "sound.h"
#include "chatlog.h"
#include "particle.h"
#include "model.h"
#include "skins.h"
#include "damagenumbers.h"
#include "smoke_ext.h"
#include "smoke_ext_intro.h"
#include "smoke_ext_outfits.h"
#include "smoke_ext_store.h"

struct hud* hud_active;
struct window_instance* hud_window;

int player_stats_blocks_placed = 0;
int player_stats_kills = 0;
int player_stats_headshots = 0;
int player_stats_deaths = 0;
float player_stats_distance = 0.0F;
int player_stats_jumps = 0;

static float player_stats_last_x = 0.0F;
static float player_stats_last_y = 0.0F;
static float player_stats_last_z = 0.0F;
static float particle_stats_last_time = 0.0F;
static int particle_stats_last_total = 0;
static float particle_stats_created_per_second = 0.0F;
static double spec_color_palette_time = 0.0;

void player_stats_reset() {
        player_stats_blocks_placed = 0;
        player_stats_kills = 0;
        player_stats_headshots = 0;
        player_stats_deaths = 0;
        player_stats_distance = 0.0F;
        player_stats_jumps = 0;
}

#define LIGHTEN(c) (255.F * (settings.lighten_colors / 255.F) + c * (1.F - settings.lighten_colors / 255.F))

static int is_inside_centered(double mx, double my, int x, int y, int w, int h) {
        return mx >= x - w / 2 && mx < x + w / 2 && my >= y - h / 2 && my < y + h / 2;
}

static int is_inside(double mx, double my, int x, int y, int w, int h) {
        return mx >= x && mx < x + w && my >= y && my < y + h;
}

/* -- Block-colour palette geometry --------------------------------------
   The 8x8 swatch grid is 75% of its former size and centered along the bottom,
   keeping it clear of the ammo display on the right. These helpers drive the
   renderer, touch hit-test and aim-zone exclusion from the same geometry.
   Coordinates are HUD/GL space: origin bottom-left, y UP. Grid row gy=0 is the
   TOP row, matching texture_block_color(). NOTE: window.c mirrors these
   fractions -- keep both in sync. */
/* In-game HUD scale: separate from the menu/UI scale. Clamped here so a
   missing or legacy config value can never collapse the HUD. */
static float g_hud_game_scale = 1.0F;
float hud_game_scale(void) {
        int pct = settings.hud_scale;
        if(pct < 50 || pct > 200)
                pct = 100;
        return (float)pct / 100.0F;
}

/* ── Objective indicator layout ──────────────────────────────────────────
   The territory capture bar sits at the bottom centre of the screen, with
   the floating objective icon (the tent of a territory in reach, or the
   intel for a carrier) just above its centre. The 3D icon pass and the 2D
   bar both lay out from these helpers so they stay lined up at every HUD
   scale. */
#define OBJECTIVE_BAR_WIDTH 440.0F
#define OBJECTIVE_BAR_HEIGHT 8.0F
#define OBJECTIVE_ICON_SCALE 0.5F      /* half the old floating-icon size */
#define OBJECTIVE_ICON_DISTANCE 10.0F  /* in front of the camera, as before */

static float objective_scalef(void) {
        return settings.window_height / 600.0F * hud_game_scale();
}

/* The bar's bottom edge clears the bottom of the screen and stays under the
   block-colour palette's bottom margin. For a texture_draw() call `top` is
   the upper edge (it draws downwards). */
static void objective_bar_rect(float* x, float* top, float* w, float* h) {
        float sc = objective_scalef();
        *w = OBJECTIVE_BAR_WIDTH * sc;
        *h = OBJECTIVE_BAR_HEIGHT * sc;
        *x = (settings.window_width - *w) * 0.5F;
        *top = settings.window_height * 0.015F + *h;
}

/* World-space height of the view frustum at the icon distance. The icon pass
   uses the fixed camera FOV projection, so model sizes map to pixels through
   this. */
static float objective_view_height(void) {
        return 2.0F * OBJECTIVE_ICON_DISTANCE * tanf(CAMERA_DEFAULT_FOV * 0.5F * PI / 180.0F);
}

/* World-space y (the HUD's 3D pass has the camera at the origin looking down
   -Z) at which the icon's centre has to sit so the *lowest projected point*
   of the spinning model lands at `bottom_px` above the bottom edge.

   The perspective projection divides by depth, so whichever corner of the
   rotating bounding box is nearest the camera is magnified and lands further
   from the screen's centre than the model's centre does. Anchoring the
   centre of the box (its height / 2 above the bar) let the icon dip about
   30 px into the bar at some angles; anchoring the nearest corner keeps it
   clear at every rotation. */
static float objective_icon_world_y(const struct kv6_t* model, float bottom_px) {
        float half_x = model->xsiz * model->scale * OBJECTIVE_ICON_SCALE * 0.5F;
        float half_y = model->zsiz * model->scale * OBJECTIVE_ICON_SCALE * 0.5F;
        float half_z = model->ysiz * model->scale * OBJECTIVE_ICON_SCALE * 0.5F;
        /* Nearest depth over a full turn: the depth half-extent plus the
           horizontal one, which swings into the view when it rotates. */
        float nearest = OBJECTIVE_ICON_DISTANCE - (half_x + half_z);
        if(nearest < 0.1F)
                nearest = 0.1F;
        float ndc = 2.0F * bottom_px / (float)settings.window_height - 1.0F;
        if(ndc < -0.98F)
                ndc = -0.98F;
        return half_y + ndc * nearest * tanf(CAMERA_DEFAULT_FOV * 0.5F * PI / 180.0F);
}

#define PALETTE_CELLS 8
static inline float palette_cell(void)   { return settings.window_height * 0.024F * g_hud_game_scale; }
static inline float palette_size(void)   { return palette_cell() * PALETTE_CELLS; }
static inline float palette_left(void)   { return (settings.window_width - palette_size()) * 0.5F; }
static inline float palette_bottom(void) { return settings.window_height * 0.045F; }   /* GL y, clears home indicator */
static inline float palette_top(void)    { return palette_bottom() + palette_size(); } /* GL y of grid top */

/* Screen-space rect (y down) of the small top-right minimap, in the same
   scale hud_ingame_render draws it (the HUD scale is part of scalef there). */
void hud_minimap_rect(float* x0, float* y0, float* x1, float* y1) {
        float scalef = settings.window_height / 600.0F * hud_game_scale();
        float fit = fminf((float)settings.window_width, (float)settings.window_height);
        float s = fminf(scalef, fit * 0.45F / 128.0F);
        *x0 = settings.window_width - 144.0F * s;
        *x1 = settings.window_width - 14.0F * s;
        *y0 = 14.0F * s;
        *y1 = 144.0F * s;
}

/* Screen-space rect (y down) of the centred bottom block-colour palette. */
void hud_palette_rect(float* x0, float* y0, float* x1, float* y1) {
        float size = palette_size();
        *x0 = palette_left();
        *x1 = *x0 + size;
        *y0 = settings.window_height - palette_top();
        *y1 = settings.window_height - palette_bottom();
}

/* Map a touch point (screen coords, y DOWN) to a grid cell, clamping to
   [0,7] so a drag that strays slightly off-grid still scrubs the edge row. */
static void palette_cell_clamp(float sx, float sy, int* gx, int* gy) {
        float cell = palette_cell();
        if(!(cell > 0.0F)) { /* window not drawable yet: no division by zero */
                if(gx) *gx = 0;
                if(gy) *gy = 0;
                return;
        }
        float gl_y = settings.window_height - sy;
        int cx = (int)((sx - palette_left()) / cell);
        int cy = (int)((palette_top() - gl_y) / cell); /* gy=0 at top */
        if(cx < 0) cx = 0;
        if(cx > 7) cx = 7;
        if(cy < 0) cy = 0;
        if(cy > 7) cy = 7;
        *gx = cx;
        *gy = cy;
}

/* Strict membership test (no clamp): did a touch START inside the palette? */
static int palette_contains(float sx, float sy) {
        float gl_y = settings.window_height - sy;
        return sx >= palette_left() && sx < palette_left() + palette_size()
                && gl_y >= palette_bottom() && gl_y < palette_top();
}

/* Draw only an outline BEHIND the selected swatch. Each palette swatch uses
   6 of its source texture's 8 pixels, so its visible size is 75% of a cell and
   is anchored at the cell's top-left. The border follows that exact geometry;
   the palette texture is drawn afterward and covers the center, leaving a
   correctly centered flashing outline rather than a black/white overlay cube. */
static void palette_draw_selection_border(unsigned int selected_color) {
        float cell = palette_cell();
        float swatch = cell * 0.75F;
        float border = cell * 0.08F;
        for(int y = 0; y < 8; y++) {
                for(int x = 0; x < 8; x++) {
                        if(texture_block_color(x, y) == selected_color) {
                                unsigned char flash = (((int)(window_time() * 4)) & 1) * 0xFF;
                                glColor3ub(flash, flash, flash);
                                texture_draw_empty(palette_left() + x * cell - border,
                                                   palette_top() - y * cell + border,
                                                   swatch + border * 2.0F,
                                                   swatch + border * 2.0F);
                                return;
                        }
                }
        }
}

static void format_comma(char* buffer, int value) {
        char tmp[32];
        sprintf(tmp, "%d", value);
        int len = strlen(tmp);
        int j = 0;
        for(int i = 0; i < len; i++) {
                if(i > 0 && (len - i) % 3 == 0) {
                        buffer[j++] = ',';
                }
                buffer[j++] = tmp[i];
        }
        buffer[j] = '\0';
}

void hud_init() {
        hud_serverlist.ctx = malloc(sizeof(mu_Context));
        hud_settings.ctx = malloc(sizeof(mu_Context));
        hud_controls.ctx = malloc(sizeof(mu_Context));
        hud_chatlog.ctx = malloc(sizeof(mu_Context));
        hud_demolist.ctx = malloc(sizeof(mu_Context));
        hud_skins.ctx = malloc(sizeof(mu_Context));
        hud_macros.ctx = malloc(sizeof(mu_Context));
        hud_recording.ctx = malloc(sizeof(mu_Context));
        hud_replay.ctx = malloc(sizeof(mu_Context));
        hud_singleplayer.ctx = malloc(sizeof(mu_Context));
        hud_towerdefense.ctx = malloc(sizeof(mu_Context));

        if(!hud_serverlist.ctx || !hud_settings.ctx || !hud_controls.ctx ||
           !hud_chatlog.ctx || !hud_demolist.ctx || !hud_skins.ctx ||
           !hud_macros.ctx || !hud_recording.ctx || !hud_replay.ctx || !hud_singleplayer.ctx || !hud_towerdefense.ctx) {
                log_error("hud_init: failed to allocate microui contexts");
                free(hud_serverlist.ctx);
                free(hud_settings.ctx);
                free(hud_controls.ctx);
                free(hud_chatlog.ctx);
                free(hud_demolist.ctx);
                free(hud_skins.ctx);
                free(hud_macros.ctx);
                free(hud_recording.ctx);
                free(hud_replay.ctx);
                free(hud_singleplayer.ctx);
                free(hud_towerdefense.ctx);
                hud_serverlist.ctx = hud_settings.ctx = hud_controls.ctx = NULL;
                hud_chatlog.ctx = hud_demolist.ctx = hud_skins.ctx = NULL;
                hud_macros.ctx = hud_recording.ctx = hud_replay.ctx = hud_singleplayer.ctx = NULL;
                hud_towerdefense.ctx = NULL;
                return;
        }

        hud_change(&hud_serverlist);
}

void hud_accent_rgb(int* r, int* g, int* b) {
        if(settings.ui_rgb) {
                /* Three phase-shifted cosine waves produce a continuous rainbow
                   with no hard hue boundaries. Speed is radians per second, so
                   the default 1.0 completes a cycle in about 6.28 seconds. */
                float phase = (float)window_time() * settings.ui_rgb_speed;
                *r = (int)(127.5F * (cosf(phase) + 1.0F));
                *g = (int)(127.5F * (cosf(phase - 2.0943951F) + 1.0F));
                *b = (int)(127.5F * (cosf(phase - 4.1887902F) + 1.0F));
        } else {
                *r = settings.ui_accent_r;
                *g = settings.ui_accent_g;
                *b = settings.ui_accent_b;
        }
}

int hud_accent_red(void) {
        int r, g, b;
        hud_accent_rgb(&r, &g, &b);
        return r;
}

int hud_accent_green(void) {
        int r, g, b;
        hud_accent_rgb(&r, &g, &b);
        return g;
}

int hud_accent_blue(void) {
        int r, g, b;
        hud_accent_rgb(&r, &g, &b);
        return b;
}

inline int hud_accent_color() {
        int r, g, b;
        hud_accent_rgb(&r, &g, &b);
        return rgb(r, g, b);
}

/* Platform baseline: the part of the menu scale the device imposes. The
   Settings -> HUD/UI -> UI Scale percentage is applied on top of this, so a
   phone's doubled touch targets and a desktop player's 150% preference stack
   predictably instead of overwriting one another. */
static float hud_ui_base_scale(void) {
#if defined(OS_IOS)
        /* Every iOS device is a high-DPI Retina display, and with HIGHDPI the
           drawable is full native resolution, so the microui menus (serverlist,
           settings, demos) render tiny at 1.0. Double them. */
        return 2.0F;
#elif defined(__ANDROID__)
        /* Enlarge touch targets on physically small, high-resolution screens.
           Cached against the window size; the UI Scale percentage is applied by
           hud_ui_scale() below, so this cache never has to know about it. */
        static float cached_scale = 0.0F;
        static int cached_w = 0, cached_h = 0;
        if(cached_scale > 0.0F && settings.window_width == cached_w && settings.window_height == cached_h)
                return cached_scale;
        int big = settings.window_width > settings.window_height
                ? settings.window_width : settings.window_height;
        cached_scale = (big >= 1920) ? 2.0F : 1.0F;
        cached_w = settings.window_width;
        cached_h = settings.window_height;
        return cached_scale;
#else
        return 1.0F;
#endif
}

/* Menu UI scale: platform baseline times the player's UI Scale preference.
   Read live every frame so a committed change shows on the next frame without
   reopening the menu; the values are clamped here as well because configs
   written by other builds (or a zeroed test harness) must never produce a
   zero-sized UI. */
float hud_ui_scale(void) {
        int pct = settings.ui_scale;
        if(pct < 100 || pct > 200)
                pct = 125;
        return hud_ui_base_scale() * ((float)pct / 100.0F);
}

static int mu_text_height(mu_Font font) {
        /* Integer font sizes only: every step is a new glyph atlas, so the
           presets in config.c land on clean pixel heights instead of asking
           for a fresh atlas at every intermediate percentage. */
        return (int)(16.F * hud_ui_scale() + 0.5F);
}

/* A fixed menu dimension (a sidebar, a label column, a dialog) in UI points.
   Layouts that already fill or take a fraction of the panel need no help;
   these are the constants that would otherwise stay 160 px wide while the
   text beside them doubled. */
static int hud_ui_len(float value) {
        return (int)(value * hud_ui_scale() + 0.5F);
}

/* microui asks for text widths one substring at a time; these bound the
   temporary buffers so a caller cannot size them. */
#define MU_TEXT_MEASURE_MAX 512
#define MU_SKINS_PREVIEW_COLS_MAX 16

static int mu_text_width(mu_Font font, const char* text, int len) {
        if(len <= 0) {
                return ceil(font_length(mu_text_height(font), (char*)text));
        } else {
                /* microui measures substrings; a VLA here let the caller's
                   length decide the stack usage. Clamp instead. */
                char tmp[MU_TEXT_MEASURE_MAX];
                int n = len < MU_TEXT_MEASURE_MAX - 1 ? len : MU_TEXT_MEASURE_MAX - 1;
                memcpy(tmp, text, (size_t)n);
                tmp[n] = 0;
                return ceil(font_length(mu_text_height(font), tmp));
        }
}

static void mu_text_color(mu_Context* ctx, int red, int green, int blue) {
        ctx->style->colors[MU_COLOR_TEXT] = mu_color(red, green, blue, 255);
}

static void mu_text_color_default(mu_Context* ctx) {
        ctx->style->colors[MU_COLOR_TEXT] = mu_color(230, 230, 230, 255);
}

static mu_Color mu_accent_color(float m, int a) {
        int r, g, b;
        hud_accent_rgb(&r, &g, &b);
        return mu_color(
                max(0, min(255, r * m)),
                max(0, min(255, g * m)),
                max(0, min(255, b * m)),
                a
        );
}

static void mu_text_accent_color(mu_Context* ctx, float m) {
        mu_Color color = mu_accent_color(m, 255);
        mu_text_color(ctx, color.r, color.g, color.b);
}

/* --- Focus-driven soft-keyboard (IME) management -------------------------
   Calling window_textinput(1) unconditionally on screen init pops the
   Android soft keyboard whenever a menu merely opens, and starting/stopping
   the IME on every hud transition is expensive and crash-prone. Instead,
   textboxes report whether they hold microui focus each frame, and the IME
   is toggled only on actual focus transitions (i.e. when the user taps the
   field). The in-game chat keeps managing window_textinput() itself;
   hud_ime_update() backs off whenever the active hud has no microui
   context. */
static int hud_ime_focus_frame = 0;

static int hud_textbox(mu_Context* ctx, char* buf, int bufsz, int opt) {
        /* mu_textbox_ex derives its id from the buffer pointer value; computing
           it the same way here lets us know if this textbox holds focus */
        mu_Id id = mu_get_id(ctx, &buf, sizeof(buf));
        int res = mu_textbox_ex(ctx, buf, bufsz, opt);
        if(ctx->focus == id)
                hud_ime_focus_frame = 1;
        return res;
}

void hud_ime_update() {
        static int ime_active = -1;
        if(!hud_active->ctx) {
                ime_active = -1; /* ingame: chat code owns window_textinput() */
                return;
        }
        if(hud_ime_focus_frame != ime_active) {
                window_textinput(hud_ime_focus_frame);
                ime_active = hud_ime_focus_frame;
        }
        hud_ime_focus_frame = 0;
}

static void hud_refresh_accent_style(mu_Context* ctx) {
        if(!ctx) return;
        ctx->style->colors[MU_COLOR_BASE] = mu_accent_color(0.3F, 255);
        ctx->style->colors[MU_COLOR_BORDER] = mu_accent_color(0.8F, 255);
        ctx->style->colors[MU_COLOR_BUTTON] = mu_accent_color(0.3F, 255);
        ctx->style->colors[MU_COLOR_BUTTONHOVER] = mu_accent_color(0.55F, 255);
        ctx->style->colors[MU_COLOR_BUTTONFOCUS] = mu_accent_color(0.72F, 255);
        ctx->style->colors[MU_COLOR_BASEFOCUS] = mu_accent_color(0.5F, 255);
        ctx->style->colors[MU_COLOR_BASEHOVER] = mu_accent_color(0.4F, 255);
        ctx->style->colors[MU_COLOR_PANELBG] = mu_accent_color(0.1F, 192);
        ctx->style->colors[MU_COLOR_WINDOWBG] = mu_accent_color(0.1F, 192);
        ctx->style->colors[MU_COLOR_TITLEBG] = mu_accent_color(0.8F, 255);
        ctx->style->colors[MU_COLOR_SCROLLTHUMB] = mu_accent_color(0.5F, 255);
        ctx->style->colors[MU_COLOR_SCROLLBASE] = mu_accent_color(0.05F, 255);
}

static void hud_settings_commit(void);
static void hud_macros_commit(void);

void hud_change(struct hud* new) {
        int entering = hud_active != new;
        /* A drag can be interrupted by Escape or navigation before mouse-up. */
        if(hud_active == &hud_settings && new != &hud_settings)
                hud_settings_commit();
        if(hud_active == &hud_macros && new != &hud_macros)
                hud_macros_commit();
        config_key_reset_togglestates();
        hud_active = new;

        if(hud_active->ctx) {
                if(new == &hud_settings)
                        mu_init_keep_treenodes(hud_active->ctx);
                else
                        mu_init(hud_active->ctx);
                hud_active->ctx->smooth_scroll = new != &hud_chatlog;
                hud_active->ctx->entrance_active = entering && !settings.ui_reduced_motion;
                hud_active->ctx->entrance_start = window_time();
                hud_active->ctx->text_width = mu_text_width;
                hud_active->ctx->text_height = mu_text_height;
                hud_active->ctx->get_clipboard = window_clipboard;
                hud_active->ctx->set_clipboard = window_setclipboard;
                hud_refresh_accent_style(hud_active->ctx);
        }

        if(hud_active->init)
                hud_active->init();
}

/* Presentation-only motion. Layout and hit testing always use resting bounds. */
static void hud_entrance(mu_Context* ctx, float delay, float duration, float travel, float alpha) {
        if(ctx->entrance_active)
                mu_paint_motion(ctx, ctx->time - ctx->entrance_start, delay, duration,
                                travel * hud_ui_scale(), alpha);
        else
                mu_paint_reset(ctx);
}

static void hud_settings_row_motion(mu_Context* ctx, int row, mu_Id section) {
        if(ctx->local_active && (ctx->local_id == 0 || ctx->local_id == section))
                mu_paint_motion(ctx, ctx->time - ctx->local_start, 0.0F, 0.135F,
                                5.0F * hud_ui_scale(), 0.70F);
        else
                hud_entrance(ctx, 0.036F + 0.012F * min(row / 2, 4), 0.155F, 8.0F, 0.55F);
}

/*          HUD_INGAME START           */

static float hud_ingame_touch_x = 0.0F;
static float hud_ingame_touch_y = 0.0F;
static void* demo_scrub_finger = NULL;
static float demo_scrub_target = 0.0f;

int screen_current = SCREEN_NONE;
int show_exit = 0;
int show_update_popup = 0;
static char latest_ver[32];

/* Multi-line chat input: cursor offset into chat[0][0] in bytes, plus
   wrapping helpers. Buffer remains a single string (newlines never get
   stored), but the field can wrap onto up to CHAT_INPUT_MAX_ROWS rows. */
#define CHAT_INPUT_MAX_ROWS 3
#define CHAT_INPUT_ROW_H 16.0F
int chat_cursor = 0;
int chat_input_rows = 1;
/* Selection: -1 = none. When set and != chat_cursor, range
   [min(anchor, cursor), max(anchor, cursor)) is the active selection. */
int chat_sel_anchor = -1;
static int chat_drag_active = 0;

static void chat_cursor_clamp(void) {
        int len = (int)strlen(chat[0][0]);
        if(chat_cursor < 0) chat_cursor = 0;
        if(chat_cursor > len) chat_cursor = len;
        if(chat_sel_anchor > len) chat_sel_anchor = len;
}

static int chat_sel_active(void) {
        return chat_sel_anchor >= 0 && chat_sel_anchor != chat_cursor;
}

static void chat_sel_clear(void) {
        chat_sel_anchor = -1;
}

static void chat_sel_range(int* lo, int* hi) {
        int a = chat_sel_anchor, b = chat_cursor;
        if(a < 0) { *lo = *hi = b; return; }
        if(a <= b) { *lo = a; *hi = b; } else { *lo = b; *hi = a; }
}

static int chat_sel_delete(void) {
        chat_cursor_clamp();
        if(!chat_sel_active()) return 0;
        int lo, hi;
        chat_sel_range(&lo, &hi);
        int len = (int)strlen(chat[0][0]);
        memmove(chat[0][0] + lo, chat[0][0] + hi, len - hi + 1);
        chat_cursor = lo;
        chat_sel_clear();
        return 1;
}

static void chat_sel_copy_to_clipboard(void) {
        chat_cursor_clamp();
        if(!chat_sel_active()) return;
        int lo, hi;
        chat_sel_range(&lo, &hi);
        char buf[260];
        int n = hi - lo;
        if(n > (int)sizeof(buf) - 1) n = sizeof(buf) - 1;
        memcpy(buf, chat[0][0] + lo, n);
        buf[n] = 0;
        window_setclipboard(buf);
}

/* Move cursor; with shift held, extend selection (seeding anchor at the
   pre-move position if there was none). Without shift, drop selection. */
static void chat_cursor_move_with_shift(int new_cursor, int shift_held) {
        if(shift_held) {
                if(chat_sel_anchor < 0) chat_sel_anchor = chat_cursor;
        } else {
                chat_sel_clear();
        }
        chat_cursor = new_cursor;
}

static float hud_chat_row_h(void) {
        return CHAT_INPUT_ROW_H * hud_game_scale();
}

static float hud_chat_avail_w(void) {
        return (float)settings.window_width - (11.0F + 16.0F) * hud_game_scale();
}

static int chat_wrap(float available_w, int* row_starts, int* row_lens, int max_rows) {
        char* s = chat[0][0];
        int len = (int)strlen(s);
        if(len == 0) { row_starts[0] = 0; row_lens[0] = 0; return 1; }
        int rows = 0;
        int i = 0;
        char tmp[260];
        while(rows < max_rows) {
                int start = i;
                int last_break = -1;
                int hard_break = -1;
                int end = i;
                while(end < len) {
                        if(s[end] == '\n') { hard_break = end; break; }
                        int take = end - start + 1;
                        if(take >= (int)sizeof(tmp)) break;
                        memcpy(tmp, s + start, take);
                        tmp[take] = 0;
                        if(font_length(hud_chat_row_h(), tmp) > available_w) break;
                        if(s[end] == ' ') last_break = end;
                        end++;
                }
                if(hard_break >= 0) {
                        row_starts[rows] = start;
                        row_lens[rows] = hard_break - start;
                        rows++;
                        i = hard_break + 1;
                        if(i > len) break;
                        continue;
                }
                if(end >= len) {
                        row_starts[rows] = start;
                        row_lens[rows] = end - start;
                        rows++;
                        break;
                }
                int cut = (last_break > start) ? last_break + 1 : end;
                if(cut <= start) cut = start + 1;
                row_starts[rows] = start;
                row_lens[rows] = cut - start;
                rows++;
                i = cut;
        }
        return rows;
}

static void chat_cursor_to_rowcol(const int* row_starts, const int* row_lens, int rows,
                                                                  int* out_row, int* out_col) {
        for(int r = 0; r < rows; r++) {
                int s = row_starts[r];
                int e = s + row_lens[r];
                if((chat_cursor >= s && chat_cursor < e) || (r == rows - 1 && chat_cursor >= s)) {
                        *out_row = r; *out_col = chat_cursor - s; return;
                }
        }
        *out_row = rows - 1; *out_col = row_lens[rows - 1];
}

/* Map a screen-pixel mouse position (top-left origin) to a byte offset
   in chat[0][0]. Returns -1 if outside the chat input area. */
static int chat_input_offset_at(double sx_pixel, double sy_pixel) {
        float sx = (float)sx_pixel;
        float sy = (float)settings.window_height - (float)sy_pixel;
        float hs = hud_game_scale();
        float row_h = hud_chat_row_h();
        float avail_w = hud_chat_avail_w();
        int row_starts[CHAT_INPUT_MAX_ROWS], row_lens[CHAT_INPUT_MAX_ROWS];
        int rows = chat_wrap(avail_w, row_starts, row_lens, CHAT_INPUT_MAX_ROWS);

        float base_y = 69.0F * hs;
        float top_baseline = base_y + (rows - 1) * row_h;
        if(sy < base_y - row_h - 4.0F * hs || sy > top_baseline + 4.0F * hs) return -1;
        if(sx < 3.0F * hs || sx > 11.0F * hs + avail_w + 5.0F * hs) return -1;

        int picked = 0;
        for(int r = 0; r < rows; r++) {
                float baseline = base_y + (rows - 1 - r) * row_h;
                if(sy <= baseline + 4.0F * hs) picked = r;
        }

        int n = row_lens[picked];
        char tmp[260];
        if(n >= (int)sizeof(tmp)) n = (int)sizeof(tmp) - 1;
        memcpy(tmp, chat[0][0] + row_starts[picked], n);
        tmp[n] = 0;

        float rel_x = sx - 11.0F * hs;
        if(rel_x <= 0.0F) return row_starts[picked];

        int best = 0;
        float best_diff = 1e9F;
        char acc[260];
        for(int i = 0; i <= n; i++) {
                memcpy(acc, tmp, i);
                acc[i] = 0;
                float w = font_length(row_h, acc);
                float d = fabsf(w - rel_x);
                if(d < best_diff) { best_diff = d; best = i; }
        }
        int off = row_starts[picked] + best;
        int len = (int)strlen(chat[0][0]);
        if(off > len) off = len;
        while(off > 0 && ((unsigned char)chat[0][0][off] & 0xC0) == 0x80) off--;
        return off;
}

static int mouse_seed_pending = 1;
static void hud_colorpicker_close(int restore_cursor);

static int pie_attack_suppressed[2];
static int pie_key_down;
static float teamplay_last_tick;
static float join_displayed_progress;
static double join_progress_time = -1.0;

static void hud_ingame_init() {
        join_displayed_progress = 0.0F;
        join_progress_time = -1.0;
        pie_menu_close(false);
        pie_attack_suppressed[0] = pie_attack_suppressed[1] = 0;
        pie_key_down = 0;
        teamplay_last_tick = game_time();
        teamplay_overlay_hold(false);
        hud_colorpicker_close(0); /* never come back to a half-open picker */
        window_textinput(0);
        chat_input_mode = CHAT_NO_INPUT;
        window_mousemode(WINDOW_CURSOR_DISABLED);
        mouse_seed_pending = 1;
}

struct player_table {
        unsigned char id;
        unsigned int score;
};

static int playertable_sort(const void* a, const void* b) {
        struct player_table* aa = (struct player_table*)a;
        struct player_table* bb = (struct player_table*)b;
        return bb->score - aa->score;
}

static int scoreboard_scroll_offset = 0;
static int scoreboard_scroll_max = 0;
static float scoreboard_scroll_accum = 0.0F;

static int scoreboard_is_open(void) {
        return (chat_input_mode == CHAT_NO_INPUT && window_key_down(WINDOW_KEY_TAB))
               || camera_mode == CAMERAMODE_SELECTION;
}

/* Draw a genuinely solid HUD rectangle. Fixed-function rendering can inherit
   a bound font/UI texture from an earlier draw; texture_draw_empty() is also
   used by texture_draw() and therefore deliberately does not change that
   state itself. Keep the untextured state change local to scoreboard framing. */
static void scoreboard_draw_solid_rect(float x, float top, float width, float height) {
        if(width <= 0.0F || height <= 0.0F)
                return;
#ifndef OPENGL_CORE
#ifdef OPENGL_ES
        if(gles_version < 2)
#endif
                glDisable(GL_TEXTURE_2D);
#endif
        texture_draw_empty(x, top, width, height);
}

/* Draw only the requested frame: no per-row rectangles or horizontal row
   separators. The border stays inside the supplied rectangle so the calculated
   scoreboard bounds and scroll clipping remain unchanged. */
static void scoreboard_draw_box_outline(float x, float top, float width, float height) {
        if(width <= 0.0F || height <= 0.0F)
                return;
        glColor4f(0.0F, 0.0F, 0.0F, 1.0F);
        scoreboard_draw_solid_rect(x, top, width, SCOREBOARD_BORDER_WIDTH);
        scoreboard_draw_solid_rect(x, top - height + SCOREBOARD_BORDER_WIDTH,
                                   width, SCOREBOARD_BORDER_WIDTH);
        scoreboard_draw_solid_rect(x, top, SCOREBOARD_BORDER_WIDTH, height);
        scoreboard_draw_solid_rect(x + width - SCOREBOARD_BORDER_WIDTH, top,
                                   SCOREBOARD_BORDER_WIDTH, height);
}

static void hud_ingame_render3D() {
        glDepthRange(0.0F, 0.05F);

        matrix_identity(matrix_projection);
        matrix_perspective(matrix_projection, CAMERA_DEFAULT_FOV,
                                           ((float)settings.window_width) / ((float)settings.window_height), 0.1F, 128.0F);
        matrix_identity(matrix_view);
        matrix_upload_p();

        if(!network_map_transfer) {
                if(camera_mode == CAMERAMODE_FPS && players[local_player_id].items_show) {
                        players[local_player_id].input.buttons.rmb = 0;

                        /* Compact tool-switch overlay: keep the same four-item
                           presentation and selected-item emphasis, but render the
                           entire row at half scale and half spacing. Its baseline
                           is placed close to the lower edge of the view instead of
                           floating below screen centre. */
                        const float tool_overlay_scale = 0.5F;
                        const float tool_overlay_x = -1.125F;
                        const float tool_overlay_y = -3.15F;
                        const float tool_overlay_spacing = 0.75F;

                        matrix_identity(matrix_model);
                        matrix_translate(matrix_model, tool_overlay_x, tool_overlay_y, -6.0F);
                        matrix_rotate(matrix_model, window_time() * 57.4F, 0.0F, 1.0F, 0.0F);
                        matrix_translate(matrix_model, (model_spade.xpiv - model_spade.xsiz / 2) * 0.05F,
                                                         (model_spade.zpiv - model_spade.zsiz / 2) * 0.05F,
                                                         (model_spade.ypiv - model_spade.ysiz / 2) * 0.05F);
                        matrix_scale3(matrix_model, tool_overlay_scale);
                        if(players[local_player_id].held_item == TOOL_SPADE) {
                                matrix_scale(matrix_model, 1.5F, 1.5F, 1.5F);
                        }
                        matrix_upload();
                        kv6_render(&model_spade, players[local_player_id].team);

                        if(local_player_blocks > 0) {
                                matrix_identity(matrix_model);
                                matrix_translate(matrix_model, tool_overlay_x, tool_overlay_y, -6.0F);
                                matrix_translate(matrix_model, tool_overlay_spacing, 0.0F, 0.0F);
                                matrix_rotate(matrix_model, window_time() * 57.4F, 0.0F, 1.0F, 0.0F);
                                matrix_translate(matrix_model, (model_block.xpiv - model_block.xsiz / 2) * 0.05F,
                                                                 (model_block.zpiv - model_block.zsiz / 2) * 0.05F,
                                                                 (model_block.ypiv - model_block.ysiz / 2) * 0.05F);
                                matrix_scale3(matrix_model, tool_overlay_scale);
                                if(players[local_player_id].held_item == TOOL_BLOCK) {
                                        matrix_scale(matrix_model, 1.5F, 1.5F, 1.5F);
                                }
                                model_block.red = players[local_player_id].block.red / 255.0F;
                                model_block.green = players[local_player_id].block.green / 255.0F;
                                model_block.blue = players[local_player_id].block.blue / 255.0F;
                                matrix_upload();
                                kv6_render(&model_block, players[local_player_id].team);
                        }

                        if(local_player_ammo + local_player_ammo_reserved > 0) {
                                struct kv6_t* gun;
                                switch(players[local_player_id].weapon) {
                                        default:
                                        case WEAPON_RIFLE: gun = &model_semi; break;
                                        case WEAPON_SMG: gun = &model_smg; break;
                                        case WEAPON_SHOTGUN: gun = &model_shotgun; break;
                                }
                                matrix_identity(matrix_model);
                                matrix_translate(matrix_model, tool_overlay_x, tool_overlay_y, -6.0F);
                                matrix_translate(matrix_model, tool_overlay_spacing * 2.0F, 0.0F, 0.0F);
                                matrix_rotate(matrix_model, window_time() * 57.4F, 0.0F, 1.0F, 0.0F);
                                matrix_translate(matrix_model, (gun->xpiv - gun->xsiz / 2) * gun->scale, (gun->zpiv - gun->zsiz / 2) * gun->scale,
                                                                 (gun->ypiv - gun->ysiz / 2) * gun->scale);
                                matrix_scale3(matrix_model, tool_overlay_scale);
                                if(players[local_player_id].held_item == TOOL_GUN) {
                                        matrix_scale(matrix_model, 1.5F, 1.5F, 1.5F);
                                }
                                matrix_upload();
                                kv6_render(gun, players[local_player_id].team);
                        }

                        if(local_player_grenades > 0) {
                                matrix_identity(matrix_model);
                                matrix_translate(matrix_model, tool_overlay_x, tool_overlay_y, -6.0F);
                                matrix_translate(matrix_model, tool_overlay_spacing * 3.0F, 0.0F, 0.0F);
                                matrix_rotate(matrix_model, window_time() * 57.4F, 0.0F, 1.0F, 0.0F);
                                matrix_translate(matrix_model, (model_grenade.xpiv - model_grenade.xsiz / 2) * model_grenade.scale,
                                                                 (model_grenade.zpiv - model_grenade.zsiz / 2) * model_grenade.scale,
                                                                 (model_grenade.ypiv - model_grenade.ysiz / 2) * model_grenade.scale);
                                matrix_scale3(matrix_model, tool_overlay_scale);
                                if(players[local_player_id].held_item == TOOL_GRENADE) {
                                        matrix_scale(matrix_model, 1.5F, 1.5F, 1.5F);
                                }
                                matrix_upload();
                                kv6_render(&model_grenade, players[local_player_id].team);
                        }
                }

                if(screen_current == SCREEN_TEAM_SELECT) {
                        matrix_identity(matrix_model);
                        matrix_translate(matrix_model, -1.4F, -2.0F, -3.0F);
                        matrix_rotate(matrix_model, -90.0F + 22.5F, 0.0F, 1.0F, 0.0F);
                        matrix_upload();
                        struct Player p_hud;
                        memset(&p_hud, 0, sizeof(struct Player));
                        p_hud.spade_use_timer = FLT_MAX;
                        p_hud.input.keys.packed = 0;
                        p_hud.held_item = TOOL_SPADE;
                        p_hud.input.buttons.packed = 0;
                        p_hud.physics.eye.x = p_hud.pos.x = 0;
                        p_hud.physics.eye.y = p_hud.pos.y = 0;
                        p_hud.physics.eye.z = p_hud.pos.z = 0;
                        p_hud.physics.velocity.x = 0.0F;
                        p_hud.physics.velocity.y = 0.0F;
                        p_hud.physics.velocity.z = 0.0F;
                        p_hud.orientation.x = p_hud.orientation_smooth.x = 1.0F;
                        p_hud.orientation.y = p_hud.orientation_smooth.y = 0.0F;
                        p_hud.orientation.z = p_hud.orientation_smooth.z = 0.0F;
                        p_hud.alive = 1;

                        p_hud.team = TEAM_1;
                        player_render(&p_hud, PLAYERS_MAX);
                        matrix_identity(matrix_model);
                        matrix_translate(matrix_model, 1.4F, -2.0F, -3.0F);
                        matrix_rotate(matrix_model, -90.0F - 22.5F, 0.0F, 1.0F, 0.0F);
                        matrix_upload();
                        p_hud.team = TEAM_2;
                        player_render(&p_hud, PLAYERS_MAX);
                }

                if(screen_current == SCREEN_GUN_SELECT) {
                        int team = network_logged_in ? players[local_player_id].team : local_player_newteam;

                        matrix_identity(matrix_model);
                        matrix_translate(matrix_model, -1.5F, -1.25F, -3.25F);
                        matrix_rotate(matrix_model, window_time() * 90.0F, 0.0F, 1.0F, 0.0F);
                        matrix_translate(matrix_model, (model_semi.xpiv - model_semi.xsiz / 2.0F) * model_semi.scale,
                                                         (model_semi.zpiv - model_semi.zsiz / 2.0F) * model_semi.scale,
                                                         (model_semi.ypiv - model_semi.ysiz / 2.0F) * model_semi.scale);
                        matrix_upload();
                        kv6_render(&model_semi, team);

                        matrix_identity(matrix_model);
                        matrix_translate(matrix_model, 0.0F, -1.25F, -3.25F);
                        matrix_rotate(matrix_model, window_time() * 90.0F, 0.0F, 1.0F, 0.0F);
                        matrix_translate(matrix_model, (model_smg.xpiv - model_smg.xsiz / 2.0F) * model_smg.scale,
                                                         (model_smg.zpiv - model_smg.zsiz / 2.0F) * model_smg.scale,
                                                         (model_smg.ypiv - model_smg.ysiz / 2.0F) * model_smg.scale);
                        matrix_upload();
                        kv6_render(&model_smg, team);

                        matrix_identity(matrix_model);
                        matrix_translate(matrix_model, 1.5F, -1.25F, -3.25F);
                        matrix_rotate(matrix_model, window_time() * 90.0F, 0.0F, 1.0F, 0.0F);
                        matrix_translate(matrix_model, (model_shotgun.xpiv - model_shotgun.xsiz / 2.0F) * model_shotgun.scale,
                                                         (model_shotgun.zpiv - model_shotgun.zsiz / 2.0F) * model_shotgun.scale,
                                                         (model_shotgun.ypiv - model_shotgun.ysiz / 2.0F) * model_shotgun.scale);
                        matrix_upload();
                        kv6_render(&model_shotgun, team);
                }

                /* Objective icons: the tent of a territory in reach (TC)
                   and the intel this player is carrying (CTF). Both can be
                   active at once -- then they sit side by side, centred
                   above the capture bar. */
                struct objective_icon {
                        struct kv6_t* model;
                        unsigned char team;
                };
                struct objective_icon icons[2];
                int icon_count = 0;
                if(gamestate.gamemode_type == GAMEMODE_CTF) {
                        int held_team = 0;
                        if(players[local_player_id].team == TEAM_1
                           && TEAM_2_INTEL_HELD(gamestate.gamemode.ctf)
                           && gamestate.gamemode.ctf.team_2_intel_location.held.player_id == local_player_id)
                                held_team = TEAM_2;
                        else if(players[local_player_id].team == TEAM_2
                                && TEAM_1_INTEL_HELD(gamestate.gamemode.ctf)
                                && gamestate.gamemode.ctf.team_1_intel_location.held.player_id == local_player_id)
                                held_team = TEAM_1;
                        if(held_team)
                                icons[icon_count++] = (struct objective_icon) {
                                        &model_intel, (unsigned char) held_team
                                };
                }
                if(gamestate.gamemode_type == GAMEMODE_TC) {
                        for(int k = 0; k < gamestate.gamemode.tc.territory_count && icon_count < 2; k++) {
                                float dtx = gamestate.gamemode.tc.territory[k].x - players[local_player_id].pos.x;
                                float dty = (63.0F - gamestate.gamemode.tc.territory[k].z) - players[local_player_id].pos.y;
                                float dtz = gamestate.gamemode.tc.territory[k].y - players[local_player_id].pos.z;
                                float l = dtx * dtx + dty * dty + dtz * dtz;
                                if(l <= 20.0F * 20.0F) {
                                        icons[icon_count++] = (struct objective_icon) {
                                                &model_tent, (unsigned char) min(gamestate.gamemode.tc.territory[k].team, 2)
                                        };
                                        break;
                                }
                        }
                }
                if(icon_count > 0) {
                        /* One pixel per world unit at the icon distance: the
                           perspective projection uses the vertical FOV for
                           both axes (aspect cancels). */
                        float px_per_unit = (float)settings.window_height / objective_view_height();
                        float sc = objective_scalef();
                        float bar_x, bar_top, bar_w, bar_h;
                        objective_bar_rect(&bar_x, &bar_top, &bar_w, &bar_h);
                        float gap = 6.0F * sc;
                        float spacing = 14.0F * sc;
                        float widths[2] = {0.0F, 0.0F};
                        for(int i = 0; i < icon_count; i++)
                                widths[i] = icons[i].model->xsiz * icons[i].model->scale
                                        * OBJECTIVE_ICON_SCALE * px_per_unit;
                        float total = widths[0] + (icon_count > 1 ? spacing + widths[1] : 0.0F);
                        float cursor = settings.window_width * 0.5F - total * 0.5F;
                        for(int i = 0; i < icon_count; i++) {
                                struct kv6_t* model = icons[i].model;
                                float centre_x = cursor + widths[i] * 0.5F;
                                cursor += widths[i] + spacing;
                                /* Lowest point of the icon sits just above the bar. */
                                float world_y = objective_icon_world_y(model, bar_top + gap);
                                matrix_identity(matrix_model);
                                matrix_translate(matrix_model,
                                                 (centre_x - settings.window_width * 0.5F) / px_per_unit,
                                                 world_y,
                                                 -OBJECTIVE_ICON_DISTANCE);
                                matrix_rotate(matrix_model, window_time() * 90.0F, 0.0F, 1.0F, 0.0F);
                                matrix_scale3(matrix_model, OBJECTIVE_ICON_SCALE);
                                /* Put the model's bounding-box centre on the rotation
                                   axis (kv6: x, depth y, vertical z) so the spinning
                                   icon neither wobbles nor drifts off the bar's
                                   centre. The offsets are in the model's scaled
                                   units, after kv6_render's pivot translate. */
                                matrix_translate(matrix_model,
                                                 -(model->xsiz * 0.5F - model->xpiv) * model->scale,
                                                 -(model->zsiz * 0.5F - model->zpiv) * model->scale,
                                                 -(model->ysiz * 0.5F - model->ypiv) * model->scale);
                                matrix_upload();
                                kv6_render(model, icons[i].team);
                        }
                }
        }
}

static void hud_ingame_keyboard(int key, int action, int mods, int internal);

static int hud_ingame_onscreencontrol(int index, char* str, int activate) {
        if(chat_input_mode == CHAT_NO_INPUT) {
                if(show_exit) {
                        switch(index) {
                                case 0:
                                        if(str)
                                                strcpy(str, "Yes");
                                        if(activate == 0)
                                                hud_ingame_keyboard(WINDOW_KEY_YES, WINDOW_RELEASE, 0, 0);
                                        if(activate == 1)
                                                hud_ingame_keyboard(WINDOW_KEY_YES, WINDOW_PRESS, 0, 0);
                                        return 1;
                                case 1:
                                        if(str)
                                                strcpy(str, "No");
                                        if(activate == 0)
                                                hud_ingame_keyboard(WINDOW_KEY_NO, WINDOW_RELEASE, 0, 0);
                                        if(activate == 1)
                                                hud_ingame_keyboard(WINDOW_KEY_NO, WINDOW_PRESS, 0, 0);
                                        return 1;
                        }
                } else {
                        if(!network_connected || network_logged_in || demo_is_playing()) {
                                /* Demo playback only needs the spectator controls
                                   (LMB/RMB/Cam + Jump/Crouch). The top row would
                                   just overlap the seek bar and do nothing. */
                                if(demo_is_playing() && index <= 6)
                                        return 0;
                                switch(index) {
                                        case 0:
                                                if(str)
                                                        strcpy(str, "G-Chat");
                                                if(activate == 0)
                                                        hud_ingame_keyboard(WINDOW_KEY_CHAT, WINDOW_RELEASE, 0, 0);
                                                if(activate == 1)
                                                        hud_ingame_keyboard(WINDOW_KEY_CHAT, WINDOW_PRESS, 0, 0);
                                                return 1;
                                        case 1:
                                                if(str)
                                                        strcpy(str, "T-Chat");
                                                if(activate == 0)
                                                        hud_ingame_keyboard(WINDOW_KEY_YES, WINDOW_RELEASE, 0, 0);
                                                if(activate == 1)
                                                        hud_ingame_keyboard(WINDOW_KEY_YES, WINDOW_PRESS, 0, 0);
                                                return 1;
                                        case 2:
                                                if(str)
                                                        strcpy(str, "Score");
                                                /* A touch tap is press+release in quick succession, so the
                                                   hold-to-view scoreboard would only flash for a frame.
                                                   Toggle it instead: each tap flips TAB held/released. */
                                                if(activate == 1) {
                                                        static int score_held = 0;
                                                        score_held = !score_held;
                                                        keys(hud_window, WINDOW_KEY_TAB, 0,
                                                                 score_held ? WINDOW_PRESS : WINDOW_RELEASE, 0);
                                                }
                                                return 1;
                                        case 3:
                                                if(str)
                                                        strcpy(str, "Team");
                                                if(activate == 0)
                                                        hud_ingame_keyboard(WINDOW_KEY_CHANGETEAM, WINDOW_RELEASE, 0, 0);
                                                if(activate == 1)
                                                        hud_ingame_keyboard(WINDOW_KEY_CHANGETEAM, WINDOW_PRESS, 0, 0);
                                                return 1;
                                        case 4:
                                                if(str)
                                                        strcpy(str, "Weapon");
                                                if(activate == 0)
                                                        hud_ingame_keyboard(WINDOW_KEY_CHANGEWEAPON, WINDOW_RELEASE, 0, 0);
                                                if(activate == 1)
                                                        hud_ingame_keyboard(WINDOW_KEY_CHANGEWEAPON, WINDOW_PRESS, 0, 0);
                                                return 1;
                                        case 5:
                                                if(str)
                                                        strcpy(str, "Network");
                                                if(activate == 0)
                                                        keys(hud_window, WINDOW_KEY_NETWORKSTATS, 0, WINDOW_RELEASE, 0);
                                                if(activate == 1)
                                                        keys(hud_window, WINDOW_KEY_NETWORKSTATS, 0, WINDOW_PRESS, 0);
                                                return 1;
                                        case 6:
                                                if(str)
                                                        strcpy(str, "Tool");
                                                if(activate == 1)
                                                        mouse_scroll(hud_window, 0, -1);
                                                return 1;
                                        case 7:
#if defined(OS_IOS)
                                                /* iOS has no hardware back button the way Android does, so
                                                   surface Escape as an on-screen "Menu" button: it opens/closes
                                                   the in-game exit menu, exactly like pressing Esc on desktop.
                                                   Rightmost slot keeps indices 0-6 (and their touch zones)
                                                   untouched.
                                                   Route through hud_ingame_keyboard, NOT keys(): the exit menu
                                                   toggle (`show_exit ^= 1`) lives in the hud's keyboard
                                                   callback (~hud.c:3097). keys() only sets
                                                   window_pressed_keys[ESCAPE], which nothing polls — so the
                                                   v12 version of this case appeared to do nothing. The other
                                                   menu-opening buttons (Team case 3, Weapon case 4) use the
                                                   same hud_ingame_keyboard path for the same reason. */
                                                if(str)
                                                        strcpy(str, "Menu");
                                                if(activate == 0)
                                                        hud_ingame_keyboard(WINDOW_KEY_ESCAPE, WINDOW_RELEASE, 0, 0);
                                                if(activate == 1)
                                                        hud_ingame_keyboard(WINDOW_KEY_ESCAPE, WINDOW_PRESS, 0, 0);
                                                return 1;
#else
                                                return 0;
#endif
                                        case 64:
                                                if(str)
                                                        strcpy(str, "LMB");
                                                if(activate == 0)
                                                        mouse_click(hud_window, WINDOW_MOUSE_LMB, WINDOW_RELEASE, 0);
                                                if(activate == 1)
                                                        mouse_click(hud_window, WINDOW_MOUSE_LMB, WINDOW_PRESS, 0);
                                                return 1;
                                        case 65:
                                                if(str)
                                                        strcpy(str, "RMB");
                                                if(activate == 0)
                                                        mouse_click(hud_window, WINDOW_MOUSE_RMB, WINDOW_RELEASE, 0);
                                                if(activate == 1)
                                                        mouse_click(hud_window, WINDOW_MOUSE_RMB, WINDOW_PRESS, 0);
                                                return 1;
                                        /* Jump/Crouch buttons below the left joystick. These poke
                                           window_pressed_keys directly (like the joystick does for
                                           movement) instead of synthesizing key events: the camera
                                           controller polls the pressed state every frame, which
                                           gives correct hold semantics for swimming up and for
                                           staying crouched. */
                                        case 66:
                                                if(str)
                                                        strcpy(str, "Jump");
                                                if(activate == 0)
                                                        window_pressed_keys[WINDOW_KEY_SPACE] = 0;
                                                if(activate == 1)
                                                        window_pressed_keys[WINDOW_KEY_SPACE] = 1;
                                                return 1;
                                        case 67:
                                                if(str)
                                                        strcpy(str, "Crouch");
                                                if(activate == 0)
                                                        window_pressed_keys[WINDOW_KEY_CROUCH] = 0;
                                                if(activate == 1)
                                                        window_pressed_keys[WINDOW_KEY_CROUCH] = 1;
                                                return 1;
                                        /* Spectator free-camera toggle (touch has no keyboard key
                                           for WINDOW_KEY_SWITCH_CAMERA). PRESS only; the handler
                                           toggles on PRESS. */
                                        case 68:
                                                if(camera_mode != CAMERAMODE_SPECTATOR)
                                                        return 0;
                                                if(str)
                                                        strcpy(str, "Cam");
                                                if(activate == 1)
                                                        cameracontroller_bodyview_mode = !cameracontroller_bodyview_mode;
                                                return 1;
                                }
                        }
                }
        } else {
                switch(index) {
                        case 0:
                                if(str)
                                        strcpy(str, "Send");
                                if(activate == 0)
                                        hud_ingame_keyboard(WINDOW_KEY_ENTER, WINDOW_RELEASE, 0, 0);
                                if(activate == 1)
                                        hud_ingame_keyboard(WINDOW_KEY_ENTER, WINDOW_PRESS, 0, 0);
                                return 1;
                        case 1:
                                if(str)
                                        strcpy(str, "Close");
                                if(activate == 0)
                                        hud_ingame_keyboard(WINDOW_KEY_ESCAPE, WINDOW_RELEASE, 0, 0);
                                if(activate == 1)
                                        hud_ingame_keyboard(WINDOW_KEY_ESCAPE, WINDOW_PRESS, 0, 0);
                                return 1;
                        case 2:
#if defined(OS_IOS)
                                /* iOS's software keyboard overlays the bottom of the screen and
                                   hides the chat history, with no built-in dismiss button (unlike
                                   Android's keyboard down-arrow). This toggle hides the keyboard
                                   WITHOUT leaving chat mode, so the player can read back the last
                                   messages, then tap again to bring the keyboard back and type.
                                   Label tracks the current state. Fires on TOUCH_DOWN only. */
                                if(str)
                                        strcpy(str, window_textinput_active() ? "Hide KB" : "Show KB");
                                if(activate == 1)
                                        window_textinput(window_textinput_active() ? 0 : 1);
                                return 1;
#else
                                return 0;
#endif
                }
        }
        return 0;
}

/* The in-game menu backdrop: one flat wash of the accent colour over the
   whole window. This is for the in-game MENUS (the pause menu, the colour
   picker, ...), NOT for the map-loading screen: the loading screen wears the
   current wallpaper, like the other screens do. */
static inline void hud_ingame_backdrop(void) {
        mu_Color color = mu_accent_color(0.15F, 1.F);
        glColor3ub(color.r, color.g, color.b);
        texture_draw_empty(0, settings.window_height, settings.window_width, settings.window_height);
}

/* The current wallpaper: the picture every screen wears. It is picked once at
   startup from png/bg (texture_get_random_bg()), so a wallpaper the user
   dropped into png/bg is the one that is shown here. */
static inline void hud_menu_backdrop(void) {
        glColor3f(0.5F, 0.5F, 0.5F);
        texture_draw(&texture_ui_bg,
                0.0F,
                settings.window_height,
                settings.window_width,
                settings.window_height);
}

/* REMARK - THE LOADING SCREEN'S BACKDROP (read this before changing it):
   The map-loading screen wears the CURRENT WALLPAPER - the same picture the
   menu wears (hud_menu_backdrop() above: the image picked from png/bg at
   startup, which is the user's own wallpaper when they supplied one). The
   game supports custom wallpapers (see README, "Dynamic Wallpapers"), so
   this MUST NOT be replaced by a flat black or a fixed grey wash: a
   plain-black custom wallpaper has to stay plain black, and a colourful one
   has to be the colour the user chose.

   It is drawn HERE, unconditionally, and not borrowed from
   hud_common_render() behind a `network_connected` test. That test made the
   loading screen show one background while connected and another while not,
   so a map transfer that raced a disconnect (or a join cancelled with
   Escape) changed the backdrop under the loading bar.

   DO NOT make it conditional on the connection state, DO NOT replace the
   wallpaper with a flat colour, and DO NOT let the loading screen fall
   through to the in-game accent wash. */
static inline void hud_loading_backdrop(void) {
        hud_menu_backdrop();
}

/* Everything the common render draws that is not a backdrop. The backdrop
   itself is optional: the map-loading screen draws its own wallpaper first
   and then asks for the rest, so the wallpaper is not drawn twice and the
   update popup still ends up on top of it. */
static inline void hud_common_render_ex(mu_Context* ctx, int draw_backdrop) {
        /* RGB accents animate continuously, so refresh retained microui colors
           every frame rather than only when switching menus. */
        hud_refresh_accent_style(ctx);

        // Ingame menu
        if(network_connected) {
                if(draw_backdrop)
                        hud_ingame_backdrop();
                return;
        }

        if(draw_backdrop)
                hud_menu_backdrop();

#ifdef JENKINS_BUILD
        if(show_update_popup) {
                int up_w = hud_ui_len(350.0F);
                int up_h = hud_ui_len(155.0F);
                if(mu_begin_window_ex(ctx, "New KyroSpades version available", mu_rect(0, 0, up_w, up_h),
                                      MU_OPT_HOLDFOCUS | MU_OPT_NORESIZE | MU_OPT_NOCLOSE)) {
                mu_Container* cnt = mu_get_current_container(ctx);
                mu_bring_to_front(ctx, cnt);
                /* Centre the modal vertically and keep it on screen: at UI scale 200%
                   a fixed top offset pushed it below the window, where the
                   hold-focus window could neither be seen nor dismissed. */
                int up_y = (settings.window_height - up_h) / 2;
                if(up_y < 0) up_y = 0;
                cnt->rect = mu_rect((settings.window_width - up_w) / 2, up_y, up_w, up_h);
                mu_layout_row(ctx, 1, (int[]) {-1}, -ctx->text_height(ctx->style->font) * 1.75F);

                char msg[1024];
                int diff = atoi(latest_ver) - atoi(JENKINS_BUILD);
                snprintf(msg, 1023, "Your client version (%s) is %i version%s behind.\n"
                                                        "Visit butter.penguins.win/download to update to the latest version (%s).",
                                 JENKINS_BUILD, diff, diff != 1 ? "s": "", latest_ver);
                mu_text(ctx, msg);
                int A = ctx->text_width(ctx->style->font, "Later", 0) * 1.6F;
                mu_layout_row(ctx, 2, (int[]) {-A, -1}, 0);
                if(mu_button(ctx, "Go to website"))
                        file_url("https://butter.penguins.win/download");
                if(mu_button(ctx, "Later")) {
                        show_update_popup = 0;
                }

                mu_end_window(ctx);
                }
        }
#endif
}

/* The normal entry point: backdrop and all. */
static inline void hud_common_render(mu_Context* ctx) {
        hud_common_render_ex(ctx, 1);
}

static inline void hud_texture_draw(struct texture* t, float x, float y, float w, float h) {
        if(settings.hud_shadows) {
                texture_draw_shadow(t, x, y, w, h);
        } else {
                texture_draw(t, x, y, w, h);
        }
}

static inline void hud_font_render(float x, float y, float h, char* text, float a) {
        if(settings.hud_shadows) {
                font_render_shadow(x, y, h, text, a);
        } else {
                font_render(x, y, h, text);
        }
}

static inline void hud_font_render_outlined(float x, float y, float h, char* text, float a) {
        font_render_outlined(x, y, h, text, a);
}

static inline void hud_font_render_centered(float x, float y, float h, char* text, float a) {
        if(settings.hud_shadows) {
                font_centered_shadow(x, y, h, text, a);
        } else {
                font_centered(x, y, h, text);
        }
}

static void hud_healthbar_color(float health, float* r, float* g, float* b) {
        /* Full -> green; 85..75 -> yellow; 75..50 -> orange;
           50..30 -> red. Interpolate inside each band so color changes are
           smooth rather than jumping at the thresholds. */
        const float green[3]  = {0.20F, 0.86F, 0.29F};
        const float yellow[3] = {0.95F, 0.86F, 0.12F};
        const float orange[3] = {1.00F, 0.48F, 0.06F};
        const float redc[3]   = {0.95F, 0.08F, 0.06F};
        const float* from;
        const float* to;
        float t;

        if(health >= 85.0F) {
                from = to = green;
                t = 0.0F;
        } else if(health >= 75.0F) {
                from = green; to = yellow;
                t = (85.0F - health) / 10.0F;
        } else if(health >= 50.0F) {
                from = yellow; to = orange;
                t = (75.0F - health) / 25.0F;
        } else if(health >= 30.0F) {
                from = orange; to = redc;
                t = (50.0F - health) / 20.0F;
        } else {
                /* Below 30 HP, pulse from dark red to bright red. */
                float pulse = 0.55F + 0.45F * (sinf((float)window_time() * 12.0F) * 0.5F + 0.5F);
                *r = redc[0] * pulse;
                *g = redc[1] * pulse;
                *b = redc[2] * pulse;
                return;
        }

        *r = from[0] + (to[0] - from[0]) * t;
        *g = from[1] + (to[1] - from[1]) * t;
        *b = from[2] + (to[2] - from[2]) * t;
}

static void hud_healthbar_render(int health) {
        static float displayed_health = 100.0F;
        static double last_update = 0.0;
        static int initialized = 0;
        double now = window_time();
        float dt = last_update > 0.0 ? (float)(now - last_update) : 0.016F;
        last_update = now;
        if(dt < 0.0F) dt = 0.0F;
        if(dt > 0.1F) dt = 0.1F;

        float target = max(0, min(100, health));
        if(!initialized) {
                displayed_health = target;
                initialized = 1;
        } else {
                /* Exponential response is frame-rate independent. Damage drains
                   smoothly while healing fills a little faster. */
                float rate = target < displayed_health ? 9.0F : 12.0F;
                float blend = 1.0F - expf(-rate * dt);
                displayed_health += (target - displayed_health) * blend;
                if(fabsf(target - displayed_health) < 0.05F)
                        displayed_health = target;
        }

        float hs = g_hud_game_scale;
        const float bar_x = 8.0F * hs;
        const float bar_top = 22.0F * hs;
        const float bar_w = 160.0F * hs;
        const float bar_h = 12.0F * hs;
        float fill_w = bar_w * displayed_health / 100.0F;
        float r, g, b;
        hud_healthbar_color(displayed_health, &r, &g, &b);

        /* Border flashes too at critical health, making the warning visible
           even when only a very small portion of the bar remains. */
        if(displayed_health < 30.0F)
                glColor3f(r, 0.02F, 0.02F);
        else
                glColor3ub(12, 12, 12);
        texture_draw_empty(bar_x - 2.0F, bar_top + 2.0F, bar_w + 4.0F, bar_h + 4.0F);

        glColor3ub(35, 35, 40);
        texture_draw_empty(bar_x, bar_top, bar_w, bar_h);

        if(fill_w > 0.0F) {
                glColor3f(r, g, b);
                texture_draw_empty(bar_x, bar_top, fill_w, bar_h);
                /* A slim highlight gives the otherwise flat bar some depth. */
                glColor3f(min(1.0F, r + 0.20F), min(1.0F, g + 0.20F), min(1.0F, b + 0.20F));
                texture_draw_empty(bar_x, bar_top, fill_w, 2.0F * hs);
        }

        /* Twenty 5-HP partitions retain a detailed segmented look while the
           fill edge itself remains continuous and smoothly animated. */
        glColor3ub(10, 10, 12);
        for(int i = 1; i < 20; i++) {
                float x = bar_x + bar_w * i / 20.0F;
                texture_draw_empty(x, bar_top, 1.0F * hs, bar_h);
        }
        glColor3f(1.0F, 1.0F, 1.0F);
}

static void hud_ammo_crosshair_render(float scalef) {
        if(tactical_sprint_amount > 0.4f && players[local_player_id].input.keys.sprint) return;
        if(!settings.ammo_crosshair || camera_mode != CAMERAMODE_FPS
           || local_player_id < 0 || local_player_id >= PLAYERS_MAX
           || !players[local_player_id].alive
           || players[local_player_id].held_item != TOOL_GUN
           || players[local_player_id].items_show)
                return;

        int gun = players[local_player_id].weapon;
        int magazine = weapon_ammo(gun);
        if(magazine <= 0)
                return;

        float visible_ammo = (float)local_player_ammo;
        if(weapon_reloading()) {
                float duration = (gun == WEAPON_SHOTGUN) ? 0.5F : 2.5F;
                float progress = ((float)window_time() - weapon_reload_start) / duration;
                progress = max(0.0F, min(1.0F, progress));
                int loadable = weapon_can_reload();
                if(gun == WEAPON_SHOTGUN)
                        loadable = min(loadable, 1);
                visible_ammo += loadable * progress;
        }
        visible_ammo = max(0.0F, min((float)magazine, visible_ammo));

        /* Empty magazines have no ring. During a reload from empty it grows
           into view immediately as the first partial segment fills. */
        if(visible_ammo <= 0.001F)
                return;

        float percent = visible_ammo / magazine * 100.0F;
        float r, g, b;
        hud_healthbar_color(percent, &r, &g, &b);
        glColor3f(r, g, b);

        float cx = settings.window_width * 0.5F;
        float cy = settings.window_height * 0.5F;
        /* 25% smaller than the original 27px center radius. */
        float radius = 20.25F * scalef;
        float half_thickness = 1.75F * scalef;
        float segment_angle = DOUBLEPI / magazine;
        float gap = min(segment_angle * 0.22F, 0.045F);
        float empty_segments = magazine - visible_ammo;
        float usable = segment_angle - gap;
        /* Compute tessellation once so every full bullet sector has exactly the
           same vertex count and therefore perfectly uniform geometry. */
        int full_steps = max(2, (int)ceilf(usable / (DOUBLEPI / 60.0F)));

        /* Segment zero starts at 12 o'clock and angles increase clockwise.
           Empty space grows clockwise as bullets are spent. During reload the
           same boundary retreats anticlockwise, so the ring refills in the
           requested direction. Partial reload progress fills a segment from
           its clockwise end back toward its start. */
        for(int i = 0; i < magazine; i++) {
                float occupancy = min(1.0F, max(0.0F, (i + 1.0F) - empty_segments));
                if(occupancy <= 0.0F)
                        continue;

                float end = (i + 1.0F) * segment_angle - gap * 0.5F;
                float start = end - usable * occupancy;
                int steps = max(1, (int)ceilf(full_steps * occupancy));
                glx_draw_ring_segment_2d(cx, cy,
                                         radius - half_thickness,
                                         radius + half_thickness,
                                         start, end, steps);
        }
        glColor3f(1.0F, 1.0F, 1.0F);
}

static int chat_messages = 16;
static int chat_scroll_offset = 0;

/* The mention words are split once, when the setting changes, instead of
 * once per message per frame: every chat line is redrawn every frame and
 * the old code copied and tokenized the whole word list for each of
 * them. The tokens are kept in lower case. */
#define HUD_MENTION_MAX 32
static char hud_mention_words[HUD_MENTION_MAX][64];
static int hud_mention_count = 0;
static char hud_mention_source[256] = {0};

static void hud_mention_words_update(void) {
if(!strcmp(hud_mention_source, settings.chat_mention_words))
        return;
snprintf(hud_mention_source, sizeof hud_mention_source, "%s", settings.chat_mention_words);
hud_mention_count = 0;
const char* p = settings.chat_mention_words;
while(*p && hud_mention_count < HUD_MENTION_MAX) {
        while(*p == ',' || *p == ' ') p++;
        if(!*p) break;
        const char* start = p;
        while(*p && *p != ',' && *p != ' ') p++;
        size_t len = (size_t)(p - start);
        if(len == 0) continue;
        if(len >= sizeof hud_mention_words[0]) len = sizeof hud_mention_words[0] - 1;
        memcpy(hud_mention_words[hud_mention_count], start, len);
        hud_mention_words[hud_mention_count][len] = '\0';
        for(char* c = hud_mention_words[hud_mention_count]; *c; c++)
                if(*c >= 'A' && *c <= 'Z') *c = (char)(*c + 32);
        hud_mention_count++;
}
}

/* A team's colour for the capture bar; nobody's is the owner's, dim. */
static void objective_bar_color(int team, int owner) {
        float dim = team == TEAM_1 || team == TEAM_2 ? 1.0F : 0.4F;
        if(dim < 1.0F) team = owner;
        switch(team) {
                case TEAM_1: glColor3ub(gamestate.team_1.red * dim, gamestate.team_1.green * dim, gamestate.team_1.blue * dim); break;
                case TEAM_2: glColor3ub(gamestate.team_2.red * dim, gamestate.team_2.green * dim, gamestate.team_2.blue * dim); break;
                default: glColor3ub(0, 0, 0);
        }
}

static void hud_render_message(unsigned int channel, unsigned int k) {
char *c;
float x, y;
float hs = hud_game_scale();
float row_h = 16.0F * hs;
float chat_sp = settings.chat_spacing * hs;

/* For the global chat channel, allow scrolling back through history
 * while the chat input is open. The offset is driven by the scroll
 * wheel (see hud_ingame_scroll). */
unsigned int idx = k + 1;
if(channel == 0)
        idx += chat_scroll_offset;
if(idx > 127)
        idx = 127;

/* The newest line is on top here, but the rows of one wrapped line are read
   downwards all the same: they trade places. */
if(channel == 0 && !(chat_input_mode != CHAT_NO_INPUT && settings.chat_flip_on_open)) {
        unsigned int first = idx, last = idx;
        while(first < 127 && chat_continued[first]) first++;
        while(last > 1 && chat_continued[last - 1]) last--;
        idx = first + last - idx;
}

if(channel == 0) {
x = 16.F * hs;
if(chat_input_mode != CHAT_NO_INPUT && settings.chat_flip_on_open) {
y = 75.F * hs + ((k + 2.F) * (row_h + chat_sp)) - chat_sp / 2.F;
} else {
y = 75.F * hs + ((chat_messages - k + 1.F) * (row_h + chat_sp)) - chat_sp / 2.F;
}
/* Lift messages so a multi-row input prompt doesn't paint over them. */
if(chat_input_mode != CHAT_NO_INPUT && chat_input_rows > 1)
y += (chat_input_rows - 1) * row_h;
} else {
x = 16.F * hs;
y = settings.window_height - (22.0F + 10.0F * k + k * 8.F) * hs;
}

// Check if this message contains any mention word
int is_mentioned = 0;
if(channel == 0 && *chat[channel][idx] != '\0') {
hud_mention_words_update();
if(hud_mention_count > 0) {
char msg_copy[256];
snprintf(msg_copy, sizeof msg_copy, "%s", chat[channel][idx]);

// Convert message to lowercase for comparison
for(char* p = msg_copy; *p; p++) {
if(*p >= 'A' && *p <= 'Z') *p = (char)(*p + 32);
}

for(int t = 0; t < hud_mention_count && !is_mentioned; t++)
        if(strstr(msg_copy, hud_mention_words[t]))
                is_mentioned = 1;
}
}


if(*chat[channel][idx] != '\0') {
if(channel == 0 && is_mentioned) {
glColor3ub(settings.chat_mention_r, settings.chat_mention_g, settings.chat_mention_b);
} else {
glColor3ub(red(chat_color[channel][idx]), green(chat_color[channel][idx]), blue(chat_color[channel][idx]));
}
glx_set_line_width(3);
if(channel == 0) {
glx_draw_line_2d(x - 11.F * hs, y + chat_sp / 2.F + hs,
                  x - 11.F * hs, floor(y - row_h - chat_sp / 2 + hs));
} else {
glx_draw_line_2d(x - 11.F * hs, y + 2.F * hs,
                  x - 11.F * hs, y - row_h);
}
glx_set_line_width(1);
glColor3ub(255, 255, 255);
}


char buffer[512];
unsigned int i = 0;
for(c = chat[channel][idx]; *c != '\0'; c++) {
if((unsigned char)*c == 0xFF) {
buffer[i] = '\0';
if(i) {
        if(is_mentioned)
                glColor3ub(settings.chat_mention_r, settings.chat_mention_g, settings.chat_mention_b);
        font_render(x, y, row_h, buffer);
        x += font_length(row_h, buffer) - 2.F * hs;
}
        i = 0;
        continue;
}
// Chat color codes are 1..7; everything else (including UTF-8 high bytes) is text.
if((unsigned char)*c > 7) {
if(i < sizeof(buffer) - 1) buffer[i++] = *c;
if(*(c + 1) != '\0') {
continue;
}
}

buffer[i] = '\0';
float len = 0.F;
if(i) {
        len = font_length(row_h, buffer) - 2.F * hs;
        if(is_mentioned)
                glColor3ub(settings.chat_mention_r, settings.chat_mention_g, settings.chat_mention_b);
        font_render(x, y, row_h, buffer);
}

switch(*c) {
case '\1': glColor3ub(LIGHTEN(gamestate.team_1.red), LIGHTEN(gamestate.team_1.green), LIGHTEN(gamestate.team_1.blue)); break; // Team1 color
case '\2': glColor3ub(LIGHTEN(gamestate.team_2.red), LIGHTEN(gamestate.team_2.green), LIGHTEN(gamestate.team_2.blue)); break; // Team2 color
case '\3': glColor3ub(255, 255, 255); break; // Team3 (spec) color
case '\4': glColor3ub(255, 0, 0); break; // Red
case '\5': glColor3ub(0, 255, 0); break; // Green
case '\6': glColor3ub(255, 255, 255); break; // Reset (white)
case '\7': glColor3ub(120, 120, 120); break; // Gray
}

x += len;
i = 0;
}
}

static void demo_playback_render_overlay(float scalef) {
        if(!demo_is_playing()) return;
        float bar_w = (float)settings.window_width  * 0.6f;
        float bar_h = 8.0f * scalef;
        float bar_x = ((float)settings.window_width  - bar_w) * 0.5f;
        float bar_y = (float)settings.window_height - 28.0f * scalef;
        float progress = (DemoPlaybackState.duration > 0.0f)
                ? (DemoPlaybackState.current_time / DemoPlaybackState.duration) : 0.0f;
        if(demo_scrub_finger && DemoPlaybackState.duration > 0.0f)
                progress = demo_scrub_target / DemoPlaybackState.duration;
        if(progress < 0.0f) progress = 0.0f;
        if(progress > 1.0f) progress = 1.0f;
#if !defined(OPENGL_ES) && !defined(OPENGL_CORE)
        glDisable(GL_TEXTURE_2D);
#endif
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glColor4f(0.0f, 0.0f, 0.0f, 0.55f);
        glx_draw_quad_2d(bar_x, bar_y, bar_w, bar_h);
        glColor4f(0.25f, 0.72f, 1.0f, 0.85f);
        glx_draw_quad_2d(bar_x, bar_y, bar_w * progress, bar_h);
        glDisable(GL_BLEND);
#if !defined(OPENGL_ES) && !defined(OPENGL_CORE)
        glEnable(GL_TEXTURE_2D);
#endif
        float text_h = 13.0f * scalef;
        float text_y = bar_y - 18.0f * scalef;
        int cur_m = (int)(DemoPlaybackState.current_time)/60, cur_s = (int)(DemoPlaybackState.current_time)%60;
        int dur_m = (int)(DemoPlaybackState.duration)/60, dur_s = (int)(DemoPlaybackState.duration)%60;
        glColor3f(1.0f, 1.0f, 1.0f);
#ifdef USE_TOUCH
        char speed_buf[8];
        snprintf(speed_buf, sizeof(speed_buf), "%.4gx", (double)DemoPlaybackState.speed);
        hud_font_render(bar_x, text_y, text_h, speed_buf, 1.0f);

        char time_buf[32];
        snprintf(time_buf, sizeof(time_buf), "  %d:%02d / %d:%02d", cur_m, cur_s, dur_m, dur_s);
        hud_font_render(bar_x + font_length(text_h, speed_buf), text_y, text_h, time_buf, 1.0f);

        const char* btn = DemoPlaybackState.finished ? "|<" :
                          DemoPlaybackState.paused   ? "|>" : "||";
        hud_font_render(bar_x + bar_w - font_length(text_h, btn), text_y, text_h, btn, 1.0f);
#else
        char buf[80];
        snprintf(buf, sizeof(buf), "%d:%02d / %d:%02d  %.4gx%s",
                cur_m, cur_s, dur_m, dur_s, (double)DemoPlaybackState.speed,
                DemoPlaybackState.paused ? "  [PAUSED]" : (DemoPlaybackState.finished ? "  [END]" : ""));
        hud_font_render(bar_x, text_y, text_h, buf, 1.0f);
#endif
}


/* The projection can hand back a NaN or an endless value when the window
   has no size yet or the angles are not finite. The bit test survives a
   fast-math build, unlike isfinite(). */
static int hud_float_finite(float v) {
        union { float f; unsigned int u; } bits;
        bits.f = v;
        return (bits.u & 0x7F800000u) != 0x7F800000u;
}

static int hud_project_aim(float yaw, float pitch, float* sx, float* sy) {
        if(!sx || !sy)
                return 0;
        if(settings.window_width <= 0 || settings.window_height <= 0)
                return 0;
        if(!hud_float_finite(yaw) || !hud_float_finite(pitch))
                return 0;

        float cx, cy, cz, ax, ay, az;
        camera_vector_from_angles(camera_rot_x, camera_rot_y, &cx, &cy, &cz);
        camera_vector_from_angles(yaw, pitch, &ax, &ay, &az);

        mat4 view, proj, mvp;
        matrix_identity(view);
        matrix_lookAt(view, 0.0, 0.0, 0.0, cx, cy, cz, 0.0, 1.0, 0.0);
        matrix_identity(proj);
        matrix_perspective(proj, settings.camera_fov, ((float)settings.window_width) / ((float)settings.window_height), 0.1F, 128.0F);
        glmc_mat4_mul(proj, view, mvp);

        vec4 clip = {ax, ay, az, 1.0F};
        vec4 out;
        glmc_mat4_mulv(mvp, clip, out);
        if(!hud_float_finite(out[3]) || fabsf(out[3]) < 0.0001F)
                return 0;
        float ndc_x = out[0] / out[3];
        float ndc_y = out[1] / out[3];
        if(!hud_float_finite(ndc_x) || !hud_float_finite(ndc_y))
                return 0;
        *sx = (ndc_x * 0.5F + 0.5F) * (float)settings.window_width;
        *sy = (ndc_y * 0.5F + 0.5F) * (float)settings.window_height;
        return *sx > -128.0F && *sx < settings.window_width + 128.0F
                && *sy > -128.0F && *sy < settings.window_height + 128.0F;
}

static void hud_draw_target_at(float x, float y, float size) {
        texture_draw(&texture_target, ceilf(x - size * 0.5F), ceilf(y + size * 0.5F), size, size);
}

/* ── Custom crosshair (same TargetParam geometry as ZeroSpades) ───────────
   Coordinates here are top-down screen coordinates around a centre point.
   The helper converts each rectangle to Kyro's bottom-left HUD coordinate
   system so the T-style, dot and outline stay on the exact intended side. */
struct custom_target_param {
        int draw_lines;
        int use_t_style;
        float line_color[4];
        float line_gap;
        float line_length_x;
        float line_length_y;
        float line_thickness;
        int draw_outline;
        int use_rounded_style;
        float outline_color[4];
        float outline_thickness;
        int draw_dot;
        float dot_color[4];
        float dot_thickness;
};

static void hud_target_fill(float x0, float y0, float x1, float y1,
                            const float color[4]) {
        if(x1 <= x0 || y1 <= y0)
                return;
        glColor4f(color[0], color[1], color[2], color[3]);
        texture_draw_empty(x0, (float)settings.window_height - y0, x1 - x0, y1 - y0);
}

static void hud_target_outline_rect(float x, float y, float w, float h,
                                    const struct custom_target_param* p) {
        int thickness = (int)p->outline_thickness;
        const float* c = p->outline_color;
        if(p->use_rounded_style) {
                hud_target_fill(x, y - thickness, w, y, c);
                hud_target_fill(x, h, w, h + thickness, c);
        } else {
                hud_target_fill(x - thickness, y - thickness, w + thickness, y, c);
                hud_target_fill(x - thickness, h, w + thickness, h + thickness, c);
        }
        hud_target_fill(x - thickness, y, x, h, c);
        hud_target_fill(w, y, w + thickness, h, c);
}

static void hud_target_rect(float x, float y, float w, float h,
                            const struct custom_target_param* p) {
        if(p->draw_outline)
                hud_target_outline_rect(x, y, w, h, p);
        hud_target_fill(x, y, w, h, p->line_color);
}

static void hud_custom_target_draw(float pos_x, float pos_y,
                                   const struct custom_target_param* p) {
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

        int thickness = (int)p->line_thickness;
        int x = (int)pos_x - thickness / 2;
        int y = (int)pos_y - thickness / 2;
        int w = x + thickness;
        int h = y + thickness;

        if(p->draw_lines) {
                int line_gap = (int)p->line_gap;
                int line_length_h = (int)p->line_length_x;
                int inner_left = x - line_gap;
                int inner_right = w + line_gap;
                int outer_left = inner_left - line_length_h;
                int outer_right = inner_right + line_length_h;
                hud_target_rect(outer_left, y, inner_left, h, p);
                hud_target_rect(inner_right, y, outer_right, h, p);

                int line_length_v = (int)p->line_length_y;
                int inner_top = y - line_gap;
                int inner_bottom = h + line_gap;
                int outer_top = inner_top - line_length_v;
                int outer_bottom = inner_bottom + line_length_v;
                if(!p->use_t_style)
                        hud_target_rect(x, outer_top, w, inner_top, p);
                hud_target_rect(x, inner_bottom, w, outer_bottom, p);
        }

        if(p->draw_dot) {
                thickness = (int)p->dot_thickness;
                x = (int)pos_x - thickness / 2;
                y = (int)pos_y - thickness / 2;
                w = x + thickness;
                h = y + thickness;
                if(p->draw_outline)
                        hud_target_outline_rect(x, y, w, h, p);
                hud_target_fill(x, y, w, h, p->dot_color);
        }

        glDisable(GL_BLEND);
        glColor3f(1.0F, 1.0F, 1.0F);
}

static void hud_target_preset_color(int preset, int r, int g, int b, float alpha,
                                    float out[4]) {
        int cr = r, cg = g, cb = b;
        switch(preset) {
                case 1: cr = 250; cg = 50; cb = 50; break;
                case 2: cr = 50; cg = 250; cb = 50; break;
                case 3: cr = 50; cg = 50; cb = 250; break;
                case 4: cr = 250; cg = 250; cb = 50; break;
                case 5: cr = 50; cg = 250; cb = 250; break;
                case 6: cr = 250; cg = 50; cb = 250; break;
                default: break;
        }
        out[0] = (float)cr / 255.0F;
        out[1] = (float)cg / 255.0F;
        out[2] = (float)cb / 255.0F;
        out[3] = fmaxf(0.0F, fminf(255.0F, alpha)) / 255.0F;
}

static struct custom_target_param hud_custom_target_from_settings(
        const struct RENDER_OPTIONS* s, float dynamic_amount) {
        struct custom_target_param p;
        memset(&p, 0, sizeof(p));
        p.draw_lines = s->custom_crosshair_lines != 0;
        p.use_t_style = s->custom_crosshair_t_style != 0;
        hud_target_preset_color(s->custom_crosshair_color,
                                s->custom_crosshair_color_r, s->custom_crosshair_color_g,
                                s->custom_crosshair_color_b, (float)s->custom_crosshair_alpha,
                                p.line_color);
        p.line_gap = (float)s->custom_crosshair_gap;
        if(s->custom_crosshair_dynamic)
                p.line_gap += dynamic_amount * (float)s->custom_crosshair_dynamic_splitdist;
        p.line_length_x = (float)s->custom_crosshair_size_h;
        p.line_length_y = (float)s->custom_crosshair_size_v;
        p.line_thickness = (float)s->custom_crosshair_thickness;
        p.draw_outline = s->custom_crosshair_outline != 0;
        p.use_rounded_style = s->custom_crosshair_outline_rounded != 0;
        hud_target_preset_color(0, s->custom_crosshair_outline_r, s->custom_crosshair_outline_g,
                                s->custom_crosshair_outline_b,
                                (float)s->custom_crosshair_outline_alpha, p.outline_color);
        p.outline_thickness = (float)s->custom_crosshair_outline_thickness;
        p.draw_dot = s->custom_crosshair_dot != 0;
        hud_target_preset_color(0, s->custom_crosshair_dot_r, s->custom_crosshair_dot_g,
                                s->custom_crosshair_dot_b,
                                (float)s->custom_crosshair_dot_alpha, p.dot_color);
        p.dot_thickness = (float)s->custom_crosshair_dot_thickness;
        return p;
}

static void hud_custom_crosshair_draw(const struct RENDER_OPTIONS* s,
                                      float pos_x, float pos_y,
                                      float dynamic_amount) {
        struct custom_target_param p = hud_custom_target_from_settings(s, dynamic_amount);
        hud_custom_target_draw(pos_x, pos_y, &p);
}

/* Fixed-function texture combiners do not exist on Core or GLES2. Their
   programmable texture helpers already apply vertex colour modulation. */
static void hud_fixed_texture_modulate(void) {
#ifndef OPENGL_CORE
#ifdef OPENGL_ES
        if(gles_version >= 2)
                return;
#endif
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
#endif
}

/* ── Block colour selector (C with the block tool) ───────────────────────────
   HSV picker on a grey panel: preview swatch + saturation/value square +
   hue slider + session glowing-block placement toggle. While open the cursor is free,
   mouse-look and mouse buttons are routed to the picker, and the colour is
   applied locally while dragging and sent to the server on mouse release
   (not every mouse move, which would flood PACKET_SETCOLOR). */
static int cp_open = 0;
static int cp_drag = 0; /* 0 none, 1 SV square, 2 hue slider */
static int cp_dirty = 0; /* colour changed locally but not yet sent */
static float cp_h = 0.0F, cp_s = 0.0F, cp_v = 0.0F; /* h 0..360, s/v 0..1 */
static float cp_tex_built_hue = -1.0F;
static int cp_tex_ready = 0;
static struct texture cp_tex_sv, cp_tex_hue, cp_tex_disc;
static unsigned int cp_buf_sv[256 * 256];
static unsigned int cp_buf_hue[256 * 4];
static unsigned int cp_buf_disc[64 * 64];

/* The project-wide rgba macro shifts a signed int into bit 31. Keep this new
   picker path well-defined for opaque and high-alpha pixels. */
static unsigned int cp_rgba(int r, int g, int b, int a) {
        return (unsigned int)(r & 0xFF)
                | (unsigned int)(g & 0xFF) << 8
                | (unsigned int)(b & 0xFF) << 16
                | (unsigned int)(a & 0xFF) << 24;
}

struct cp_layout {
        float u;                    /* scale unit */
        float px, py, pw, ph;       /* panel, screen coords (y down) */
        float prev_x, area_y, prev_w, area_h;
        float sv_x, sv_w;
        float hue_x, hue_y, hue_w, hue_h;
        float glow_x, glow_y, glow_w, glow_h;
};

static void cp_hsv_to_rgb(float h, float s, float v, int* r, int* g, int* b) {
        h = fmodf(h, 360.0F);
        if(h < 0.0F) h += 360.0F;
        float c = v * s;
        float x = c * (1.0F - fabsf(fmodf(h / 60.0F, 2.0F) - 1.0F));
        float m = v - c;
        float rf, gf, bf;
        if(h < 60.0F) { rf = c; gf = x; bf = 0; }
        else if(h < 120.0F) { rf = x; gf = c; bf = 0; }
        else if(h < 180.0F) { rf = 0; gf = c; bf = x; }
        else if(h < 240.0F) { rf = 0; gf = x; bf = c; }
        else if(h < 300.0F) { rf = x; gf = 0; bf = c; }
        else { rf = c; gf = 0; bf = x; }
        *r = (int)((rf + m) * 255.0F + 0.5F);
        *g = (int)((gf + m) * 255.0F + 0.5F);
        *b = (int)((bf + m) * 255.0F + 0.5F);
}

/* Keeps the previous hue for greys (s == 0) and black (v == 0) so opening the
   picker on a grey block doesn't reset the hue slider to red. */
static void cp_rgb_to_hsv(int r, int g, int b, float* h, float* s, float* v) {
        float rf = r / 255.0F, gf = g / 255.0F, bf = b / 255.0F;
        float mx = fmaxf(rf, fmaxf(gf, bf)), mn = fminf(rf, fminf(gf, bf));
        float d = mx - mn;
        *v = mx;
        *s = (mx > 0.0F) ? d / mx : 0.0F;
        if(d > 0.0F) {
                float hh;
                if(mx == rf) hh = 60.0F * fmodf((gf - bf) / d, 6.0F);
                else if(mx == gf) hh = 60.0F * ((bf - rf) / d + 2.0F);
                else hh = 60.0F * ((rf - gf) / d + 4.0F);
                if(hh < 0.0F) hh += 360.0F;
                *h = hh;
        }
}

static void cp_layout_get(struct cp_layout* l) {
        float u = fminf(settings.window_height / 900.0F, settings.window_width / 760.0F);
        l->u = u;
        /* Panel = colour area + hue slider + padding; the padding is large
           enough that the knobs (radius 12u) never stick out of the grey. */
        float pad = 16.0F * u;
        float cw = 650.0F * u;
        l->area_h = 228.0F * u;
        l->hue_h = 8.0F * u;
        l->glow_h = 30.0F * u;
        l->pw = cw + 2.0F * pad;
        l->ph = pad + l->area_h + 24.0F * u + l->hue_h
                + 22.0F * u + l->glow_h + pad + 12.0F * u;
        l->px = (settings.window_width - l->pw) * 0.5F;
        l->py = (settings.window_height - l->ph) * 0.5F;
        l->area_y = l->py + pad;
        l->prev_x = l->px + pad;
        l->prev_w = 204.0F * u;
        l->sv_x = l->prev_x + l->prev_w;
        l->sv_w = cw - l->prev_w;
        l->hue_x = l->prev_x + 32.0F * u;
        l->hue_w = cw - 64.0F * u;
        l->hue_y = l->area_y + l->area_h + 24.0F * u;
        l->glow_w = 220.0F * u;
        l->glow_x = l->px + (l->pw - l->glow_w) * 0.5F;
        l->glow_y = l->hue_y + l->hue_h + 22.0F * u;
}

static void cp_textures_init(void) {
        if(cp_tex_ready)
                return;
        for(int x = 0; x < 256; x++) {
                int r, g, b;
                cp_hsv_to_rgb(x / 255.0F * 360.0F, 1.0F, 1.0F, &r, &g, &b);
                for(int y = 0; y < 4; y++)
                        cp_buf_hue[y * 256 + x] = cp_rgba(r, g, b, 255);
        }
        /* Anti-aliased white disc for the knobs and rounded slider ends. */
        for(int y = 0; y < 64; y++) {
                for(int x = 0; x < 64; x++) {
                        float dx = x + 0.5F - 32.0F, dy = y + 0.5F - 32.0F;
                        float a = 31.0F - sqrtf(dx * dx + dy * dy);
                        a = fmaxf(0.0F, fminf(1.0F, a + 0.5F));
                        cp_buf_disc[y * 64 + x] = cp_rgba(255, 255, 255, (int)(a * 255.0F));
                }
        }
        texture_create_buffer(&cp_tex_hue, 256, 4, (unsigned char*)cp_buf_hue, 1);
        texture_filter(&cp_tex_hue, TEXTURE_FILTER_LINEAR);
        texture_filter(&cp_tex_hue, TEXTURE_WRAP_CLAMP);
        texture_create_buffer(&cp_tex_disc, 64, 64, (unsigned char*)cp_buf_disc, 1);
        texture_filter(&cp_tex_disc, TEXTURE_FILTER_LINEAR);
        texture_filter(&cp_tex_disc, TEXTURE_WRAP_CLAMP);
        texture_create_buffer(&cp_tex_sv, 256, 256, (unsigned char*)cp_buf_sv, 1);
        cp_tex_ready = 1;
        cp_tex_built_hue = -1.0F;
}

/* Rebuild the saturation/value square only when the hue actually changed. */
static void cp_textures_update(void) {
        if(cp_tex_built_hue == cp_h)
                return;
        cp_tex_built_hue = cp_h;
        for(int y = 0; y < 256; y++) {
                for(int x = 0; x < 256; x++) {
                        int r, g, b;
                        cp_hsv_to_rgb(cp_h, x / 255.0F, 1.0F - y / 255.0F, &r, &g, &b);
                        cp_buf_sv[y * 256 + x] = cp_rgba(r, g, b, 255);
                }
        }
        texture_create_buffer(&cp_tex_sv, 256, 256, (unsigned char*)cp_buf_sv, 0);
        texture_filter(&cp_tex_sv, TEXTURE_FILTER_LINEAR);
        texture_filter(&cp_tex_sv, TEXTURE_WRAP_CLAMP);
}

static void cp_apply_local(void) {
        int r, g, b;
        cp_hsv_to_rgb(cp_h, cp_s, cp_v, &r, &g, &b);
        players[local_player_id].block.red = r;
        players[local_player_id].block.green = g;
        players[local_player_id].block.blue = b;
        cp_dirty = 1;
}

static void cp_commit(void) {
        if(cp_dirty) {
                network_updateColor();
                cp_dirty = 0;
        }
}

static void hud_colorpicker_open(void) {
        pie_menu_close(false);
        cp_rgb_to_hsv(players[local_player_id].block.red, players[local_player_id].block.green,
                      players[local_player_id].block.blue, &cp_h, &cp_s, &cp_v);
        cp_open = 1;
        cp_drag = 0;
        cp_dirty = 0;
        /* Release anything held so the tool doesn't keep acting behind the UI. */
        button_map[0] = button_map[1] = button_map[2] = 0;
        local_player_drag_active = 0;
        window_mousemode(WINDOW_CURSOR_ENABLED);
}

static void hud_colorpicker_close(int restore_cursor) {
        if(!cp_open)
                return;
        cp_commit();
        cp_open = 0;
        cp_drag = 0;
        button_map[0] = button_map[1] = button_map[2] = 0;
        if(restore_cursor) {
                window_mousemode(WINDOW_CURSOR_DISABLED);
                mouse_seed_pending = 1; /* no camera jump from the cursor travel */
        }
}

/* Update H/S/V from a cursor position for the active drag target. */
static void cp_drag_to(double x, double y) {
        struct cp_layout l;
        cp_layout_get(&l);
        if(cp_drag == 1) {
                cp_s = fmaxf(0.0F, fminf(1.0F, (float)(x - l.sv_x) / l.sv_w));
                cp_v = 1.0F - fmaxf(0.0F, fminf(1.0F, (float)(y - l.area_y) / l.area_h));
                cp_apply_local();
        } else if(cp_drag == 2) {
                float t = fmaxf(0.0F, fminf(1.0F, (float)(x - l.hue_x) / l.hue_w));
                cp_h = t * 360.0F;
                if(cp_h >= 360.0F) cp_h = 359.999F; /* keep the 360 == 0 knob on the right */
                cp_apply_local();
        }
}

static void cp_mouseclick(double x, double y, int button, int action) {
        if(button != WINDOW_MOUSE_LMB)
                return;
        if(action == WINDOW_RELEASE) {
                if(cp_drag)
                        cp_commit();
                cp_drag = 0;
                return;
        }
        if(action != WINDOW_PRESS)
                return;
        struct cp_layout l;
        cp_layout_get(&l);
        float knob = 14.0F * l.u; /* generous grab zone around the thin slider */
        if(x >= l.glow_x && x <= l.glow_x + l.glow_w
           && y >= l.glow_y && y <= l.glow_y + l.glow_h) {
                glowing_blocks_set_placement_enabled(!glowing_blocks_placement_enabled());
                return;
        }
        if(x >= l.sv_x && x <= l.sv_x + l.sv_w && y >= l.area_y && y <= l.area_y + l.area_h) {
                cp_drag = 1;
        } else if(x >= l.hue_x - knob && x <= l.hue_x + l.hue_w + knob
                  && y >= l.hue_y + l.hue_h * 0.5F - knob && y <= l.hue_y + l.hue_h * 0.5F + knob) {
                cp_drag = 2;
        } else if(x < l.px || x > l.px + l.pw || y < l.py || y > l.py + l.ph) {
                hud_colorpicker_close(1); /* click outside the panel closes it */
                return;
        }
        cp_drag_to(x, y);
}

/* Screen-space (y down) rectangle helper on top of the GL-space HUD. */
static void cp_rect(float x, float y, float w, float h) {
        texture_draw_empty(x, settings.window_height - y, w, h);
}

static void cp_surface_strip(void* user, float x, float y, float w, float h, mu_Color color) {
        (void)user;
        glColor4ub(color.r, color.g, color.b, color.a);
        glx_draw_quad_2d(x, settings.window_height - y, w, h);
}

static void cp_surface(float x, float y, float w, float h, float radius, mu_Color fill) {
        mu_Rect bounds = mu_rect(roundf(x), roundf(y), roundf(w), roundf(h));
        mu_SurfaceCommand surface = {
                .rect = bounds, .clip = bounds, .fill = fill,
                .border = mu_accent_color(0.8F, 255),
                .radius = min((int)roundf(radius), min(bounds.w, bounds.h) / 2),
        };
        GLboolean blended = glIsEnabled(GL_BLEND);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        mu_render_surface(&surface, cp_surface_strip, NULL);
        glx_batch2d_flush();
        if(!blended)
                glDisable(GL_BLEND);
}

static void cp_tex(struct texture* t, float x, float y, float w, float h) {
        texture_draw(t, x, settings.window_height - y, w, h);
}

static void cp_disc(float cx, float cy, float r) {
        cp_tex(&cp_tex_disc, cx - r, cy - r, r * 2.0F, r * 2.0F);
}

static void hud_colorpicker_render(void) {
        if(!cp_open)
                return;

        int r, g, b;
        cp_hsv_to_rgb(cp_h, cp_s, cp_v, &r, &g, &b);
        /* Follow colour changes made elsewhere while open (E to sample a
           block, palette arrow keys, server) instead of showing stale values. */
        struct Player* lp = &players[local_player_id];
        if(!cp_drag && (lp->block.red != r || lp->block.green != g || lp->block.blue != b)) {
                cp_rgb_to_hsv(lp->block.red, lp->block.green, lp->block.blue, &cp_h, &cp_s, &cp_v);
                cp_hsv_to_rgb(cp_h, cp_s, cp_v, &r, &g, &b);
                cp_dirty = 0; /* whoever changed it already handled sending it */
        }

        cp_textures_init();
        cp_textures_update();

        struct cp_layout l;
        cp_layout_get(&l);
        float u = l.u;

        hud_fixed_texture_modulate();
        glDisable(GL_DEPTH_TEST);

        /* Match the menu's accent-tinted panels without tinting the swatch. */
        cp_surface(l.px, l.py, l.pw, l.ph, 6.0F * u, mu_accent_color(0.10F, 224));

        /* Preview + saturation/value square. */
        glColor3ub(r, g, b);
        cp_rect(l.prev_x, l.area_y, l.prev_w, l.area_h);
        glColor3f(1.0F, 1.0F, 1.0F);
        cp_tex(&cp_tex_sv, l.sv_x, l.area_y, l.sv_w, l.area_h);

        /* Hue slider with rounded ends. */
        float hr = l.hue_h * 0.5F;
        glColor3ub(255, 0, 0);
        cp_disc(l.hue_x, l.hue_y + hr, hr);
        cp_disc(l.hue_x + l.hue_w, l.hue_y + hr, hr);
        glColor3f(1.0F, 1.0F, 1.0F);
        cp_tex(&cp_tex_hue, l.hue_x, l.hue_y, l.hue_w, l.hue_h);

        /* Knobs: white ring, filled with the colour they select. */
        float kr = 12.0F * u, ring = 2.5F * u;
        float kx = l.sv_x + cp_s * l.sv_w, ky = l.area_y + (1.0F - cp_v) * l.area_h;
        glColor3f(1.0F, 1.0F, 1.0F);
        cp_disc(kx, ky, kr);
        glColor3ub(r, g, b);
        cp_disc(kx, ky, kr - ring);

        int hr_, hg_, hb_;
        cp_hsv_to_rgb(cp_h, 1.0F, 1.0F, &hr_, &hg_, &hb_);
        float hx = l.hue_x + cp_h / 360.0F * l.hue_w;
        glColor3f(1.0F, 1.0F, 1.0F);
        cp_disc(hx, l.hue_y + hr, kr);
        glColor3ub(hr_, hg_, hb_);
        cp_disc(hx, l.hue_y + hr, kr - ring);

        /* Session-only placement mode. Turning it off stops marking future
           blocks; already acknowledged glowing blocks remain active until they
           are destroyed or the map/server session ends. */
        double mouse_x, mouse_y;
        window_mouseloc(&mouse_x, &mouse_y);
        bool glow_enabled = glowing_blocks_placement_enabled();
        bool glow_hover = mouse_x >= l.glow_x && mouse_x <= l.glow_x + l.glow_w
                && mouse_y >= l.glow_y && mouse_y <= l.glow_y + l.glow_h;
        float glow_tint = glow_hover ? 0.55F : (glow_enabled ? 0.43F : 0.30F);
        cp_surface(l.glow_x, l.glow_y, l.glow_w, l.glow_h, 4.0F * u,
                   mu_accent_color(glow_tint, 255));

        char glow_label[32];
        snprintf(glow_label, sizeof(glow_label), "Glowing blocks: %s", glow_enabled ? "ON" : "OFF");
        float glow_text_h = 16.0F * u;
        /* font_render uses the glyph's GL-space top edge, so center from the
           button top rather than treating this coordinate as a baseline. */
        float glow_text_y = settings.window_height - l.glow_y
                - (l.glow_h - glow_text_h) * 0.5F;
        font_select(FONT_FIXEDSYS);
        glColor3f(1.0F, 1.0F, 1.0F);
        font_centered(l.glow_x + l.glow_w * 0.5F, glow_text_y,
                      glow_text_h, glow_label);

        glColor3f(1.0F, 1.0F, 1.0F);
}

/* The sweep only highlights the completed portion; it never fakes progress. */
static void hud_join_loading_bar(float height, float progress) {
        float width = settings.window_width;
        float target = fmaxf(0.0F, fminf(1.0F, progress));
        bool reduced = settings.ui_reduced_motion;
        double now = window_time();
        float dt = join_progress_time < 0.0 ? 0.016F
                   : fmaxf(0.0F, fminf(0.1F, (float)(now - join_progress_time)));
        join_progress_time = now;
        if(reduced || target < join_displayed_progress) {
                join_displayed_progress = target;
        } else {
                /* Same exponential response as the health bar when healing. */
                join_displayed_progress += (target - join_displayed_progress) * (1.0F - expf(-12.0F * dt));
                if(target - join_displayed_progress < 0.0005F)
                        join_displayed_progress = target;
        }
        float fill = width * join_displayed_progress;
        mu_Color accent = reduced ? mu_color(settings.ui_accent_r, settings.ui_accent_g, settings.ui_accent_b, 255)
                                  : mu_accent_color(1.0F, 255);
        bool batched = glx_batch2d_enabled();
        glx_batch2d_enable(true);
        glColor3ub(46, 46, 46);
        glx_draw_quad_2d(0.0F, height, width, height);
        if(fill > 0.0F) {
                glColor3ub(accent.r, accent.g, accent.b);
                glx_draw_quad_2d(0.0F, height, fill, height);
        }
        if(!reduced && fill > 0.0F) {
                enum { SEGMENTS = 24 };
                float span = fmaxf(32.0F, width * 0.16F);
                float sweep = -span + fmodf((float)now, 1.65F) / 1.65F * (width + span);
                for(int i = 0; i < SEGMENTS; ++i) {
                        float x0 = fmaxf(0.0F, sweep + span * i / SEGMENTS);
                        float x1 = fminf(fill, sweep + span * (i + 1) / SEGMENTS);
                        if(x1 <= x0)
                                continue;
                        float crest = sinf(3.14159265F * (i + 0.5F) / SEGMENTS);
                        float light = 0.38F * crest * crest;
                        glColor3ub(accent.r + (255 - accent.r) * light,
                                   accent.g + (255 - accent.g) * light,
                                   accent.b + (255 - accent.b) * light);
                        glx_draw_quad_2d(x0, height, x1 - x0, height);
                }
        }
        glx_batch2d_flush();
        glx_batch2d_enable(batched);
}

/* Tower Defense HUD: the store's own word drives it. The status line
   names the purse, the wave and the core; the mode's presentation is
   a page of the pak's own words, raised once a match and again by the
   /tips chat command, which never reaches the wire. */
static bool td_intro_open = false;
static bool td_intro_shown = false;
static float td_intro_scroll = 0.0F;

static void td_intro_close(void) {
        td_intro_open = false;
        td_intro_scroll = 0.0F;
}

/* The wave's own name, as the server's phase byte says it. */
static const char* td_phase_name(unsigned char phase) {
        switch(phase) {
                case 0: return "Prep";
                case 1: return "Wave";
                case 2: return "Intermission";
                case 3: return "Victory";
                case 4: return "Defeat";
                default: return "Hold";
        }
}

/* One source line wrapped at the width the page gives it: whole words
   to a line, a word too long standing on its own. y drops one row a
   line, the GL's own coordinates; rows off the page are skipped, not
   drawn. */
static void td_page_line(const char* text, size_t len, float x, float width,
                         float* y, float page_top, float page_bottom) {
        char line[160];
        char join[192];
        size_t i = 0;
        line[0] = '\0';
        while(i < len) {
                while(i < len && text[i] == ' ') i++;
                if(i >= len) break;
                size_t word = i;
                while(word < len && text[word] != ' ') word++;
                if(line[0]) {
                        snprintf(join, sizeof(join), "%s %.*s", line,
                                  (int)(word - i), text + i);
                        if(font_length(16.0F, join) <= width) {
                                snprintf(line, sizeof(line), "%s", join);
                        } else {
                                if(*y <= page_top + 16.0F && *y >= page_bottom)
                                        font_render(x, *y, 16.0F, line);
                                *y -= 15.0F;
                                snprintf(line, sizeof(line), "%.*s",
                                         (int)(word - i), text + i);
                        }
                } else {
                        snprintf(line, sizeof(line), "%.*s", (int)(word - i), text + i);
                }
                i = word;
        }
        if(*y <= page_top + 16.0F && *y >= page_bottom && line[0])
                font_render(x, *y, 16.0F, line);
        *y -= 15.0F; /* an empty source line keeps its blank row */
}

/* One head in its square: the world's own model renderer, borrowed for
   the moment the square stands on the page. The scissor keeps the
   square to itself; the depth it needs is cleared inside it. */
static void td_head_render(struct kv6_t* head, float x, float y, float size) {
        /* The skins menu's own recipe: the page's ortho carries the
           head whole, the model matrix stands it in its square, and
           the mesh draws painter sorted, so no depth is borrowed
           from the world. Any quads still waiting in the 2D batch
           go out under the page's own matrices first. */
        glx_batch2d_flush();
        int depth_on = glIsEnabled(GL_DEPTH_TEST);
        glDisable(GL_DEPTH_TEST);
        mat4 saved_proj, saved_view, saved_model;
        memcpy(saved_view, matrix_view, sizeof(mat4));
        matrix_identity(matrix_view);
        memcpy(saved_proj, matrix_projection, sizeof(mat4));
        matrix_ortho(matrix_projection, 0.0, settings.window_width, 0.0,
                     settings.window_height, -100.0, 100.0);
        matrix_upload_p();
        memcpy(saved_model, matrix_model, sizeof(mat4));
        /* The square's own fit: the head's bounds through the whole
           turn never leave its margins. */
        float hx = head->xsiz * head->scale * 0.5F;
        float hy = head->zsiz * head->scale * 0.5F;
        float hz = head->ysiz * head->scale * 0.5F;
        float s = size * 1.0F;
        float horizontal = hypotf(hx, hz);
        if(horizontal > 0.0F)
                s = fminf(s, size * 0.9F / horizontal);
        if(hy > 0.0F)
                s = fminf(s, size * 0.9F / hy);
        matrix_identity(matrix_model);
        matrix_translate(matrix_model, x + size * 0.5F, y - size * 0.5F, 0.0F);
        matrix_scale(matrix_model, s, s, s);
        /* Kyro reads the kv6 mirrored, so the heads already face the
           reader; only the little sideways look is added. */
        matrix_rotate(matrix_model, 28.6478898F, 0.0F, 1.0F, 0.0F);
        matrix_translate(matrix_model,
                         (head->xpiv - head->xsiz * 0.5F) * head->scale,
                         (head->zpiv - head->zsiz * 0.5F) * head->scale,
                         (head->ypiv - head->ysiz * 0.5F) * head->scale);
        /* The world's own shader, whatever program the HUD last
           left bound. */
#ifdef GLX_PROGRAMMABLE
        glx_use_default_shader();
#else
        glx_use_program(0);
#endif
        matrix_upload();
        kv6_render(head, 0);
        memcpy(matrix_model, saved_model, sizeof(mat4));
        memcpy(matrix_view, saved_view, sizeof(mat4));
        memcpy(matrix_projection, saved_proj, sizeof(mat4));
        matrix_upload();
        matrix_upload_p();
        if(depth_on) glEnable(GL_DEPTH_TEST);
}

/* One piece of the page: a block of words, a heading, or one special's
   card, its head in its square and its words standing beside it. */
static void td_page_piece(const struct smoke_intro_piece* piece, float x,
                          float width, float* y, float page_top, float page_bottom,
                          float scalef) {
        const char* text = piece->text;
        if(piece->kind == SMOKE_INTRO_CARD) {
                const char* nl = strchr(text, '\n');
                char name[96];
                size_t name_len = nl ? (size_t)(nl - text) : strlen(text);
                if(name_len >= sizeof(name)) name_len = sizeof(name) - 1;
                memcpy(name, text, name_len);
                name[name_len] = '\0';
                /* The card's head: the skin folder its name points at,
                   a black square for the redacted one, no square at
                   all for a name with no skin. */
                float head_size = 48.0F * scalef;
                struct kv6_t* head = smoke_ext_outfits_intro_head(name);
                bool square = *y <= page_top + 16.0F
                        && *y - head_size >= page_bottom;
                if(square && head) {
                        td_head_render(head, x, *y, head_size);
                } else if(square && name[0] == '[') {
                        glEnable(GL_BLEND);
                        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                        glColor4f(0.0F, 0.0F, 0.0F, 0.8F);
                        texture_draw_empty(x, *y, head_size, head_size);
                        glDisable(GL_BLEND);
                        glColor3ub(255, 255, 255);
                }
                float top = *y;
                float text_x = x + head_size + 12.0F;
                float text_w = width - head_size - 12.0F;
                if(*y <= page_top + 16.0F && *y >= page_bottom) {
                        int ar, ag, ab;
                        hud_accent_rgb(&ar, &ag, &ab);
                        glColor3ub(ar, ag, ab);
                        font_render(text_x, *y, 16.0F, name);
                        glColor3ub(255, 255, 255);
                }
                *y -= 15.0F;
                text = nl ? nl + 1 : "";
                while(*text) {
                        const char* dnl = strchr(text, '\n');
                        size_t len = dnl ? (size_t)(dnl - text) : strlen(text);
                        td_page_line(text, len, text_x, text_w, y, page_top, page_bottom);
                        text = dnl ? dnl + 1 : text + len;
                }
                /* The row is never shorter than the head it shows. */
                if(top - *y < head_size + 8.0F)
                        *y = top - head_size - 8.0F;
                return;
        }
        if(piece->kind == SMOKE_INTRO_HEADING)
                *y -= 6.0F; /* a heading stands clear of the rows around it */
        while(*text) {
                const char* nl = strchr(text, '\n');
                size_t len = nl ? (size_t)(nl - text) : strlen(text);
                td_page_line(text, len, x, width, y, page_top, page_bottom);
                text = nl ? nl + 1 : text + len;
        }
}

/* The store's status line and the mode's page, drawn last so the page
   covers the HUD's own words. */
static void hud_td_render(float scalef) {
        if(!network_connected || !network_logged_in || network_map_transfer
           || demo_is_playing()) {
                td_intro_shown = false;
                td_intro_close();
                return;
        }
        if(smoke_ext_intro_take_request() && !show_exit) td_intro_open = true;
        const struct smoke_store* td_store = smoke_ext_store();
        if(!td_store) {
                td_intro_shown = false; /* a fresh match shows its page again */
                return;
        }
        if(!td_intro_shown) {
                td_intro_shown = true;
                /* The page stands once a match, when the store is heard. */
                if(smoke_ext_intro_available()) {
                        td_intro_open = true;
                        td_intro_scroll = 0.0F;
                }
        }
        if(!td_intro_open) {
                if(camera_mode == CAMERAMODE_FPS && screen_current == SCREEN_NONE
                   && !show_exit && !cp_open) {
                        char mid[24];
                        char status[96];
                        if(td_store->phase == 1)
                                snprintf(mid, sizeof(mid), "Wave %d", (int)td_store->wave);
                        else
                                snprintf(mid, sizeof(mid), "%s", td_phase_name(td_store->phase));
                        snprintf(status, sizeof(status), "ZC %d   %s   Core %d/%d",
                                 (int)td_store->zedcred, mid,
                                 (int)td_store->core_hp, (int)td_store->core_max_hp);
                        font_select(FONT_FIXEDSYS);
                        hud_font_render_centered(settings.window_width * 0.5F,
                                                 (float)settings.window_height - 30.0F * scalef,
                                                 16.0F, status, 1.0F);
                }
                return;
        }

        /* The page: a veil over the world, the mode's own words on it.
           The drawing calls take the GL's own coordinates, y up from
           the window's floor, so the page is laid out from its ceiling. */
        float page_h = (float)settings.window_height;
        float page_w = (float)settings.window_width;
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glColor4f(0.0F, 0.0F, 0.0F, 0.8F);
        texture_draw_empty(0.0F, page_h, page_w, page_h);
        glDisable(GL_BLEND);
        glColor3ub(255, 255, 255);
        font_select(FONT_FIXEDSYS);
        font_centered(page_w * 0.5F, page_h - 16.0F * scalef, 16.0F,
                      "Tower Defense");
        float page_top = page_h - 44.0F * scalef;
        float page_bottom = 34.0F;
        float page_width = fminf(page_w - 64.0F, 560.0F);
        float x = (page_w - page_width) * 0.5F;
        float y = page_top + td_intro_scroll;
        for(int k = 0;; ++k) {
                const struct smoke_intro_piece* piece = smoke_ext_intro_get(k);
                if(!piece) break;
                td_page_piece(piece, x, page_width, &y, page_top, page_bottom,
                              scalef);
        }
        /* The wheel's scroll is clamped to the words the page holds. */
        float content = page_top + td_intro_scroll - y;
        if(content < page_top - page_bottom)
                td_intro_scroll = 0.0F;
        else if(td_intro_scroll > content - (page_top - page_bottom))
                td_intro_scroll = content - (page_top - page_bottom);
        font_centered(page_w * 0.5F, 26.0F, 16.0F,
                      "Any key closes. The wheel turns the page.");
}

/* The store's own window: the wire's purse, the pak's cards, the
   server's prices. A middle click by the core stands it up, a Buy
   asks the server with /buy, and any key closes it. */
static bool td_store_open = false;
static float td_store_scroll = 0.0F;

/* The window's own memory of where it drew its parts, in the mouse's
   own coordinates, y down from the screen's top. */
static float td_store_win[4];
static float td_store_buy_rects[SMOKE_STORE_CATALOG][4];
static int td_store_buy_item[SMOKE_STORE_CATALOG];
static int td_store_buy_count = 0;

static void td_store_close(void) {
        if(!td_store_open)
                return;
        td_store_open = false;
        td_store_scroll = 0.0F;
        /* Give the look back and release anything held. */
        button_map[0] = button_map[1] = button_map[2] = 0;
        window_mousemode(WINDOW_CURSOR_DISABLED);
        mouse_seed_pending = 1; /* no camera jump from the cursor travel */
}

/* The server's own word of a card's price, the pak's as fallback. */
static int td_store_price(const struct smoke_store* store, int index) {
        for(int k = 0; k < store->price_count; ++k)
                if(store->priced[k].index == (unsigned char)index)
                        return store->priced[k].price;
        const struct smoke_store_item* it = smoke_ext_store_item(index);
        return it ? it->price : 0;
}

/* The times a card was bought, the wire's own count. */
static int td_store_level(const struct smoke_store* store, int index) {
        for(int k = 0; k < store->owned_count; ++k)
                if(store->owned[k].index == (unsigned char)index)
                        return store->owned[k].level;
        return 0;
}

/* XRspades' own reading of the middle click: the defender stands by
   the core and looks at its heart. */
static bool td_store_near_core(const struct smoke_store* store) {
        if(store->core_ground_z == 0)
                return false; /* no core to stand by */
        struct Player* p = &players[local_player_id];
        float core_z = ((float)store->core_top_z
                        + (float)store->core_ground_z) * 0.5F;
        float dx = (float)store->core_x - p->pos.x;
        float dy = (63.0F - core_z) - p->pos.y;
        float dz = (float)store->core_y - p->pos.z;
        float dist = sqrtf(dx * dx + dy * dy + dz * dz);
        if(dist > 6.0F)
                return false;
        if(dist < 0.01F)
                return true;
        float lx = p->orientation.x, ly = p->orientation.y,
              lz = p->orientation.z;
        float ll = sqrtf(lx * lx + ly * ly + lz * lz);
        if(ll < 0.01F)
                return false;
        float look = (dx * lx + dy * ly + dz * lz) / (dist * ll);
        return look > 0.7F; /* the eye rests on the core's heart */
}

/* A click in the mouse's own coordinates: a tab stands, a Buy asks
   the server, a click outside closes. */
static void td_store_click(float x, float y) {
        if(x < td_store_win[0] || y < td_store_win[1]
           || x > td_store_win[0] + td_store_win[2]
           || y > td_store_win[1] + td_store_win[3]) {
                td_store_close();
                return;
        }
        for(int k = 0; k < td_store_buy_count; ++k) {
                if(x >= td_store_buy_rects[k][0]
                   && y >= td_store_buy_rects[k][1]
                   && x <= td_store_buy_rects[k][0] + td_store_buy_rects[k][2]
                   && y <= td_store_buy_rects[k][1] + td_store_buy_rects[k][3]) {
                        const struct smoke_store_item* it =
                                smoke_ext_store_item(td_store_buy_item[k]);
                        if(it) {
                                char cmd[48];
                                snprintf(cmd, sizeof(cmd), "/buy %s", it->sku);
                                network_send_chat(CHAT_ALL, cmd);
                        }
                        return;
                }
        }
}

/* The shelf itself: a veil, the purse, tabs and cards. The cards are
   the catalogue's own shape, the wire's prices and owned levels are
   the server's word. */
static void td_store_render(float scalef) {
        if(!td_store_open)
                return;
        if(!network_connected || !network_logged_in || network_map_transfer
           || demo_is_playing()) {
                td_store_close();
                return;
        }
        const struct smoke_store* td_store = smoke_ext_store();
        if(!td_store) {
                td_store_close();
                return;
        }
        float page_h = (float)settings.window_height;
        float page_w = (float)settings.window_width;
        /* The veil, the page's own. */
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glColor4f(0.0F, 0.0F, 0.0F, 0.8F);
        texture_draw_empty(0.0F, page_h, page_w, page_h);
        glDisable(GL_BLEND);
        glColor3ub(255, 255, 255);
        font_select(FONT_FIXEDSYS);
        int ar, ag, ab;
        hud_accent_rgb(&ar, &ag, &ab);
        font_centered(page_w * 0.5F, page_h - 16.0F * scalef, 16.0F,
                      "Store");
        /* The window, in the mouse's own coordinates. */
        float w = fminf(page_w - 64.0F, 720.0F);
        float h = fmaxf(220.0F, page_h - 110.0F);
        float wx = (page_w - w) * 0.5F;
        float wy = (page_h - h) * 0.5F;
        td_store_win[0] = wx;
        td_store_win[1] = wy;
        td_store_win[2] = w;
        td_store_win[3] = h;
        char purse[32];
        snprintf(purse, sizeof(purse), "ZC %d", (int)td_store->zedcred);
        font_centered(wx + w - 56.0F, page_h - (wy + 6.0F), 16.0F, purse);
        /* The cards of the standing shelf, in the order XRspades reads
           them: the class the player stands in first, its rungs in
           tier order, then the grenade's dress, then the spade's, and
           the other classes' rungs veiled and grey, for a player buys
           only the class they stand in. A rung owned stays off the
           shelf: a rung no card needs to say again. */
        td_store_buy_count = 0;
        float cards_top = wy + 30.0F;
        float cards_bottom = wy + h - 34.0F;
        float cards_gl_top = page_h - cards_top;
        float cards_gl_bottom = page_h - cards_bottom;
        /* The rungs off the dress ladder's own table: gun 0 rifle,
           1 SMG, 2 shotgun, 3 spade, 4 grenade, the tiers ascending. */
        static const int td_store_rungs[5][4] = {
                {26, 27, 36, -1}, /* rifle: Ballista, Rifolver, SV99 */
                {29, 30, 37, -1}, /* SMG: AK-47, M4 Magpul, M134 */
                {31, 32, -1, -1}, /* shotgun: SPAS-12, Remington */
                {33, 34, -1, -1}, /* spade: Bastard Sword, Lightsaber */
                {35, -1, -1, -1}  /* grenade: RPG-7 */
        };
        int my_gun = td_store->weapon <= 2 ? (int)td_store->weapon : -1;
        int groups = 0;
        int td_store_group[5][2];
        if(my_gun >= 0) {
                td_store_group[groups][0] = my_gun;
                td_store_group[groups][1] = 0;
                groups++;
        }
        td_store_group[groups][0] = 4; /* the grenade's dress */
        td_store_group[groups][1] = 0;
        groups++;
        td_store_group[groups][0] = 3; /* the spade's */
        td_store_group[groups][1] = 0;
        groups++;
        for(int g = 0; g <= 2; ++g) {
                if(g == my_gun)
                        continue;
                td_store_group[groups][0] = g;
                td_store_group[groups][1] = 1; /* another class's */
                groups++;
        }
        float row_h = 108.0F;
        float thumb_h = 92.0F;
        float group_gap = 16.0F;
        float y_row = cards_top - td_store_scroll;
        float used = 0.0F;
        bool any_card = false;
        for(int s = 0; s < groups; ++s) {
                int gun = td_store_group[s][0];
                bool greyed = td_store_group[s][1] != 0;
                bool group_open = false;
                for(int r = 0; r < 4; ++r) {
                        int i = td_store_rungs[gun][r];
                        if(i < 0)
                                break;
                        const struct smoke_store_item* it =
                                smoke_ext_store_item(i);
                        if(!it || !it->shown)
                                continue;
                        if(td_store_level(td_store, i) >= 1)
                                continue; /* owned: off the shelf */
                        /* The band of air above a group, the shelf's
                           first card excepted. */
                        if(!group_open && any_card) {
                                y_row += group_gap;
                                used += group_gap;
                        }
                        group_open = true;
                        any_card = true;
                        bool visible = y_row + row_h >= cards_top
                                       && y_row <= cards_bottom;
                        if(visible) {
                                int price = td_store_price(td_store, i);
                                char price_text[24];
                                if(price == 0)
                                        snprintf(price_text,
                                                 sizeof(price_text), "Free");
                                else
                                        snprintf(price_text,
                                                 sizeof(price_text), "%d ZC",
                                                 price);
                                /* The card's square: the tier's own model,
                                   the head's recipe borrowed for the shelf. */
                                struct kv6_t* thumb = smoke_ext_store_thumb(i);
                                if(thumb)
                                        td_head_render(thumb, wx + 16.0F,
                                                       page_h - y_row - 8.0F,
                                                       thumb_h);
                                /* Another class's rung stands veiled: seen
                                   and not bought, not this player's to
                                   buy. */
                                if(thumb && greyed) {
                                        glEnable(GL_BLEND);
                                        glBlendFunc(GL_SRC_ALPHA,
                                                    GL_ONE_MINUS_SRC_ALPHA);
                                        glColor4f(0.0F, 0.0F, 0.0F, 0.55F);
                                        texture_draw_empty(wx + 16.0F,
                                                           page_h - y_row
                                                           - 8.0F,
                                                           thumb_h, thumb_h);
                                        glDisable(GL_BLEND);
                                }
                                float text_x = thumb ? wx + 124.0F
                                                     : wx + 16.0F;
                                if(greyed)
                                        glColor3ub(120, 120, 120);
                                else
                                        glColor3ub(255, 255, 255);
                                font_render(text_x,
                                            page_h - (y_row + 10.0F), 16.0F,
                                            (char*)it->name);
                                font_render(wx + w - 170.0F,
                                            page_h - (y_row + 10.0F), 16.0F,
                                            price_text);
                                /* The description wraps like the page's own
                                   words, grey to the greyed card. */
                                float desc_y = page_h - (y_row + 32.0F);
                                td_page_line(it->desc, strlen(it->desc),
                                             text_x,
                                             w - 210.0F - (text_x - wx),
                                             &desc_y, cards_gl_top,
                                             cards_gl_bottom);
                                glColor3ub(255, 255, 255);
                                /* The Buy button of a card not owned yet,
                                   the veiled cards excepted. */
                                if(!greyed && td_store_buy_count
                                   < SMOKE_STORE_CATALOG) {
                                        int slot = td_store_buy_count;
                                        float* rect =
                                                td_store_buy_rects[slot];
                                        td_store_buy_item[slot] = i;
                                        rect[0] = wx + w - 74.0F;
                                        rect[1] = y_row + 42.0F;
                                        rect[2] = 58.0F;
                                        rect[3] = 24.0F;
                                        td_store_buy_count++;
                                        font_centered(wx + w - 45.0F,
                                                      page_h - (y_row + 54.0F),
                                                      16.0F, "[ Buy ]");
                                }
                        }
                        y_row += row_h;
                        used += row_h;
                }
        }
        /* The wheel's scroll clamps to the cards the shelf holds. */
        float shelf_h = cards_bottom - cards_top;
        if(used < shelf_h)
                td_store_scroll = 0.0F;
        else if(td_store_scroll > used - shelf_h)
                td_store_scroll = used - shelf_h;
        font_centered(page_w * 0.5F, 26.0F, 16.0F,
                      "Any key closes. The wheel turns the shelf.");
}
static void hud_ingame_render(mu_Context* ctx, float scalex, float scalef) {
        if(local_player_id < 0 || local_player_id >= PLAYERS_MAX)
                return; /* no valid local player to render a HUD for */
        g_hud_game_scale = hud_game_scale();
        scalex *= g_hud_game_scale;
        scalef *= g_hud_game_scale;
        // window_mousemode(camera_mode==CAMERAMODE_SELECTION?WINDOW_CURSOR_ENABLED:WINDOW_CURSOR_DISABLED);

        /* Fixed-function world/model rendering can leave the texture combiner
           in a non-HUD mode. Restore standard modulation for legacy drawing. */
        hud_fixed_texture_modulate();

        /* Teamplay lifetimes use the pause-aware game clock. */
        float tp_now = game_time();
        float tp_dt = fmaxf(0.f, tp_now - teamplay_last_tick);
        teamplay_last_tick = tp_now;
        /* Keep the hold state tied to the physical key, not to a remembered
           key-down event that might outlive a focus or HUD change. */
        teamplay_overlay_hold(!demo_is_playing() && network_connected && network_logged_in
                && !network_map_transfer && camera_mode == CAMERAMODE_FPS
                && players[local_player_id].team != TEAM_SPECTATOR && !show_exit
                && !cp_open && chat_input_mode == CHAT_NO_INPUT && screen_current == SCREEN_NONE
                && window_key_down(WINDOW_KEY_TEAM_OVERLAY));
        /* Markers expire in real game time even after a slow/minimized frame;
           only the menu's cosmetic animation needs a bounded frame delta. */
        if(!demo_is_playing()) teamplay_tick(tp_dt);
        /* A server's menu may be open on a context the client's own has no pies
           for, so only the built-in menu is dropped on death or spectating. */
        if(pie_menu_opened() && (!network_connected || !network_logged_in || network_map_transfer
           || show_exit || cp_open || td_intro_open || td_store_open || chat_input_mode != CHAT_NO_INPUT || screen_current != SCREEN_NONE
           || demo_is_playing()
           || (!pie_menu_server_menu()
               && (players[local_player_id].team == TEAM_SPECTATOR || camera_mode == CAMERAMODE_SPECTATOR
                   || camera_mode == CAMERAMODE_BODYVIEW)))) pie_menu_close(false);
        pie_menu_update(fminf(.25f, tp_dt));

        /* Close the colour selector as soon as it no longer applies: tool
           switched, died, became spectator, chat/menu/team screen opened. */
        if(cp_open) {
                struct Player* lp = &players[local_player_id];
                if(show_exit) {
                        hud_colorpicker_close(0); /* menu owns the cursor now */
                } else if(lp->held_item != TOOL_BLOCK || !lp->alive || lp->team == TEAM_SPECTATOR
                          || camera_mode != CAMERAMODE_FPS || screen_current != SCREEN_NONE
                          || chat_input_mode != CHAT_NO_INPUT || network_map_transfer) {
                        hud_colorpicker_close(1);
                }
        }

        hud_active->render_localplayer = players[local_player_id].team != TEAM_SPECTATOR
                && (screen_current == SCREEN_NONE || camera_mode != CAMERAMODE_FPS);

        if(settings.player_stats) {
                if(!network_connected || !network_logged_in
                   || players[local_player_id].team == TEAM_SPECTATOR) {
                        player_stats_reset();
                        player_stats_last_x = players[local_player_id].pos.x;
                        player_stats_last_y = players[local_player_id].pos.y;
                        player_stats_last_z = players[local_player_id].pos.z;
                } else {
                        float dx = players[local_player_id].pos.x - player_stats_last_x;
                        float dy = players[local_player_id].pos.y - player_stats_last_y;
                        float dz = players[local_player_id].pos.z - player_stats_last_z;
                        float dist = sqrt(dx*dx + dy*dy + dz*dz);
                        if(dist < 10.0F) {
                                player_stats_distance += dist;
                        }
                        player_stats_last_x = players[local_player_id].pos.x;
                        player_stats_last_y = players[local_player_id].pos.y;
                        player_stats_last_z = players[local_player_id].pos.z;
                }
                float now = window_time();
                float dt = now - particle_stats_last_time;
                if(dt >= 0.5F) {
                        particle_stats_created_per_second = (particle_stats_total_created - particle_stats_last_total) / dt;
                        particle_stats_last_total = particle_stats_total_created;
                        particle_stats_last_time = now;
                }
        }

        if(window_key_down(WINDOW_KEY_NETWORKSTATS)) {
                if(network_map_transfer)
                        glColor3f(1.0F, 1.0F, 1.0F);
                else
                        glColor3f(0.0F, 0.0F, 0.0F);
                glEnable(GL_DEPTH_TEST);
                glColorMask(0, 0, 0, 0);
                texture_draw_empty(8.0F * scalex, 380.0F * scalef, 160.0F * scalef, 160.0F * scalef);
                glColorMask(1, 1, 1, 1);
                glDepthFunc(GL_NOTEQUAL);
                texture_draw_empty(7.0F * scalex, 381.0F * scalef, 162.0F * scalef, 162.0F * scalef);
                glDepthFunc(GL_LEQUAL);
                glDisable(GL_DEPTH_TEST);
                font_select(FONT_FIXEDSYS);
                char dbg_str[32];

                int max = 0;
                for(int k = 0; k < 40; k++) {
                        max = max(max, network_stats[k].ingoing + network_stats[k].outgoing);
                }
                if(max == 0) max = 1; /* avoid division by zero when idle */
                for(int k = 0; k < 40; k++) {
                        float in_h = (float)(network_stats[39 - k].ingoing) / max * 160.0F;
                        float out_h = (float)(network_stats[39 - k].ingoing + network_stats[39 - k].outgoing) / max * 160.0F;
                        float ping_h = min(network_stats[39 - k].avg_ping / 25.0F, 160.0F);

                        glColor3f(0.0F, 0.0F, 1.0F);
                        texture_draw_empty(8.0F * scalex + 4 * k * scalef, (220.0F + out_h) * scalef, 4.0F * scalef,
                                                           out_h * scalef);
                        if(!k) {
                                sprintf(dbg_str, "out: %i b/s", network_stats[1].outgoing);
                                font_render(8.0F * scalex + 80 * scalef, 212.0F * scalef, 16.0F, dbg_str);
                        }

                        glColor3f(0.0F, 1.0F, 0.0F);
                        texture_draw_empty(8.0F * scalex + 4 * k * scalef, (220.0F + in_h) * scalef, 4.0F * scalef, in_h * scalef);
                        if(!k) {
                                sprintf(dbg_str, "in: %i b/s", network_stats[1].ingoing);
                                font_render(8.0F * scalex, 212.0F * scalef, 16.F, dbg_str);
                        }

                        glColor3f(1.0F, 0.0F, 0.0F);
                        texture_draw_empty(8.0F * scalex + 4 * k * scalef, (220.0F + ping_h) * scalef, 4.0F * scalef,
                                                           ping_h * scalef);
                        if(!k) {
                                sprintf(dbg_str, "ping: %i", network_stats[1].avg_ping);
                                font_render(8.0F * scalex, 202.0F * scalef, 16.F, dbg_str);
                        }
                }
                font_select(FONT_FIXEDSYS);
                glColor3f(1.0F, 1.0F, 1.0F);
        }

        if(network_map_transfer || daytime_weather_awaiting_sky()) {
                /* The loading screen is a fixed composition; it must ignore
                   the in-game HUD scale or its splash drifts off-screen. */
                float loading_scalef = settings.window_height / 600.0F;
                /* REMARK - THE LOADING SCREEN'S BACKDROP (read before
                   changing it):
                   The wallpaper is drawn HERE, first and ALWAYS, so the
                   loading bar sits on the picture the user actually chose
                   (a custom wallpaper in png/bg included) instead of a grey
                   accent wash or a black plate. DO NOT take it from
                   hud_common_render() behind a connection test, DO NOT
                   replace it with a flat colour, and DO NOT let the in-game
                   accent wash cover it. See hud_loading_backdrop(). */
                hud_loading_backdrop();
                if(ctx)
                        /* No second backdrop: the wallpaper is already on
                           screen, but the update popup still goes on top. */
                        hud_common_render_ex(ctx, 0);
                glColor3ub(255, 255, 255);

                texture_draw(&texture_splash_icon,
                        settings.window_width - texture_splash_icon.width - 16.F,
                        texture_splash_icon.height + 16.F,
                        texture_splash_icon.width,
                        texture_splash_icon.height
                );

                float p = (compressed_chunk_data_estimate > 0) ?
                        ((float)compressed_chunk_data_offset / (float)compressed_chunk_data_estimate) :
                        0.0F;
                float bar_height = fmaxf(8.0F, roundf(8.0F * loading_scalef));

                glColor3ub(255, 255, 255);
                texture_draw(&texture_splash,
                        (settings.window_width - settings.window_height * 4.0F / 3.0F * 0.7F) * 0.5F,
                         530 * loading_scalef,
                         settings.window_height * 4.0F / 3.0F * 0.7F,
                         settings.window_height * 0.7F);

                hud_join_loading_bar(bar_height, network_map_transfer ? p : 1.0F);

                glColor3f(1.0F, 1.0F, 1.0F);
                char str[128];
                
                if(!network_map_transfer)
                        sprintf(str, "Waiting for the server's time of day");
                else
                        sprintf(str, "Loading Map %iKB/%iKB", compressed_chunk_data_offset / 1024,
                                        compressed_chunk_data_estimate / 1024);
                font_render(4.F, bar_height + 16.F + 4.F, 16, str);

                font_select(FONT_FIXEDSYS);
        } else {
                join_displayed_progress = 0.0F;
                join_progress_time = -1.0;
                if(window_key_down(WINDOW_KEY_HIDEHUD)) {
                        hud_colorpicker_render(); /* still usable with the HUD hidden */
                        return;
                }

                /* Floating damage numbers: drawn early in the 2D pass so chat/
                   scoreboard/other HUD elements still layer on top of them. */
                damagenumbers_render();

                if(screen_current == SCREEN_TEAM_SELECT) {
                        glColor3f(1.0F, 1.0F, 1.0F);
                        char join_str[48];
                        snprintf(join_str, sizeof(join_str), "Press 1 to join %s", gamestate.team_1.name);
                        font_centered(settings.window_width / 4.0F, 61 * scalef, 16.F, join_str);
                        snprintf(join_str, sizeof(join_str), "Press 2 to join %s", gamestate.team_2.name);
                        font_centered(settings.window_width / 4.0F * 3.0F, 61 * scalef, 16.F, join_str);
                        font_centered(settings.window_width / 2.0F, 61 * scalef, 16.F, "Press 3 to spectate");
                        if(!network_logged_in)
                                font_centered(settings.window_width / 2.0F, 41 * scalef, 16.F, "Press 4 to spectate anonymously");
                        glColor3f(1.0F, 1.0F, 1.0F);
                }

                if(screen_current == SCREEN_GUN_SELECT) {
                        glColor3f(1.0F, 0.0F, 0.0F);
                        font_centered(settings.window_width / 4.0F * 1.0F, 61 * scalef, 16.F, "Press 1 to select");
                        font_centered(settings.window_width / 4.0F * 2.0F, 61 * scalef, 16.F, "Press 2 to select");
                        font_centered(settings.window_width / 4.0F * 3.0F, 61 * scalef, 16.F, "Press 3 to select");
                        glColor3f(1.0F, 1.0F, 1.0F);
                }

                // Optional compact team scores at top of screen.  This was
                // always-on in KyroSpades and cost a couple font/quad draws
                // every single gameplay frame; keep the feature, but don't
                // tax the BetterSpades-style fast HUD unless requested.
                if(settings.show_live_player_count && network_connected && network_logged_in) {
                        for(int i = 0; i < 2; i++) {
                                struct Team team;
                                float x_offset;

                                float r, g, b;

                                switch(i) {
                                        case 0: team = gamestate.team_1; x_offset = settings.window_width / 2.F - 75.F; break;
                                        case 1: team = gamestate.team_2; x_offset = settings.window_width / 2.F; break;
                                }

                                r = team.red / 255.F;
                                g = team.green / 255.F;
                                b = team.blue / 255.F;

                                char score_str[32] = {0};
                                glColor3ub(team.red, team.green, team.blue);

                                switch(gamestate.gamemode_type) {
                                        case GAMEMODE_CTF:
                                                snprintf(score_str, sizeof(score_str), "%i-%i",
                                                                 i == 0 ? gamestate.gamemode.ctf.team_1_score:
                                                                                                                            gamestate.gamemode.ctf.team_2_score,
                                                                 gamestate.gamemode.ctf.capture_limit);
                                                break;
                                        case GAMEMODE_TC: {
                                                int t = 0;
                                                for(int k = 0; k < gamestate.gamemode.tc.territory_count; k++)
                                                        if(gamestate.gamemode.tc.territory[k].team == TEAM_1)
                                                                t++;
                                                snprintf(score_str, sizeof(score_str), "%i-%i", t, gamestate.gamemode.tc.territory_count);
                                                break;
                                        }
                                        default:
                                                /* A mode this client does not know has no score
                                                   to show, and the string must never be read
                                                   uninitialised. */
                                                break;
                                }
                                if(!score_str[0])
                                        continue;

                                float score_width = font_length(16.F, score_str);
                                float box_width = score_width + 20.F;

                                glColor4f(0, 0, 0, 0.5F);
                                glEnable(GL_BLEND);
                                glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                                glColor4f(r, g, b, 1.F);
                                texture_draw_empty(x_offset, settings.window_height - 24.F, box_width, 24.F);
                                glDisable(GL_BLEND);

                                glColor3ub(255, 255, 255);
                                font_render(x_offset + 10.F, settings.window_height - 27.F, 16.0F, score_str);
                        }
                }

                int scoreboard_open = scoreboard_is_open();
                if(!scoreboard_open) {
                        scoreboard_scroll_offset = 0;
                        scoreboard_scroll_max = 0;
                        scoreboard_scroll_accum = 0.0F;
                }
                if(scoreboard_open) {
                        if(network_connected && network_logged_in) {
                                char ping_str[16];
                                snprintf(ping_str, sizeof(ping_str), "PING: %ums", network_ping());
                                glColor3f(1.0F, 0.0F, 0.0F);
                                font_centered(settings.window_width / 2.0F, settings.window_height - 4.F, 16.F, ping_str);
                        }


                        int count_team1 = 0;
                        int count_team2 = 0;
                        int count_spec = 0;
                        for(int k = 0; k < PLAYER_COUNT_MAX; k++) {
                                if(players[k].connected) {
                                        if(players[k].team == TEAM_1) {
                                                count_team1++;
                                        } else if(players[k].team == TEAM_2) {
                                                count_team2++;
                                        } else {
                                                count_spec++;
                                        }
                                }
                        }

                        /* The scoreboard has fixed pixel dimensions; anchor it
                           to the window height, ignoring the in-game HUD scale,
                           so high HUD scales cannot push it off-screen. */
                        float scoreboard_scale = (float)settings.window_height / 600.0F;
                        float scoreboard_top = 450.0F * scoreboard_scale;
                        float scoreboard_bottom = 24.0F * scoreboard_scale;
                        struct scoreboard_layout layout = scoreboard_layout_calculate(
                                count_team1, count_team2, count_spec, scoreboard_top, scoreboard_bottom);
                        int section_counts[3] = {count_team1, count_team2, count_spec};
                        int section_visible[3] = {layout.team_rows, layout.team_rows, layout.spectator_rows};
                        int section_start[3] = {0};
                        scoreboard_scroll_max = 0;
                        for(int i = 0; i < 3; i++) {
                                section_start[i] = scoreboard_scroll_start(
                                        scoreboard_scroll_offset, section_counts[i], section_visible[i]);
                                scoreboard_scroll_max = scoreboard_max_int(
                                        scoreboard_scroll_max,
                                        scoreboard_scroll_limit(section_counts[i], section_visible[i]));
                        }
                        scoreboard_scroll_offset = scoreboard_scroll_start(
                                scoreboard_scroll_offset, scoreboard_scroll_max, 0);
                        int spectator_panel_drawn = 0;

                        for(int i = 0; i < 3; i++) {
                                if(i == 2 && count_spec == 0) {
                                        continue;
                                }
                                if(i == 2)
                                        spectator_panel_drawn = 1;

                                struct Team team;
                                float x_offset;
                                float y_offset = 0;

                                float r, g, b;

                                switch(i) {
                                        case 0: team = gamestate.team_1; x_offset = settings.window_width / 2.F - 300.F; break;
                                        case 1: team = gamestate.team_2; x_offset = settings.window_width / 2.F; break;
                                        case 2: x_offset = settings.window_width / 2.F - 150.F; y_offset = layout.spectator_offset; break;
                                }

                                if(i != 2) {
                                        r = team.red / 255.F;
                                        g = team.green / 255.F;
                                        b = team.blue / 255.F;
                                } else {
                                        r = 0.1F;
                                        g = 0.1F;
                                        b = 0.1F;
                                }

                                char score_str[32] = {0};

                                if(i != 2) {
                                        switch(gamestate.gamemode_type) {
                                                case GAMEMODE_CTF:
                                                        snprintf(score_str, sizeof(score_str), "%i-%i",
                                                                        i == 0 ? gamestate.gamemode.ctf.team_1_score:
                                                                                                                                gamestate.gamemode.ctf.team_2_score,
                                                                        gamestate.gamemode.ctf.capture_limit);
                                                        break;
                                                case GAMEMODE_TC: {
                                                        int t = 0;
                                                        for(int k = 0; k < gamestate.gamemode.tc.territory_count; k++)
                                                                if(gamestate.gamemode.tc.territory[k].team == TEAM_1)
                                                                        t++;
                                                        snprintf(score_str, sizeof(score_str), "%i-%i", t, gamestate.gamemode.tc.territory_count);
                                                        break;
                                                }
                                                default:
                                                        /* An unknown mode has no score to show, and
                                                           the string must never be read uninitialised. */
                                                        break;
                                        }
                                }

                                float panel_top = scoreboard_top - y_offset;
                                glEnable(GL_BLEND);
                                glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                                glColor4f(r, g, b, 1.0F);
                                texture_draw_empty(x_offset, panel_top, 300.0F, SCOREBOARD_HEADER_HEIGHT);
                                for(int row = 0; row < section_visible[i]; row++) {
                                        /* Absolute row parity keeps a player's shade stable while
                                           scrolling instead of repainting the visible rows. */
                                        float shade = ((section_start[i] + row) & 1) ? 0.45F : 0.75F;
                                        glColor4f(r * shade, g * shade, b * shade, 0.80F);
                                        texture_draw_empty(x_offset,
                                                           panel_top - SCOREBOARD_HEADER_HEIGHT
                                                                   - SCOREBOARD_ROW_HEIGHT * row,
                                                           300.0F, SCOREBOARD_ROW_HEIGHT);
                                }
                                glDisable(GL_BLEND);

                                glColor3ub(255, 255, 255);
                                float header_text_y = panel_top - scoreboard_center_offset(
                                        SCOREBOARD_HEADER_HEIGHT, SCOREBOARD_TEXT_HEIGHT);
                                if(i != 2) {
                                        char header_str[64];
                                        if(score_str[0])
                                                snprintf(header_str, sizeof(header_str), "%s (%s)", team.name, score_str);
                                        else
                                                snprintf(header_str, sizeof(header_str), "%s", team.name);
                                        font_centered(x_offset + 150.0F, header_text_y,
                                                      SCOREBOARD_TEXT_HEIGHT, header_str);
                                } else {
                                        font_centered(x_offset + 150.0F, header_text_y,
                                                      SCOREBOARD_TEXT_HEIGHT, "Spectator");
                                }
                        }

                        struct player_table pt[PLAYER_COUNT_MAX] = {0};
                        int connected = 0;
                        for(int k = 0; k < PLAYER_COUNT_MAX; k++) {
                                if(players[k].connected) {
                                        pt[connected].id = k;
                                        pt[connected++].score = players[k].score;
                                }
                        }
                        qsort(pt, connected, sizeof(struct player_table), playertable_sort);

                        int section_rows[3] = {0};
                        for(int k = 0; k < connected; k++) {
                                int section;
                                float x_offset;
                                float y_offset = 0.F;

                                switch(players[pt[k].id].team) {
                                        case TEAM_1: section = 0; x_offset = settings.window_width / 2.F - 300.F; break;
                                        case TEAM_2: section = 1; x_offset = settings.window_width / 2.F; break;
                                        default:
                                        case TEAM_SPECTATOR: section = 2; x_offset = settings.window_width / 2.F - 150.F; y_offset = layout.spectator_offset; break;
                                }
                                int row = section_rows[section]++;
                                if(row < section_start[section]
                                   || row >= section_start[section] + section_visible[section])
                                        continue;
                                int visible_row = row - section_start[section];
                                float row_top = scoreboard_top - y_offset - SCOREBOARD_HEADER_HEIGHT
                                        - SCOREBOARD_ROW_HEIGHT * visible_row;
                                float row_text_y = row_top - scoreboard_center_offset(
                                        SCOREBOARD_ROW_HEIGHT, SCOREBOARD_TEXT_HEIGHT);
                                if(pt[k].id == local_player_id)
                                        glColor3f(1.0F, 1.0F, 0.0F);
                                else if(!players[pt[k].id].alive)
                                        glColor3f(0.6F, 0.6F, 0.6F);
                                else
                                        glColor3f(1.0F, 1.0F, 1.0F);
                                char id_str[16];
                                sprintf(id_str, "#%i", pt[k].id);
                                glEnable(GL_BLEND);
                                glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                                glColor4f(1.F, 1.F, 1.F, 0.7F);
                                font_render(x_offset + 8.0F, row_text_y,
                                            SCOREBOARD_TEXT_HEIGHT, id_str);

                                if(players[pt[k].id].alive) {
                                        glColor3f(1.F, 1.F, 1.F);
                                } else {
                                        glColor4f(1.F, 1.F, 1.F, 0.5F);
                                }

                                int intel_held = section != 2 && gamestate.gamemode_type == GAMEMODE_CTF
                                        && ((TEAM_1_INTEL_HELD(gamestate.gamemode.ctf)
                                                     && gamestate.gamemode.ctf.team_1_intel_location.held.player_id == pt[k].id)
                                                || (TEAM_2_INTEL_HELD(gamestate.gamemode.ctf)
                                                        && gamestate.gamemode.ctf.team_2_intel_location.held.player_id == pt[k].id));
                                font_centered(x_offset + 150.0F, row_text_y,
                                              SCOREBOARD_TEXT_HEIGHT, players[pt[k].id].name);
                                glDisable(GL_BLEND);
                                if(section != 2) {
                                        sprintf(id_str, "%u", pt[k].score);
                                        font_render(x_offset + 300.0F
                                                            - font_length(SCOREBOARD_TEXT_HEIGHT, id_str) - 8.0F,
                                                    row_text_y, SCOREBOARD_TEXT_HEIGHT, id_str);
                                }
                                if(intel_held) {
                                        texture_draw(&texture_intel,
                                                     x_offset + 300.0F - font_length(SCOREBOARD_TEXT_HEIGHT, id_str)
                                                             - 8.0F - SCOREBOARD_INTEL_RESERVE,
                                                     row_top - scoreboard_center_offset(SCOREBOARD_ROW_HEIGHT, 18.0F),
                                                     18.0F, 18.0F);
                                }
                        }

                        /* A narrow thumb makes overflow and the current scroll
                           position discoverable without taking a column away from
                           player names or scores. */
                        glEnable(GL_BLEND);
                        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                        for(int i = 0; i < 3; i++) {
                                int limit = scoreboard_scroll_limit(section_counts[i], section_visible[i]);
                                if(limit <= 0 || section_visible[i] <= 0)
                                        continue;
                                float x_offset = i == 0 ? settings.window_width / 2.0F - 300.0F
                                        : i == 1 ? settings.window_width / 2.0F
                                        : settings.window_width / 2.0F - 150.0F;
                                float y_offset = i == 2 ? layout.spectator_offset : 0.0F;
                                float track_top = scoreboard_top - y_offset - SCOREBOARD_HEADER_HEIGHT;
                                float track_height = section_visible[i] * SCOREBOARD_ROW_HEIGHT;
                                float thumb_height = fmaxf(6.0F,
                                        track_height * section_visible[i] / section_counts[i]);
                                float thumb_top = track_top
                                        - (track_height - thumb_height) * section_start[i] / limit;
                                glColor4f(0.0F, 0.0F, 0.0F, 0.35F);
                                texture_draw_empty(x_offset + 296.0F, track_top, 4.0F, track_height);
                                glColor4f(1.0F, 1.0F, 1.0F, 0.75F);
                                texture_draw_empty(x_offset + 297.0F, thumb_top, 2.0F, thumb_height);
                        }
                        glDisable(GL_BLEND);

                        /* One outer frame for the two-team table, boxed headers,
                           and a single center split. Player rows stay unoutlined. */
                        float team_left = settings.window_width / 2.0F - 300.0F;
                        scoreboard_draw_box_outline(team_left, scoreboard_top,
                                                    600.0F, layout.team_height);
                        scoreboard_draw_box_outline(team_left, scoreboard_top,
                                                    300.0F, SCOREBOARD_HEADER_HEIGHT);
                        scoreboard_draw_box_outline(team_left + 300.0F, scoreboard_top,
                                                    300.0F, SCOREBOARD_HEADER_HEIGHT);
                        glColor4f(0.0F, 0.0F, 0.0F, 1.0F);
                        scoreboard_draw_solid_rect(settings.window_width / 2.0F - SCOREBOARD_BORDER_WIDTH * 0.5F,
                                                   scoreboard_top, SCOREBOARD_BORDER_WIDTH, layout.team_height);
                        if(spectator_panel_drawn) {
                                float spectator_left = settings.window_width / 2.0F - 150.0F;
                                float spectator_top = scoreboard_top - layout.spectator_offset;
                                scoreboard_draw_box_outline(spectator_left, spectator_top,
                                                            300.0F, layout.spectator_height);
                                scoreboard_draw_box_outline(spectator_left, spectator_top,
                                                            300.0F, SCOREBOARD_HEADER_HEIGHT);
                        }
                        glColor4f(1.0F, 1.0F, 1.0F, 1.0F);
                }

                int is_local = (camera_mode == CAMERAMODE_FPS) || (cameracontroller_bodyview_player == local_player_id);
                int local_id = (camera_mode == CAMERAMODE_FPS) ? local_player_id : cameracontroller_bodyview_player;

                if(camera_mode == CAMERAMODE_BODYVIEW
                   || (camera_mode == CAMERAMODE_SPECTATOR && cameracontroller_bodyview_mode)) {
                        const bool show_spectating_name = cameracontroller_bodyview_player != local_player_id;
                        const float name_height = 22.0F;
                        const float name_top = 4.0F + name_height;
                        if(show_spectating_name) {
                                font_select(FONT_FIXEDSYS);
                                char bv_buf[64];
                                snprintf(bv_buf, sizeof(bv_buf), "Spectating %s", players[cameracontroller_bodyview_player].name);
                                float bv_nh = name_height;
                                float bv_nx = settings.window_width / 2.0F - font_length(bv_nh, bv_buf) / 2.0F;
                                float bv_ny = name_top;
                                unsigned char bv_r = 255, bv_g = 255, bv_b = 255;
                                switch(players[cameracontroller_bodyview_player].team) {
                                        case TEAM_1: bv_r = gamestate.team_1.red; bv_g = gamestate.team_1.green; bv_b = gamestate.team_1.blue; break;
                                        case TEAM_2: bv_r = gamestate.team_2.red; bv_g = gamestate.team_2.green; bv_b = gamestate.team_2.blue; break;
                                }
                                glColor3ub(bv_r, bv_g, bv_b);
                                font_render(bv_nx - 1.F, bv_ny, bv_nh, bv_buf);
                                font_render(bv_nx + 1.F, bv_ny, bv_nh, bv_buf);
                                font_render(bv_nx, bv_ny - 1.F, bv_nh, bv_buf);
                                font_render(bv_nx, bv_ny + 1.F, bv_nh, bv_buf);
                                glColor3ub(255, 255, 255);
                                font_render(bv_nx, bv_ny, bv_nh, bv_buf);
                        }
                        font_select(FONT_FIXEDSYS);
                        mu_Color color = mu_accent_color(1.F, 255);
                        glColor3ub(color.r, color.g, color.b);
                        font_centered(settings.window_width / 2.0F, settings.window_height, 16.0F,
                                                  "Click to switch players");
                        if(window_time() - local_player_death_time <= local_player_respawn_time) {
                                glColor3f(1.0F, 0.0F, 0.0F);
                                int cnt = local_player_respawn_time - (int)(window_time() - local_player_death_time);
                                char coin[24];
                                snprintf(coin, sizeof(coin), "INSERT COIN:%i", cnt);
                                float coin_height = 53.0F * scalef;
                                float coin_top = coin_height * (cameracontroller_bodyview_mode ? 2.0F : 1.0F);
                                if(show_spectating_name)
                                        coin_top = fmaxf(coin_top, name_top + 8.0F + coin_height);
                                font_centered(settings.window_width / 2.0F, coin_top, coin_height, coin);
                                if(local_player_respawn_cnt_last != cnt) {
                                        if(cnt < 4) {
                                                sound_create(SOUND_LOCAL, (cnt == 1) ? &sound_beep1 : &sound_beep2, 0.0F, 0.0F, 0.0F);
                                        }
                                        local_player_respawn_cnt_last = cnt;
                                }
                        }
                        glColor3f(1.0F, 1.0F, 1.0F);
                }

                if(camera_mode == CAMERAMODE_SPECTATOR && !cameracontroller_bodyview_mode
                   && player_intersection_type >= 0 && player_intersection_player >= 0
                   && player_intersection_player < PLAYERS_MAX
                   && players[player_intersection_player].team != TEAM_SPECTATOR) {
                        font_select(FONT_FIXEDSYS);
                        char hv_buf[64];
                        snprintf(hv_buf, sizeof(hv_buf), "Spectating %s", players[player_intersection_player].name);
                        float hv_nh = 22.F;
                        float hv_nx = settings.window_width / 2.0F - font_length(hv_nh, hv_buf) / 2.0F;
                        float hv_ny = 4.F + hv_nh;
                        unsigned char hv_r = 255, hv_g = 255, hv_b = 255;
                        switch(players[player_intersection_player].team) {
                                case TEAM_1: hv_r = gamestate.team_1.red; hv_g = gamestate.team_1.green; hv_b = gamestate.team_1.blue; break;
                                case TEAM_2: hv_r = gamestate.team_2.red; hv_g = gamestate.team_2.green; hv_b = gamestate.team_2.blue; break;
                        }
                        glColor3ub(hv_r, hv_g, hv_b);
                        font_render(hv_nx - 1.F, hv_ny, hv_nh, hv_buf);
                        font_render(hv_nx + 1.F, hv_ny, hv_nh, hv_buf);
                        font_render(hv_nx, hv_ny - 1.F, hv_nh, hv_buf);
                        font_render(hv_nx, hv_ny + 1.F, hv_nh, hv_buf);
                        glColor3ub(255, 255, 255);
                        font_render(hv_nx, hv_ny, hv_nh, hv_buf);
                }

                if(camera_mode == CAMERAMODE_FPS
                   || ((camera_mode == CAMERAMODE_BODYVIEW || camera_mode == CAMERAMODE_SPECTATOR)
                           && cameracontroller_bodyview_mode)) {
                        glColor3f(1.0F, 1.0F, 1.0F);

                        /* camera_ads_scope_progress stays > 0 for 150 ms after RMB is
                           released, so the scope shrinks away instead of vanishing. */
                        if(settings.iron_sight && players[local_id].held_item == TOOL_GUN
                           && camera_ads_scope_progress > 0.0F
                           && players[local_id].alive) {
                                struct texture* zoom;
                                switch(players[local_id].weapon) {
                                        case WEAPON_RIFLE: zoom = &texture_zoom_semi; break;
                                        case WEAPON_SMG: zoom = &texture_zoom_smg; break;
                                        case WEAPON_SHOTGUN: zoom = &texture_zoom_shotgun; break;
                                }
                                float last_shot = is_local ? weapon_last_shot : players[local_id].gun_shoot_timer;
                                float zoom_factor = fmax(
                                        0.25F * (1.0F - ((window_time() - last_shot) / weapon_delay(players[local_id].weapon))) + 1.0F,
                                        1.0F);
                                float current_zoom_factor = zoom_factor;
                                float aspect_ratio = (float)zoom->width / (float)zoom->height;
                                float size_scale = 1.0F;

                                if(settings.ads_zoom_animation) {
                                        // Smoothstepped 0..1, animates on press AND release
                                        float ads_scale_smooth = camera_ads_scope_progress;
                                        current_zoom_factor = 1.0F + (zoom_factor - 1.0F) * ads_scale_smooth;
                                        // Scale the image size from 0.5x to 1.0x during ADS transition
                                        size_scale = 0.5F + 0.5F * ads_scale_smooth;
                                }

                                texture_draw(zoom, (settings.window_width - settings.window_height * aspect_ratio * current_zoom_factor * size_scale) / 2.0F,
                                                         settings.window_height * (current_zoom_factor * size_scale * 0.5F + 0.5F),
                                                         settings.window_height * aspect_ratio * current_zoom_factor * size_scale, settings.window_height * current_zoom_factor * size_scale);
                                texture_draw_sector(zoom, 0, settings.window_height * (current_zoom_factor * size_scale * 0.5F + 0.5F),
                                                                        (settings.window_width - settings.window_height * aspect_ratio * current_zoom_factor * size_scale)
                                                                                / 2.0F,
                                                                        settings.window_height * current_zoom_factor * size_scale, 0.0F, 0.0F, 1.0F / (float)zoom->width, 1.0F);
                                texture_draw_sector(
                                        zoom, (settings.window_width + settings.window_height * aspect_ratio * current_zoom_factor * size_scale) / 2.0F,
                                        settings.window_height * (current_zoom_factor * size_scale * 0.5F + 0.5F),
                                        (settings.window_width - settings.window_height * aspect_ratio * current_zoom_factor * size_scale) / 2.0F,
                                        settings.window_height * current_zoom_factor * size_scale, (float)(zoom->width - 1) / (float)zoom->width, 0.0F,
                                        1.0F / (float)zoom->width, 1.0F);
                        } else {
                                if(settings.free_aim && camera_mode == CAMERAMODE_FPS) {
                                        float sx, sy;
                                        if(hud_project_aim(camera_crosshair_rot_x, camera_crosshair_rot_y, &sx, &sy)) {
                                                /* Draw only the actual shot direction.  A second eased
                                                   muzzle marker looked cool, but made it unclear where
                                                   bullets would land. */
                                                if(settings.custom_crosshair) {
                                                        float dyn = tactical_sprint_amount;
                                                        if(is_local && players[local_id].held_item == TOOL_GUN) {
                                                                float delay = weapon_delay(players[local_id].weapon);
                                                                float since = (float)(window_time() - weapon_last_shot);
                                                                if(delay > 0.0F && since >= 0.0F && since < delay)
                                                                        dyn += 1.0F - since / delay;
                                                        }
                                                        dyn += 1.0F - weapon_raise_state;
                                                        /* hud_project_aim returns GL bottom-up Y;
                                                           the target geometry expects top-down. */
                                                        hud_custom_crosshair_draw(&settings, sx,
                                                                (float)settings.window_height - sy, dyn);
                                                } else {
                                                        glColor3f(1.0F, 1.0F, 1.0F);
                                                        hud_draw_target_at(sx, sy, 20.0F);
                                                }
                                        }
                                } else {
                                        if(settings.custom_crosshair) {
                                                float dyn = tactical_sprint_amount;
                                                if(is_local && players[local_id].held_item == TOOL_GUN) {
                                                        float delay = weapon_delay(players[local_id].weapon);
                                                        float since = (float)(window_time() - weapon_last_shot);
                                                        if(delay > 0.0F && since >= 0.0F && since < delay)
                                                                dyn += 1.0F - since / delay;
                                                }
                                                dyn += 1.0F - weapon_raise_state;
                                                hud_custom_crosshair_draw(&settings,
                                                        settings.window_width * 0.5F, settings.window_height * 0.5F, dyn);
                                        } else {
                                                hud_draw_target_at(settings.window_width * 0.5F, settings.window_height * 0.5F,
                                                                   (float)texture_target.width);
                                        }
                                }
                        }

                        hud_ammo_crosshair_render(scalef);

                        if(window_time() - local_player_last_damage_timer <= 0.5F && is_local) {
                                float ang = atan2(players[local_player_id].orientation.z, players[local_player_id].orientation.x)
                                        - atan2(camera_z - local_player_last_damage_z, camera_x - local_player_last_damage_x) + PI;
                                texture_draw_rotated(&texture_indicator, settings.window_width / 2.0F, settings.window_height / 2.0F,
                                                                         200, 200, ang);
                        }

                        int health
                                = is_local ? (players[local_id].alive ? local_player_health : 0) : (players[local_id].alive ? 100 : 0);

                        if(health <= 30)
                                glColor3f(1, 0, 0);
                        else if(health <= 50)
                                glColor3f(1, 0.5F, 0);
                        else
                                glColor3f(1, 1, 1);

                        font_select(FONT_FANTASY);
                        char hp[8];
                        snprintf(hp, sizeof(hp), "%i", health);
                        float hs = g_hud_game_scale;
                        float health_top = (settings.healthbar ? 60.0F : 40.0F) * hs;
                        float hud_icon_w = 36.0F * hs;
                        float hud_icon_h = 32.0F * hs;
                        float hud_text_h = 30.0F * hs;
                        hud_texture_draw(&texture_health, 8.F * hs, health_top, hud_icon_w, hud_icon_h);
                        hud_font_render(48.F * hs, health_top - 2.0F * hs, hud_text_h, hp, 1.F);
                        if(settings.healthbar)
                                hud_healthbar_render(health);

                        char item_mini_str[32];
                        struct texture* item_mini;

                        struct Team* team = players[local_id].team == 0 ? &gamestate.team_1: &gamestate.team_2;
                        glColor3ub(LIGHTEN(team->red), LIGHTEN(team->green), LIGHTEN(team->blue));

                        switch(players[local_id].held_item) {
                                default:
                                case TOOL_BLOCK: /* falls through: same icon */
                                case TOOL_SPADE:
                                        item_mini = &texture_block;
                                        glColor3ub(players[local_player_id].block.red, players[local_player_id].block.green, players[local_player_id].block.blue);
                                        sprintf(item_mini_str, "%i", is_local ? local_player_blocks : 50);
                                        break;
                                case TOOL_GRENADE:
                                        item_mini = &texture_grenade;
                                        sprintf(item_mini_str, "%i", is_local ? local_player_grenades : 3);
                                        break;
                                case TOOL_GUN: {
                                        int ammo = is_local ? local_player_ammo : players[local_id].ammo;
                                        int ammo_reserve = is_local ? local_player_ammo_reserved : players[local_id].ammo_reserved;
                                        if(is_local && aimtrainer_active())
                                                strcpy(item_mini_str, "Unlimited");
                                        else
                                                sprintf(item_mini_str, "%i/%i", ammo, ammo_reserve);
                                        switch(players[local_id].weapon) {
                                                case WEAPON_RIFLE: item_mini = &texture_ammo_semi; break;
                                                case WEAPON_SMG: item_mini = &texture_ammo_smg; break;
                                                case WEAPON_SHOTGUN: item_mini = &texture_ammo_shotgun; break;
                                        }
                                        if(ammo == 0)
                                                glColor3f(1.0F, 0.0F, 0.0F);
                                        break;
                                }
                        }

                        hud_texture_draw(item_mini, settings.window_width - hud_icon_w - 8.F * hs,
                                item_mini->height * hs + 8.F * hs, hud_icon_w, hud_icon_h);
                        /* The block icon stays tinted with the held block's
                           color, but the counter text must stay readable --
                           e.g. when you copy the ground's (dark) color, a
                           dark number would vanish against the HUD. */
                        if(players[local_id].held_item == TOOL_BLOCK)
                                glColor3f(1.0F, 1.0F, 1.0F);
                        hud_font_render(settings.window_width - hud_icon_w - 12.F * hs
                                        - font_length(hud_text_h, item_mini_str), 37.F * hs,
                                        hud_text_h, item_mini_str, 1.F);
                        font_select(FONT_FIXEDSYS);
                        glColor3f(1.0F, 1.0F, 1.0F);

                        float gmi_y = 54.F * g_hud_game_scale;

                        if(players[local_id].held_item == TOOL_BLOCK) {
                                /* Border first, palette second: transparent padding reveals
                                   the outline while the actual color remains unobscured. */
                                palette_draw_selection_border(players[local_id].block.packed);
                                glColor3f(1.0F, 1.0F, 1.0F);
                                texture_draw(&texture_color_selection, palette_left(), palette_top(),
                                                         palette_size(), palette_size());
                                glColor3f(1.0F, 1.0F, 1.0F);
#ifndef USE_TOUCH
                                /* Hint above the palette for the advanced colour selector
                                   (only for your own player, and not while it's open). */
                                if(is_local && camera_mode == CAMERAMODE_FPS && !cp_open) {
                                        char cp_key[32] = "C";
                                        struct config_key_pair* ck = config_key(WINDOW_KEY_COLORPICKER);
                                        if(ck)
                                                window_keyname(ck->def, cp_key, sizeof(cp_key));
                                        char cp_hint[96];
                                        snprintf(cp_hint, sizeof(cp_hint), "Press %s to open advanced selector", cp_key);
                                        float hs = fmaxf(10.0F, roundf(palette_cell() * 0.6F));
                                        font_select(FONT_FIXEDSYS);
                                        glColor3f(1.0F, 1.0F, 1.0F);
                                        hud_font_render_outlined(
                                                palette_left() + (palette_size() - font_length(hs, cp_hint)) * 0.5F,
                                                palette_top() + hs + 4.0F, hs, cp_hint, 0.8F);
                                }
#endif
                        }

                        if(settings.show_live_player_count) {
                                unsigned int team1_alive = 0;
                                unsigned int team2_alive = 0;
                                for(int k = 0; k < PLAYER_COUNT_MAX; k++) {
                                        if(players[k].connected && players[k].alive) {
                                                if(players[k].team == TEAM_1) {
                                                        team1_alive++;
                                                } else if(players[k].team == TEAM_2) {
                                                        team2_alive++;
                                                }
                                        }
                                }

                                char count[16];
                                snprintf(count, sizeof(count), "%u", team1_alive);

                                font_select(FONT_FANTASY);
                                glColor3ub(gamestate.team_1.red, gamestate.team_1.green, gamestate.team_1.blue);
                                // helmet and text
                                float hs = g_hud_game_scale;
                                texture_draw_empty(settings.window_width - 8.F * hs - 32.F * hs,
                                                   gmi_y + 32.F * hs, 32.F * hs, 16.F * hs);
                                glColor3ub(255, 255, 255);
                                hud_font_render(settings.window_width - 8.F * hs - 32.F * hs - 5.F * hs
                                                - font_length(30.F * hs, count), gmi_y + 28.F * hs, 30.F * hs, count, .4F);

                                // skin
                                glColor3ub(222, 200, 141);
                                texture_draw_empty(settings.window_width - 8.F * hs - 32.F * hs, gmi_y + 16.F * hs, 32.F * hs, 16.F * hs);

                                // eyes
                                glColor3ub(0, 0, 0);
                                texture_draw_empty(settings.window_width - 8.F * hs - 26.F * hs, gmi_y + 16.F * hs, 6.F * hs, 6.F * hs);
                                texture_draw_empty(settings.window_width - 8.F * hs - 11.F * hs, gmi_y + 16.F * hs, 6.F * hs, 6.F * hs);
                                // shadow
                                texture_draw_empty(settings.window_width - 8.F * hs - 32.F * hs, gmi_y, 32.F * hs, 2.F * hs);

                                // team 2
                                gmi_y += 40.F * hs;

                                snprintf(count, sizeof(count), "%u", team2_alive);
                                font_select(FONT_FANTASY);
                                glColor3ub(gamestate.team_2.red, gamestate.team_2.green, gamestate.team_2.blue);
                                // helmet and text
                                texture_draw_empty(settings.window_width - 8.F * hs - 32.F * hs,
                                                   gmi_y + 32.F * hs, 32.F * hs, 16.F * hs);
                                glColor3ub(255, 255, 255);
                                hud_font_render(settings.window_width - 8.F * hs - 32.F * hs - 5.F * hs
                                                - font_length(30.F * hs, count), gmi_y + 28.F * hs, 30.F * hs, count, .4F);

                                // skin
                                glColor3ub(222, 200, 141);
                                texture_draw_empty(settings.window_width - 8.F * hs - 32.F * hs, gmi_y + 16.F * hs, 32.F * hs, 16.F * hs);

                                // eyes
                                glColor3ub(0, 0, 0);
                                texture_draw_empty(settings.window_width - 8.F * hs - 26.F * hs, gmi_y + 16.F * hs, 6.F * hs, 6.F * hs);
                                texture_draw_empty(settings.window_width - 8.F * hs - 11.F * hs, gmi_y + 16.F * hs, 6.F * hs, 6.F * hs);
                                // shadow
                                texture_draw_empty(settings.window_width - 8.F * hs - 32.F * hs, gmi_y, 32.F * hs, 2.F * hs);
                        }
                }

                char trainer_status[96];
                if(aimtrainer_status(trainer_status, sizeof(trainer_status))) {
                        font_select(FONT_FIXEDSYS);
                        glColor3ub(255, 255, 255);
                        hud_font_render_centered(settings.window_width * 0.5F,
                                                 settings.window_height - 24.F, 20.F, trainer_status, 0.8F);
                }

                if(camera_mode == CAMERAMODE_SPECTATOR && spec_color_palette_time > window_time()) {
                        unsigned int cur = rgb((int)(fog_color[0] * 255.0F + 0.5F), (int)(fog_color[1] * 255.0F + 0.5F),
                                                                   (int)(fog_color[2] * 255.0F + 0.5F));
                        palette_draw_selection_border(cur);
                        glColor3f(1.0F, 1.0F, 1.0F);
                        texture_draw(&texture_color_selection, palette_left(), palette_top(),
                                                 palette_size(), palette_size());
                        glColor3f(1.0F, 1.0F, 1.0F);
                }

                if(settings.player_stats && network_connected && network_logged_in
                   && players[local_player_id].team != TEAM_SPECTATOR) {
                        font_select(FONT_FIXEDSYS);
                        float hs = g_hud_game_scale;
                        float right_edge = settings.window_width - 8.F * hs;
                        float h = 16.F * hs;
                        bool tech_enabled = settings.player_technical_stats && network_connected
                                && network_logged_in && players[local_player_id].team != TEAM_SPECTATOR;
                        /* Alone, keep the original vertical anchor; with technical
                           stats on, stack one line above them on the right side. */
                        float y = tech_enabled
                                ? (settings.window_height / 2.F - 44.F * hs) - 7.F * h
                                : settings.window_height / 2.F - 60.F * hs;
                        char line[64];
                        char num_buf[32];

                        glColor3ub(255, 255, 255);
                        format_comma(num_buf, player_stats_blocks_placed);
                        sprintf(line, "Blocks Placed: %s", num_buf);
                        hud_font_render_outlined(right_edge - font_length(h, line), y, h, line, 1.F);

                        format_comma(num_buf, player_stats_kills);
                        sprintf(line, "Kills: %s", num_buf);
                        hud_font_render_outlined(right_edge - font_length(h, line), y + h, h, line, 1.F);

                        format_comma(num_buf, player_stats_headshots);
                        sprintf(line, "Headshot Kills: %s", num_buf);
                        hud_font_render_outlined(right_edge - font_length(h, line), y + h * 2, h, line, 1.F);

                        format_comma(num_buf, player_stats_deaths);
                        sprintf(line, "Deaths: %s", num_buf);
                        hud_font_render_outlined(right_edge - font_length(h, line), y + h * 3, h, line, 1.F);

                        format_comma(num_buf, (int)player_stats_distance);
                        sprintf(line, "Distance Traveled: %s blocks", num_buf);
                        hud_font_render_outlined(right_edge - font_length(h, line), y + h * 4, h, line, 1.F);

                        format_comma(num_buf, player_stats_jumps);
                        sprintf(line, "Jumps: %s", num_buf);
                        hud_font_render_outlined(right_edge - font_length(h, line), y + h * 5, h, line, 1.F);

                        font_select(FONT_FIXEDSYS);
                }

                if(settings.player_technical_stats && network_connected && network_logged_in
                   && players[local_player_id].team != TEAM_SPECTATOR) {
                        font_select(FONT_FIXEDSYS);
                        float hs = g_hud_game_scale;
                        float right_edge = settings.window_width - 8.F * hs;
                        float y = settings.window_height / 2.F - 44.F * hs;
                        float h = 16.F * hs;
                        char line[64];
                        char num_buf[32];

                        glColor3ub(255, 255, 255);
                        format_comma(num_buf, particle_stats_count);
                        sprintf(line, "Particles: %s", num_buf);
                        hud_font_render_outlined(right_edge - font_length(h, line), y, h, line, 1.F);

                        format_comma(num_buf, (int)particle_stats_created_per_second);
                        sprintf(line, "New Parts/s: %s", num_buf);
                        hud_font_render_outlined(right_edge - font_length(h, line), y + h, h, line, 1.F);

                        format_comma(num_buf, particle_stats_vertices);
                        sprintf(line, "Vertices: %s", num_buf);
                        hud_font_render_outlined(right_edge - font_length(h, line), y + h * 2, h, line, 1.F);

                        format_comma(num_buf, model_total_voxels() + map_total_blocks());
                        sprintf(line, "Voxels: %s", num_buf);
                        hud_font_render_outlined(right_edge - font_length(h, line), y + h * 3, h, line, 1.F);

                        int* pick_pos = camera_terrain_pick_local(1);
                        if(pick_pos) {
                                float ex, ey, ez;
                                camera_local_eye(&ex, &ey, &ez);
                                double dx = pick_pos[0] - ex;
                                double dy = pick_pos[1] - ey;
                                double dz = pick_pos[2] - ez;
                                double dist = sqrt(dx*dx + dy*dy + dz*dz);
                                sprintf(line, "Dist: %.0f", dist);
                        } else {
                                sprintf(line, "Dist: --");
                        }
                        hud_font_render_outlined(right_edge - font_length(h, line), y + h * 4, h, line, 1.F);

                        font_select(FONT_FIXEDSYS);
                }

                if(camera_mode != CAMERAMODE_SELECTION) {
                        font_select(FONT_FIXEDSYS);
                        float hs = g_hud_game_scale;

                        if(settings.chat_shadow != 0.f) {
                                float chat_width = 0;
                                int chat_height = 0;
                                for(int k = 0; k < chat_messages; k++) {
                                        int idx = k + 1 + chat_scroll_offset;
                                        if(idx > 127) idx = 127;
                                        if((window_time() - chat_timer[0][idx] < 10.0F || chat_input_mode != CHAT_NO_INPUT)
                                           && strlen(chat[0][idx]) > 0) {
                                                chat_width = fmaxf(font_length(16.0F * hs, chat[0][idx]), chat_width);
                                                chat_height = k + 1;
                                        }

                                }

                                if(chat_input_mode != CHAT_NO_INPUT) {
                                        chat_width = fmaxf(chat_width, font_length(16.0F * hs, chat[0][0]));
                                }

                                if(chat_input_mode != CHAT_NO_INPUT) {
                                        chat_messages = min(127, floor((settings.window_height - 100.F * hs) / (16.F * hs + settings.chat_spacing * hs)));
                                        chat_height = chat_messages;
                                } else {
                                        chat_messages = 12;
                                }

                                if(chat_height > 0) {
                                        float chat_row_h = 16.F * hs;
                                        float chat_sp = settings.chat_spacing * hs;
                                        float x = 3.F * hs,
                                                  y = 76.F * hs + ((chat_messages + 1.F) * (chat_row_h + chat_sp)),
                                                  w = chat_width + 16.0F * hs,
                                                  h = (chat_row_h + chat_sp) * chat_height;

                                        mu_Color color = mu_accent_color(0.3F, settings.chat_shadow * 255);
                                        glColor4ub(color.r, color.g, color.b, color.a);
                                        glEnable(GL_BLEND);
                                        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

                                        texture_draw_empty(x, y, w, h);
                                        if(chat_input_mode != CHAT_NO_INPUT) {
                                                texture_draw_empty(3.0F * hs, 90.F * hs, chat_width + 16.0F * hs, 42.F * hs);

                                                color = mu_accent_color(1.F, 255);
                                                glColor4ub(color.r, color.g, color.b, color.a);
                                                glx_set_line_width(max(1, (int)(3.0F * hs + 0.5F)));
                                                glx_draw_line_2d(3.0F * hs, 90.F * hs, chat_width + 19.F * hs, 90.F * hs);
                                        }


                                        glDisable(GL_BLEND);
                                }
                        }

                        glColor3f(1.0F, 1.0F, 1.0F);

                        if(chat_input_mode != CHAT_NO_INPUT) {
                                chat_cursor_clamp();
                                float chat_row_h = 16.0F * hs;
                                float avail_w = hud_chat_avail_w();
                                int row_starts[CHAT_INPUT_MAX_ROWS], row_lens[CHAT_INPUT_MAX_ROWS];
                                int rows = chat_wrap(avail_w, row_starts, row_lens, CHAT_INPUT_MAX_ROWS);
                                chat_input_rows = rows;
                                int cur_row = 0, cur_col = 0;
                                chat_cursor_to_rowcol(row_starts, row_lens, rows, &cur_row, &cur_col);
                                /* Render rows bottom-up so the cursor's row sits on the original
                                   baseline (y=69) and earlier wrapped rows stack above. The
                                   prefix label rides on the topmost rendered row. */
                                float top_y = 69.F * hs + (rows - 1) * chat_row_h;
                                switch(chat_input_mode) {
                                        case CHAT_ALL_INPUT:
                                                font_render(11.0F * hs, top_y + 15.F * hs, chat_row_h, "Global:");
                                                break;
                                        case CHAT_TEAM_INPUT:
                                                font_render(11.0F * hs, top_y + 15.F * hs, chat_row_h, "Team:");
                                                break;
                                }
                                char tmp[260];
                                int sel_lo = -1, sel_hi = -1;
                                if(chat_sel_active()) chat_sel_range(&sel_lo, &sel_hi);
                                for(int r = 0; r < rows; r++) {
                                        float y = 69.F * hs + (rows - 1 - r) * chat_row_h;
                                        int n = row_lens[r];
                                        if(n >= (int)sizeof(tmp)) n = (int)sizeof(tmp) - 1;
                                        int row_start = row_starts[r];
                                        int row_end = row_start + n;

                                        if(sel_lo >= 0 && sel_hi > sel_lo
                                           && sel_hi > row_start && sel_lo < row_end) {
                                                int rl = sel_lo > row_start ? sel_lo - row_start : 0;
                                                int rh = sel_hi < row_end ? sel_hi - row_start : n;
                                                char pre[260], mid[260];
                                                memcpy(pre, chat[0][0] + row_start, rl);
                                                pre[rl] = 0;
                                                memcpy(mid, chat[0][0] + row_start + rl, rh - rl);
                                                mid[rh - rl] = 0;
                                                float x0 = 11.0F * hs + font_length(chat_row_h, pre);
                                                float x1 = 11.0F * hs + font_length(chat_row_h, pre) + font_length(chat_row_h, mid);
                                                mu_Color sc = mu_color(80, 130, 220, 200);
                                                glColor4ub(sc.r, sc.g, sc.b, sc.a);
                                                glEnable(GL_BLEND);
                                                glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                                                texture_draw_empty(x0, y, x1 - x0, chat_row_h);
                                                glDisable(GL_BLEND);
                                                glColor3f(1.0F, 1.0F, 1.0F);
                                        }

                                        memcpy(tmp, chat[0][0] + row_start, n);
                                        tmp[n] = 0;
                                        font_render(11.0F * hs, y, chat_row_h, tmp);
                                        if(r == cur_row && !chat_sel_active()) {
                                                int cc = chat_cursor - row_start;
                                                if(cc < 0) cc = 0;
                                                if(cc > n) cc = n;
                                                char before[260];
                                                memcpy(before, chat[0][0] + row_start, cc);
                                                before[cc] = 0;
                                                float cx = 11.0F * hs + font_length(chat_row_h, before);
                                                font_render(cx, y, chat_row_h, "_");
                                        }
                                }
                        }

                        for(int k = 0; k < chat_messages; k++) {
                                glColor3ub(255, 255, 255);
                                int idx0 = k + 1 + chat_scroll_offset;
                                if(idx0 > 127) idx0 = 127;
                                if(window_time() - chat_timer[0][idx0] < 10.0F || chat_input_mode != CHAT_NO_INPUT) {
                                        hud_render_message(0, k);
                                }

                                // Hide killfeed when chat is open
                                if(chat_input_mode == CHAT_NO_INPUT && window_time() - chat_timer[1][k + 1] < 10.0F) {
                                        hud_render_message(1, k);
                                }
                        }

                        font_select(FONT_FIXEDSYS);
                        glColor3ub(255, 255, 255);
                }

                if(gamestate.gamemode_type == GAMEMODE_TC && gamestate.progressbar.tent < gamestate.gamemode.tc.territory_count
                   && gamestate.gamemode.tc.territory[gamestate.progressbar.tent].team
                           != gamestate.progressbar.team_capturing) {
                        float p = max(min(gamestate.progressbar.progress
                                                                  + 0.05F * gamestate.progressbar.rate * (window_time() - gamestate.progressbar.update),
                                                          1.0F),
                                                  0.0F);
                        float pbx = gamestate.gamemode.tc.territory[gamestate.progressbar.tent].x - players[local_player_id].pos.x;
                        float pby = (63.0F - gamestate.gamemode.tc.territory[gamestate.progressbar.tent].z)
                                - players[local_player_id].pos.y;
                        float pbz = gamestate.gamemode.tc.territory[gamestate.progressbar.tent].y - players[local_player_id].pos.z;
                        float l = pbx * pbx + pby * pby + pbz * pbz;
                        if(p < 1.0F && l < 20.0F * 20.0F) {
                                /* As the OpenSpades family draws it: a taker who is us grows
                                   from the left; else the owner is on the left, and gives way
                                   to the taker from the right. Nobody is the owner's colour, dim. */
                                int owner = gamestate.gamemode.tc.territory[gamestate.progressbar.tent].team;
                                int taker = gamestate.progressbar.team_capturing;
                                bool ours = taker == players[local_player_id].team;
                                float bx, btop, bw, bh;
                                objective_bar_rect(&bx, &btop, &bw, &bh);
                                float split = ours ? p : 1.0F - p;
                                objective_bar_color(ours ? taker : owner, owner);
                                texture_draw(&texture_white, bx, btop, bw * split, bh);
                                objective_bar_color(ours ? owner : taker, owner);
                                texture_draw(&texture_white, bx + bw * split, btop, bw * (1.0F - split), bh);
                        }
                }

                // draw the minimap
                if(camera_mode != CAMERAMODE_SELECTION) {
                        glColor3f(1.0F, 1.0F, 1.0F);
                        float minimap_fit = fminf((float)settings.window_width, (float)settings.window_height);
                        float big_minimap_scale = fminf(scalef, minimap_fit * 0.90F / 512.0F);
                        float small_minimap_scale = fminf(scalef, minimap_fit * 0.45F / 128.0F);
                        // large
                        /* Never overlay the big map while typing in chat (same
                           guard the scoreboard above has): a map state armed
                           through any path must not flash while typing. */
                        if(chat_input_mode == CHAT_NO_INPUT && window_key_down(WINDOW_KEY_MAP)) {
                                float scalef = big_minimap_scale;
                                float minimap_x = (settings.window_width - (map_size_x + 1) * scalef) / 2.0F;
                                float minimap_y = (settings.window_height + 512.0F * scalef) * 0.5F;

                                texture_draw(&texture_minimap, minimap_x, minimap_y, 512 * scalef, 512 * scalef);

                                char c[2] = {0};
                                font_select(FONT_FANTASY);
                                for(int k = 0; k < 8; k++) {
                                        c[0] = 'A' + k;
                                        font_centered(minimap_x + (64 * k + 32) * scalef, minimap_y + 10.0F * scalef, 10.0F, c);
                                        c[0] = '1' + k;
                                        font_centered(minimap_x - 10, minimap_y - (64 * k + 32 - 4) * scalef, 10.0F, c);
                                }
                                font_select(FONT_FIXEDSYS);

                                tracer_minimap(1, scalef, minimap_x, minimap_y, 512.0F);

                                if(gamestate.gamemode_type == GAMEMODE_CTF) {
                                        if(!TEAM_1_INTEL_HELD(gamestate.gamemode.ctf)) {
                                                glColor3ub(gamestate.team_1.red, gamestate.team_1.green, gamestate.team_1.blue);
                                                texture_draw_rotated(
                                                        &texture_intel, minimap_x + gamestate.gamemode.ctf.team_1_intel_location.dropped.x * scalef,
                                                        minimap_y - gamestate.gamemode.ctf.team_1_intel_location.dropped.y * scalef, 12 * scalef,
                                                        12 * scalef, 0.0F);
                                        }
                                        if(map_object_visible(gamestate.gamemode.ctf.team_1_base.x, 0.0F,
                                                                                  gamestate.gamemode.ctf.team_1_base.y)) {
                                                glColor3ub(gamestate.team_1.red * 0.94F, gamestate.team_1.green * 0.94F,
                                                                   gamestate.team_1.blue * 0.94F);
                                                texture_draw_empty_rotated(minimap_x + gamestate.gamemode.ctf.team_1_base.x * scalef,
                                                                                                   minimap_y - gamestate.gamemode.ctf.team_1_base.y * scalef,
                                                                                                   12 * scalef, 12 * scalef, 0.0F);
                                                glColor3f(1.0F, 1.0F, 1.0F);
                                                texture_draw_rotated(
                                                        &texture_medical, minimap_x + gamestate.gamemode.ctf.team_1_base.x * scalef,
                                                        minimap_y - gamestate.gamemode.ctf.team_1_base.y * scalef, 12 * scalef, 12 * scalef, 0.0F);
                                        }

                                        if(!TEAM_2_INTEL_HELD(gamestate.gamemode.ctf)) {
                                                glColor3ub(gamestate.team_2.red, gamestate.team_2.green, gamestate.team_2.blue);
                                                texture_draw_rotated(
                                                        &texture_intel, minimap_x + gamestate.gamemode.ctf.team_2_intel_location.dropped.x * scalef,
                                                        minimap_y - gamestate.gamemode.ctf.team_2_intel_location.dropped.y * scalef, 12 * scalef,
                                                        12 * scalef, 0.0F);
                                        }
                                        if(map_object_visible(gamestate.gamemode.ctf.team_2_base.x, 0.0F,
                                                                                  gamestate.gamemode.ctf.team_2_base.y)) {
                                                glColor3ub(gamestate.team_2.red * 0.94F, gamestate.team_2.green * 0.94F,
                                                                   gamestate.team_2.blue * 0.94F);
                                                texture_draw_empty_rotated(minimap_x + gamestate.gamemode.ctf.team_2_base.x * scalef,
                                                                                                   minimap_y - gamestate.gamemode.ctf.team_2_base.y * scalef,
                                                                                                   12 * scalef, 12 * scalef, 0.0F);
                                                glColor3f(1.0F, 1.0F, 1.0F);
                                                texture_draw_rotated(
                                                        &texture_medical, minimap_x + gamestate.gamemode.ctf.team_2_base.x * scalef,
                                                        minimap_y - gamestate.gamemode.ctf.team_2_base.y * scalef, 12 * scalef, 12 * scalef, 0.0F);
                                        }
                                }
                                if(gamestate.gamemode_type == GAMEMODE_TC) {
                                        for(int k = 0; k < gamestate.gamemode.tc.territory_count; k++) {
                                                switch(gamestate.gamemode.tc.territory[k].team) {
                                                        case TEAM_1:
                                                                glColor3ub(gamestate.team_1.red, gamestate.team_1.green,
                                                                           gamestate.team_1.blue);
                                                                break;
                                                        case TEAM_2:
                                                                glColor3ub(gamestate.team_2.red, gamestate.team_2.green,
                                                                           gamestate.team_2.blue);
                                                                break;
                                                        default:
                                                        case TEAM_SPECTATOR: glColor3ub(0, 0, 0);
                                                }
                                                texture_draw_rotated(
                                                        &texture_command, minimap_x + gamestate.gamemode.tc.territory[k].x * scalef,
                                                        minimap_y - gamestate.gamemode.tc.territory[k].y * scalef, 12 * scalef, 12 * scalef, 0.0F);
                                        }
                                }

                                for(int k = 0; k < PLAYERS_MAX; k++) {
                                        if(players[k].connected && players[k].alive && k != local_player_id
                                           && players[k].team != TEAM_SPECTATOR
                                           && (players[k].team == players[local_player_id].team || camera_mode == CAMERAMODE_SPECTATOR)) {
                                                switch(players[k].team) {
                                                        case TEAM_1:
                                                                glColor3ub(gamestate.team_1.red, gamestate.team_1.green, gamestate.team_1.blue);
                                                                break;
                                                        case TEAM_2:
                                                                glColor3ub(gamestate.team_2.red, gamestate.team_2.green, gamestate.team_2.blue);
                                                                break;
                                                }
                                                float ang = -atan2(players[k].orientation.z, players[k].orientation.x) - HALFPI;
                                                texture_draw_rotated(&texture_player, minimap_x + players[k].pos.x * scalef,
                                                                                         minimap_y - players[k].pos.z * scalef, 12 * scalef, 12 * scalef, ang);
                                        }
                                }

                                glColor3f(0.0F, 1.0F, 1.0F);
                                texture_draw_rotated(&texture_player, minimap_x + camera_x * scalef, minimap_y - camera_z * scalef,
                                                                         12 * scalef, 12 * scalef, camera_rot_x + PI);
                                teamplay_draw_map(minimap_x, minimap_y, 512*scalef, 512*scalef, 0, 0, 512);
                                glColor3f(1.0F, 1.0F, 1.0F);
                        } else {
                                // minimized, top right
                                float scalef = small_minimap_scale;
                                float zoom_sizes[] = {32.0F, 64.0F, 128.0F, 256.0F, 512.0F};
                                int zoom_idx = max(0, min(4, settings.minimap_zoom - 1));
                                float viewport = zoom_sizes[zoom_idx];
                                float half_vp = viewport / 2.0F;
                                float view_x = camera_x - half_vp;
                                float view_z = camera_z - half_vp;
                                float map_scale = 128.0F / viewport;
                                char sector_str[3] = {(int)(camera_x / 64.0F) + 'A', (int)(camera_z / 64.0F) + '1', 0};
                                glColor4f(0.F, 0.F, 0.F, 0.7F);

                                switch(players[local_player_id].team) {
                                        case TEAM_1: glColor3ub(LIGHTEN(gamestate.team_1.red), LIGHTEN(gamestate.team_1.green), LIGHTEN(gamestate.team_1.blue)); break;
                                        case TEAM_2: glColor3ub(LIGHTEN(gamestate.team_2.red), LIGHTEN(gamestate.team_2.green), LIGHTEN(gamestate.team_2.blue)); break;
                                        case TEAM_SPECTATOR:
                                        default: glColor3ub(150, 150, 150);
                                }
                                font_select(FONT_FANTASY);
                                hud_font_render_centered(settings.window_width - 77 * scalef,
                                                         settings.window_height - 146 * scalef, 30.F, sector_str, 1.F);
                                font_select(FONT_FIXEDSYS);

                                glColor3ub(0, 0, 0);
                                texture_draw_empty(settings.window_width - 144 * scalef,
                                                   settings.window_height - 14 * scalef, 130 * scalef, 130 * scalef);
                                glColor3f(1.0F, 1.0F, 1.0F);

                                {
                                        /* Previously this used texture_draw_sector() with
                                           fractional texcoords u=(camera_x-64)/512 .. u+0.25.
                                           Every other ingredient of that call (state guards,
                                           blending, the texture itself, the draw function) is
                                           proven good elsewhere in the same frame: the fullscreen
                                           map draws this exact texture fine, and the icon draws
                                           right after use the identical prologue/epilogue. Only
                                           this one combination (sub-rect texcoords on the
                                           subimage-updated minimap texture) came out black on the
                                           Android GLES1 driver. Sidestep it: draw the FULL map
                                           with plain 0..1 coords (the path that provably works)
                                           and clip the visible 128x128 window with scissoring,
                                           which is core GLES 1.1. Output is pixel-identical,
                                           except map edges now show the black backdrop instead of
                                           CLAMP_TO_EDGE smear, which arguably looks better. */
                                        float box_x = settings.window_width - 143 * scalef;
                                        float box_top = settings.window_height - 15 * scalef;
                                        float box_size = 128 * scalef;

                                        glColor4f(1.0F, 1.0F, 1.0F, 1.0F);
                                        glEnable(GL_SCISSOR_TEST);
                                        glScissor((int)box_x, (int)(box_top - box_size), (int)ceil(box_size), (int)ceil(box_size));
                                        /* Scale the map texture by map_scale so the visible
                                           world area matches the icon/tracer math (which also
                                           use map_scale). Previously the texture was drawn at a
                                           fixed 512*scalef with a 64.0F half-offset, which only
                                           matched viewport=128 (map_scale=1) and caused icons
                                           to drift relative to the map at any other zoom. */
                                        texture_draw(&texture_minimap,
                                                                 box_x - (camera_x - half_vp) * map_scale * scalef,
                                                                 box_top + (camera_z - half_vp) * map_scale * scalef,
                                                                 512 * map_scale * scalef, 512 * map_scale * scalef);
                                        glDisable(GL_SCISSOR_TEST);

                                }

                                tracer_minimap(0, scalef, view_x, view_z, viewport);

                                if(gamestate.gamemode_type == GAMEMODE_CTF) {
                                        float tent1_x = min(max(gamestate.gamemode.ctf.team_1_base.x, view_x), view_x + viewport) - view_x;
                                        float tent1_y = min(max(gamestate.gamemode.ctf.team_1_base.y, view_z), view_z + viewport) - view_z;

                                        float tent2_x = min(max(gamestate.gamemode.ctf.team_2_base.x, view_x), view_x + viewport) - view_x;
                                        float tent2_y = min(max(gamestate.gamemode.ctf.team_2_base.y, view_z), view_z + viewport) - view_z;

                                        if(map_object_visible(gamestate.gamemode.ctf.team_1_base.x, 0.0F,
                                                                                  gamestate.gamemode.ctf.team_1_base.y)) {
                                                glColor3ub(gamestate.team_1.red * 0.94F, gamestate.team_1.green * 0.94F,
                                                                   gamestate.team_1.blue * 0.94F);
texture_draw_empty_rotated(settings.window_width - 143 * scalef + tent1_x * map_scale * scalef,
                           settings.window_height - 15 * scalef - tent1_y * map_scale * scalef, 12 * scalef, 12 * scalef, 0.0F);
                                                glColor3f(1.0F, 1.0F, 1.0F);
                                                texture_draw_rotated(&texture_medical, settings.window_width - 143 * scalef + tent1_x * map_scale * scalef,
                                                                                         settings.window_height - 15 * scalef - tent1_y * map_scale * scalef, 12 * scalef, 12 * scalef, 0.0F);
                                        }
                                        if(!TEAM_1_INTEL_HELD(gamestate.gamemode.ctf)) {
                                                float intel_x
                                                        = min(max(gamestate.gamemode.ctf.team_1_intel_location.dropped.x, view_x), view_x + viewport)
                                                        - view_x;
                                                float intel_y
                                                        = min(max(gamestate.gamemode.ctf.team_1_intel_location.dropped.y, view_z), view_z + viewport)
                                                        - view_z;
                                                glColor3ub(gamestate.team_1.red, gamestate.team_1.green, gamestate.team_1.blue);
                                                texture_draw_rotated(&texture_intel, settings.window_width - 143 * scalef + intel_x * map_scale * scalef,
                                                                                         settings.window_height - 15 * scalef - intel_y * map_scale * scalef, 12 * scalef, 12 * scalef, 0.0F);
                                        }

                                        if(map_object_visible(gamestate.gamemode.ctf.team_2_base.x, 0.0F,
                                                                                  gamestate.gamemode.ctf.team_2_base.y)) {
                                                glColor3ub(gamestate.team_2.red * 0.94F, gamestate.team_2.green * 0.94F,
                                                                   gamestate.team_2.blue * 0.94F);
texture_draw_empty_rotated(settings.window_width - 143 * scalef + tent2_x * map_scale * scalef,
                           settings.window_height - 15 * scalef - tent2_y * map_scale * scalef, 12 * scalef, 12 * scalef, 0.0F);
                                                glColor3f(1.0F, 1.0F, 1.0F);
                                                texture_draw_rotated(&texture_medical, settings.window_width - 143 * scalef + tent2_x * map_scale * scalef,
                                                                                         settings.window_height - 15 * scalef - tent2_y * map_scale * scalef, 12 * scalef, 12 * scalef, 0.0F);
                                        }
                                        if(!TEAM_2_INTEL_HELD(gamestate.gamemode.ctf)) {
                                                float intel_x
                                                        = min(max(gamestate.gamemode.ctf.team_2_intel_location.dropped.x, view_x), view_x + viewport)
                                                        - view_x;
                                                float intel_y
                                                        = min(max(gamestate.gamemode.ctf.team_2_intel_location.dropped.y, view_z), view_z + viewport)
                                                        - view_z;
                                                glColor3ub(gamestate.team_2.red, gamestate.team_2.green, gamestate.team_2.blue);
                                                texture_draw_rotated(&texture_intel, settings.window_width - 143 * scalef + intel_x * map_scale * scalef,
                                                                                         settings.window_height - 15 * scalef - intel_y * map_scale * scalef, 12 * scalef, 12 * scalef, 0.0F);
                                        }
                                }
                                if(gamestate.gamemode_type == GAMEMODE_TC) {
                                        for(int k = 0; k < gamestate.gamemode.tc.territory_count; k++) {
                                                switch(gamestate.gamemode.tc.territory[k].team) {
                                                        case TEAM_1:
                                                                glColor3ub(gamestate.team_1.red, gamestate.team_1.green,
                                                                           gamestate.team_1.blue);
                                                                break;
                                                        case TEAM_2:
                                                                glColor3ub(gamestate.team_2.red, gamestate.team_2.green,
                                                                           gamestate.team_2.blue);
                                                                break;
                                                        default:
                                                        case TEAM_SPECTATOR: glColor3ub(0, 0, 0);
                                                }
                                                float t_x = min(max(gamestate.gamemode.tc.territory[k].x, view_x), view_x + viewport) - view_x;
                                                float t_y = min(max(gamestate.gamemode.tc.territory[k].y, view_z), view_z + viewport) - view_z;
                                                texture_draw_rotated(&texture_command, settings.window_width - 143 * scalef + t_x * map_scale * scalef,
                                                                                         settings.window_height - 15 * scalef - t_y * map_scale * scalef, 12 * scalef, 12 * scalef, 0.0F);
                                        }
                                }

                                for(int k = 0; k < PLAYERS_MAX; k++) {
                                        if(players[k].connected && players[k].alive
                                           && (players[k].team == players[local_player_id].team
                                                   || (camera_mode == CAMERAMODE_SPECTATOR
                                                           && (k == local_player_id || players[k].team != TEAM_SPECTATOR)))) {
                                                if(k == local_player_id) {
                                                        glColor3ub(0, 255, 255);
                                                } else {
                                                        switch(players[k].team) {
                                                                case TEAM_1:
                                                                        glColor3ub(gamestate.team_1.red, gamestate.team_1.green, gamestate.team_1.blue);
                                                                        break;
                                                                case TEAM_2:
                                                                        glColor3ub(gamestate.team_2.red, gamestate.team_2.green, gamestate.team_2.blue);
                                                                        break;
                                                        }
                                                }
                                                float player_x = ((k == local_player_id) ? camera_x : players[k].pos.x) - view_x;
                                                float player_y = ((k == local_player_id) ? camera_z : players[k].pos.z) - view_z;
                                                if(player_x >= 0.0F && player_x <= viewport && player_y >= 0.0F && player_y <= viewport) {
                                                        float ang = (k == local_player_id) ?
                                                                camera_rot_x + PI :
                                                                -atan2(players[k].orientation.z, players[k].orientation.x) - HALFPI;
                                                        texture_draw_rotated(&texture_player,
                                                                                                 settings.window_width - 143 * scalef + player_x * map_scale * scalef,
                                                                                                 settings.window_height - 15 * scalef - player_y * map_scale * scalef, 12 * scalef, 12 * scalef, ang);
                                                }
                                        }
                                }
                                teamplay_draw_map(settings.window_width - 143*scalef,
                                                  settings.window_height - 15*scalef,
                                                  128*scalef, 128*scalef, view_x, view_z, viewport);
                                glColor3f(1.0F, 1.0F, 1.0F);
                        }
                }

                struct Camera_HitType hit;
                camera_hit_fromplayer(&hit, local_player_id, camera_hit_range());

                if(hit.type == CAMERA_HITTYPE_PLAYER
                   && player_intersection_type >= 0 && player_intersection_type < 4
                   && player_intersection_player >= 0 && player_intersection_player < PLAYERS_MAX
                   && (players[local_player_id].team == TEAM_SPECTATOR
                           || players[player_intersection_player].team == players[local_player_id].team)) {
                        font_select(FONT_FIXEDSYS);
                        char* th[4] = {"torso", "head", "arms", "legs"};
                        char str[64];
                        switch(players[player_intersection_player].team) {
                                case TEAM_1: glColor3ub(gamestate.team_1.red, gamestate.team_1.green, gamestate.team_1.blue); break;
                                case TEAM_2: glColor3ub(gamestate.team_2.red, gamestate.team_2.green, gamestate.team_2.blue); break;
                                default: glColor3f(1.0F, 1.0F, 1.0F);
                        }
                        snprintf(str, sizeof(str), "%s's %s", players[player_intersection_player].name, th[player_intersection_type]);
                        font_centered(settings.window_width / 2.0F, settings.window_height * 0.2F, 16.0F, str);
                }

                if(window_time() - chat_popup_timer < chat_popup_duration) {
                        glColor3ub(red(chat_popup_color), green(chat_popup_color), blue(chat_popup_color));
                        /* As many rows as the window needs, about its middle. */
                        char rows[8][256];
                        int count = 0;
                        for(const char* s = chat_popup; *s && count < 8; count++) {
                                size_t n = font_fit(FONT_FIXEDSYS, 32.F, s, settings.window_width * 0.94F);
                                snprintf(rows[count], sizeof(rows[count]), "%.*s", (int)n, s);
                                s += n;
                                while(*s == ' ' || *s == '\n') s++;
                        }
                        font_select(FONT_FIXEDSYS);
                        for(int k = 0; k < count; k++)
                                font_centered(settings.window_width / 2.F,
                                                          settings.window_height / 2.0F + ((count - 1) * 0.5F - k) * 32.F, 32.F, rows[k]);
                }
                glColor3f(1.0F, 1.0F, 1.0F);

                if(local_player_drag_active && local_player_drag_amount > 0) {
                        char drag_str[16];
                        font_select(FONT_FIXEDSYS);
                        sprintf(drag_str, "%i", local_player_drag_amount);
                        float cx = settings.window_width / 2.0F;
                        float cy = 50.F;
                        float tw = font_length(32.F, drag_str);
                        float sx = cx - tw / 2.0F;
                        glColor4f(0.F, 0.F, 0.F, 1.F);
                        font_render(sx - 1.F, cy, 32.F, drag_str);
                        font_render(sx + 1.F, cy, 32.F, drag_str);
                        font_render(sx, cy - 1.F, 32.F, drag_str);
                        font_render(sx, cy + 1.F, 32.F, drag_str);
                        glColor3ub(players[local_player_id].block.red,
                                           players[local_player_id].block.green,
                                           players[local_player_id].block.blue);
                        font_render(sx, cy, 32.F, drag_str);
                }
        }

        if(settings.show_fps) {
                mu_Color color = mu_accent_color(0.3F, settings.chat_shadow * 255);
                glColor4ub(color.r, color.g, color.b, color.a);

                glEnable(GL_BLEND);
                glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

                texture_draw_empty(settings.window_width - 105.F, settings.window_height / 2.F - 18.F + 84.F, 100.F, 36.F);

                color = mu_accent_color(1.F, 255);
                glColor3ub(color.r, color.g, color.b);
                glx_set_line_width(3);
                glx_draw_line_2d(settings.window_width - 5.F, floor(settings.window_height / 2.F - 18.F + 84.F),
                                  settings.window_width - 5.F, floor(settings.window_height / 2.F - 18.F + 48.F));
                glx_set_line_width(1);
                glColor3ub(255, 255, 255);
                glDisable(GL_BLEND);

                char debug_str[16];
                font_select(FONT_FIXEDSYS);
                glColor3f(1.0F, 1.0F, 1.0F);
                sprintf(debug_str, "%ums", network_ping());
                font_render(settings.window_width - 17.0F - font_length(16.F, debug_str), settings.window_height / 2.F - 18.F + 82.F, 16.0F, debug_str);
                sprintf(debug_str, "%i fps", (int)fps);
                font_render(settings.window_width - 17.0F - font_length(16.F, debug_str), settings.window_height / 2.F - 18.F + 66.F, 16.0F, debug_str);
        }

#ifdef USE_TOUCH
        hud_fixed_texture_modulate();
        glColor3f(1.0F, 1.0F, 1.0F);
        if(camera_mode == CAMERAMODE_FPS || camera_mode == CAMERAMODE_SPECTATOR) {
                texture_draw_rotated(&texture_ui_joystick, settings.window_height * 0.3F, settings.window_height * 0.3F,
                                                         settings.window_height * 0.4F, settings.window_height * 0.4F, 0.0F);
                texture_draw_rotated(&texture_ui_knob, settings.window_height * 0.3F, settings.window_height * 0.3F,
                                                         settings.window_height * 0.075F, settings.window_height * 0.075F, 0.0F);
                texture_draw_rotated(&texture_ui_knob, hud_ingame_touch_x + settings.window_height * 0.3F,
                                                         hud_ingame_touch_y + settings.window_height * 0.3F, settings.window_height * 0.1F,
                                                         settings.window_height * 0.1F, 0.0F);
        }

        int k = 0;
        char str[128];
        while(hud_ingame_onscreencontrol(k, str, -1)) {
                texture_draw_rotated(&texture_ui_input, settings.window_height * (0.2F + 0.175F * k),
                                                         settings.window_height * 0.96F, settings.window_height * 0.15F,
                                                         settings.window_height * 0.1F, 0.0F);
                font_centered(settings.window_height * (0.2F + 0.175F * k), settings.window_height * 0.98F,
                                          settings.window_height * 0.04F, str);
                k++;
        }
        if(hud_ingame_onscreencontrol(64, str, -1)) {
                texture_draw_rotated(&texture_ui_input, settings.window_width - settings.window_height * 0.075F,
                                                         settings.window_height * 0.6F, settings.window_height * 0.15F,
                                                         settings.window_height * 0.1F, 0.0F);
                font_centered(settings.window_width - settings.window_height * 0.075F, settings.window_height * 0.62F,
                                          settings.window_height * 0.04F, str);
        }
        if(hud_ingame_onscreencontrol(65, str, -1)) {
                texture_draw_rotated(&texture_ui_input, settings.window_width - settings.window_height * 0.075F,
                                                         settings.window_height * 0.45F, settings.window_height * 0.15F,
                                                         settings.window_height * 0.1F, 0.0F);
                font_centered(settings.window_width - settings.window_height * 0.075F, settings.window_height * 0.47F,
                                          settings.window_height * 0.04F, str);
        }
        /* Spectator free-camera toggle, under the LMB/RMB plates. */
        if(hud_ingame_onscreencontrol(68, str, -1)) {
                texture_draw_rotated(&texture_ui_input, settings.window_width - settings.window_height * 0.075F,
                                                         settings.window_height * 0.3F, settings.window_height * 0.15F,
                                                         settings.window_height * 0.1F, 0.0F);
                font_centered(settings.window_width - settings.window_height * 0.075F, settings.window_height * 0.32F,
                                          settings.window_height * 0.04F, str);
        }
        /* Jump + Crouch side by side directly below the left joystick (the
           joystick circle ends at 0.1 * window_height; these plates occupy the
           strip underneath it). Only shown alongside the joystick, i.e. when
           actually controlling a player or spectating in fly mode.
           Center moved from cy=0.05H up to cy=0.08H: after HIGHDPI the buttons
           sit in pixel space, and at cy=0.05H the bottom edge of the visible
           plate (y_gl=0) lands inside iOS's home-indicator edge-protection
           strip. Taps there are first-pass intercepted by the OS for the
           home gesture, so the bottom half of the button felt dead. The
           hit-test rect below is intentionally taller and wider than the
           visual rect for the same reason — see the matching is_inside_centered
           calls in hud_ingame_touch. */
        if(camera_mode == CAMERAMODE_FPS || camera_mode == CAMERAMODE_SPECTATOR) {
                /* Crouch left, Jump right -- mirroring the muscle memory of
                   CTRL (left) / Space (right) on a PC keyboard. */
                if(hud_ingame_onscreencontrol(67, str, -1)) {
                        texture_draw_rotated(&texture_ui_input, settings.window_height * 0.195F,
                                                                 settings.window_height * 0.08F, settings.window_height * 0.15F,
                                                                 settings.window_height * 0.1F, 0.0F);
                        font_centered(settings.window_height * 0.195F, settings.window_height * 0.10F,
                                                  settings.window_height * 0.04F, str);
                }
                if(hud_ingame_onscreencontrol(66, str, -1)) {
                        texture_draw_rotated(&texture_ui_input, settings.window_height * 0.405F,
                                                                 settings.window_height * 0.08F, settings.window_height * 0.15F,
                                                                 settings.window_height * 0.1F, 0.0F);
                        font_centered(settings.window_height * 0.405F, settings.window_height * 0.10F,
                                                  settings.window_height * 0.04F, str);
                }
        }
#endif
        teamplay_draw_world();
        hud_colorpicker_render();
        /* Demo controls are touched in unscaled screen space (see
           hud_ingame_touch), so draw them at the same scale. */
        demo_playback_render_overlay((float)settings.window_height / 600.0F);
        pie_menu_draw();
        hud_td_render(scalef);
        td_store_render(scalef);
}

static void hud_ingame_scroll(double yoffset) {
        if(aimtrainer_active()) {
                if(yoffset == 0.0F) return;
                /* Tools and grenades are disabled in the aim trainer, so let the
                   wheel cycle through the three guns directly. */
                int dir = (yoffset < 0) ? 1 : -1;
                int w = players[local_player_id].weapon + dir;
                if(w < WEAPON_RIFLE) w = WEAPON_SHOTGUN;
                if(w > WEAPON_SHOTGUN) w = WEAPON_RIFLE;
                players[local_player_id].weapon = w;
                players[local_player_id].held_item = TOOL_GUN;
                weapon_set(false);
                player_on_held_item_change(players + local_player_id);
                sound_create(SOUND_LOCAL, &sound_switch, 0.0F, 0.0F, 0.0F);
                return;
        }
        if(pie_menu_opened()) return;
        /* The mode's page borrows the wheel for its scroll. */
        if(td_intro_open) {
                td_intro_scroll -= (float)yoffset * 20.0F;
                if(td_intro_scroll < 0.0F) td_intro_scroll = 0.0F;
                return;
        }
        /* The store shelf borrows the wheel the same way. */
        if(td_store_open) {
                td_store_scroll -= (float)yoffset * 30.0F;
                if(td_store_scroll < 0.0F)
                        td_store_scroll = 0.0F;
                return;
        }
        /* While the chat input is open, the scroll wheel pages through the
         * chat history instead of switching weapons. yoffset > 0 scrolls
         * toward older messages; yoffset < 0 scrolls back toward the newest. */
        if(chat_input_mode != CHAT_NO_INPUT && yoffset != 0.0F) {
                int max_offset = 127 - chat_messages;
                if(max_offset < 0) max_offset = 0;
                static float scroll_accum = 0.0F;
                scroll_accum += (yoffset > 0) ? 0.5F : -0.5F;
                int step = (int)scroll_accum;
                if(step != 0) {
                        scroll_accum -= step;
                        chat_scroll_offset += step;
                        if(chat_scroll_offset < 0) chat_scroll_offset = 0;
                        if(chat_scroll_offset > max_offset) chat_scroll_offset = max_offset;
                }
                return;
        }
        if(scoreboard_is_open()) {
                /* Three rows per wheel notch, with fractional deltas retained for
                   trackpads. Each section clamps independently to its own content. */
                if(yoffset != 0.0F) {
                        scoreboard_scroll_accum -= yoffset * 3.0F;
                        int step = (int)scoreboard_scroll_accum;
                        if(step != 0) {
                                scoreboard_scroll_accum -= step;
                                scoreboard_scroll_offset += step;
                                scoreboard_scroll_offset = scoreboard_scroll_start(
                                        scoreboard_scroll_offset, scoreboard_scroll_max, 0);
                        }
                }
                return; /* Do not switch weapons while inspecting the scoreboard. */
        }
        if((camera_mode == CAMERAMODE_FPS
            || (camera_mode == CAMERAMODE_SPECTATOR && edit_mode_local())) && yoffset != 0.0F) {
                int h = players[local_player_id].held_item;
                if(!players[local_player_id].items_show)
                        local_player_lasttool = h;
                int dir = (yoffset < 0) ? 1 : -1;
                /* Cycle through tools, skipping empty ones. Spade (0) is always
                   valid, so this loop is guaranteed to terminate. The old code
                   applied skip adjustments in a single pass without re-clamping
                   or re-checking emptiness, which could land on an empty tool
                   or step outside [0,3]. */
                for(int i = 0; i < 4; i++) {
                        h += dir;
                        if(h < 0) h = 3;
                        if(h > 3) h = 0;
                        int empty = 0;
                        if(h == TOOL_BLOCK && local_player_blocks == 0 && !edit_mode_local()) empty = 1;
                        if(h == TOOL_GUN && local_player_ammo + local_player_ammo_reserved == 0) empty = 1;
                        if(h == TOOL_GRENADE && local_player_grenades == 0) empty = 1;
                        if(!empty) break;
                }
                players[local_player_id].held_item = h;
                sound_create(SOUND_LOCAL, &sound_switch, 0.0F, 0.0F, 0.0F);
                player_on_held_item_change(players + local_player_id);
        }
}

static double last_x, last_y;
static void hud_ingame_mouselocation(double x, double y) {
        if(chat_input_mode != CHAT_NO_INPUT) {
                if(chat_drag_active) {
                        int off = chat_input_offset_at(x, y);
                        if(off >= 0) chat_cursor = off;
                }
                return;
        }
        if(show_exit) return;

        /* Colour selector open: the cursor is free, no mouse-look. */
        if(cp_open) {
                if(cp_drag)
                        cp_drag_to(x, y);
                return;
        }

        /* Skip first delta: cursor was free in another HUD. */
        if(mouse_seed_pending) {
                last_x = x;
                last_y = y;
                mouse_seed_pending = 0;
                return;
        }

        float dx = x - last_x;
        float dy = y - last_y;
        last_x = x;
        last_y = y;
        if(pie_menu_opened()) { pie_menu_move(dx, dy); return; }

        float s = 1.0F;
        if(camera_mode == CAMERAMODE_FPS && players[local_player_id].held_item == TOOL_GUN
           && players[local_player_id].input.buttons.rmb) {
                s = 0.5F;
        }

        if(settings.invert_y)
                dy *= -1.0F;

        // In spectator mode with roll, apply mouse movement relative to rolled camera orientation
        if(camera_mode == CAMERAMODE_SPECTATOR) {
                extern float cameracontroller_get_roll(void);
                float roll = cameracontroller_get_roll();
                
                // Rotate the mouse delta by the roll angle
                // When rolled 90°, mouse Y should affect yaw (left/right), not pitch
                float cos_roll = cos(roll);
                float sin_roll = sin(roll);
                
                // Transform mouse deltas: rotate by negative roll to get camera-relative movement
                float dx_rotated = dx * cos_roll + dy * sin_roll;
                float dy_rotated = dy * cos_roll - dx * sin_roll;
                
                camera_look_delta(dx_rotated * settings.mouse_sensitivity / 5.0F * (float)MOUSE_SENSITIVITY * s,
                                  dy_rotated * settings.mouse_sensitivity / 5.0F * (float)MOUSE_SENSITIVITY * s);
        } else {
                camera_look_delta(dx * settings.mouse_sensitivity / 5.0F * (float)MOUSE_SENSITIVITY * s,
                                  dy * settings.mouse_sensitivity / 5.0F * (float)MOUSE_SENSITIVITY * s);
        }
}

static void hud_switch_next_player() {
        float nearest_dist = FLT_MAX;
        int nearest_player = -1;
        for(int k = 0; k < PLAYERS_MAX; k++)
                if(player_can_spectate(&players[k]) && players[k].alive && k != cameracontroller_bodyview_player
                   && distance3D(camera_x, camera_y, camera_z, players[k].pos.x, players[k].pos.y, players[k].pos.z)
                           < nearest_dist) {
                        nearest_dist
                                = distance3D(camera_x, camera_y, camera_z, players[k].pos.x, players[k].pos.y, players[k].pos.z);
                        nearest_player = k;
                }
        if(nearest_player >= 0)
                cameracontroller_bodyview_player = nearest_player;
}

void hud_ingame_mouseclick(double x, double y, int button, int action, int mods) {
        /* The mode's page swallows the click that closes it. */
        if(td_intro_open) {
                if(action == WINDOW_PRESS) td_intro_close();
                return;
        }
        /* The store window owns the mouse: its tabs, its cards, the close. */
        if(td_store_open) {
                if(action == WINDOW_PRESS)
                        td_store_click((float)x, (float)y);
                return;
        }
        if(pie_menu_opened() && (chat_input_mode != CHAT_NO_INPUT || show_exit || cp_open
           || screen_current != SCREEN_NONE)) pie_menu_close(false);
        /* The menu owns attack buttons: click to use a slice, right-click to
           cancel. Swallow the matching release even after the menu closes so
           no shot/ADS/throw sneaks through to the game. */
        if(button == WINDOW_MOUSE_LMB || button == WINDOW_MOUSE_RMB) {
                int idx = button == WINDOW_MOUSE_LMB ? 0 : 1;
                if(pie_menu_opened()) {
                        if(action == WINDOW_PRESS) {
                                pie_attack_suppressed[idx] = 1;
                                if(idx == 1) pie_menu_close(false);
                                else if(pie_menu_has_selection()) pie_menu_close(true);
                        } else pie_attack_suppressed[idx] = 0;
                        button_map[idx] = 0;
                        return;
                }
                if(pie_attack_suppressed[idx]) {
                        if(action == WINDOW_RELEASE) pie_attack_suppressed[idx] = 0;
                        button_map[idx] = 0;
                        return;
                }
        }
        if(chat_input_mode != CHAT_NO_INPUT) {
                if(button == WINDOW_MOUSE_LMB) {
                        if(action == WINDOW_PRESS) {
                                int off = chat_input_offset_at(x, y);
                                if(off >= 0) {
                                        chat_cursor = off;
                                        chat_sel_anchor = window_shift_down() ? chat_sel_anchor : off;
                                        if(chat_sel_anchor < 0) chat_sel_anchor = off;
                                        chat_drag_active = 1;
                                }
                        } else if(action == WINDOW_RELEASE) {
                                chat_drag_active = 0;
                                if(chat_sel_anchor == chat_cursor) chat_sel_clear();
                        }
                }
                return;
        }
        if(show_exit) return;

        /* Colour selector open: clicks go to it, never to the tool. */
        if(cp_open) {
                cp_mouseclick(x, y, button, action);
                return;
        }

        if(button == WINDOW_MOUSE_LMB) {
                button_map[0] = (action == WINDOW_PRESS);
        }
        if(button == WINDOW_MOUSE_RMB) {
                if(action == WINDOW_PRESS && players[local_player_id].held_item == TOOL_GUN && !settings.hold_down_sights
                   && !players[local_player_id].items_show) {
                        players[local_player_id].input.buttons.rmb ^= 1;
                        if(players[local_player_id].input.buttons.rmb) {
                                players[local_player_id].input.buttons.rmb_start = window_time();
#ifdef USE_SOUND
                                sound_create(SOUND_LOCAL, &sound_zoomin, 0, 0, 0);
#endif
                        } else {
#ifdef USE_SOUND
                                sound_create(SOUND_LOCAL, &sound_zoomout, 0, 0, 0);
#endif
                        }
                }
                if(local_player_drag_active && action == WINDOW_RELEASE && players[local_player_id].held_item == TOOL_BLOCK) {
                        bool edit_local = edit_mode_local();
                        int* pos = player_block_pick();
                        if(pos != NULL && pos[1] >= (edit_local ? 1 : 2)
                           && (edit_local || (player_block_in_range(pos[0], pos[1], pos[2])
                                              && !overlaps_with_player(pos[0], pos[1], pos[2])))) {
                                int amount = map_cube_line_full(local_player_drag_x, local_player_drag_z, 63 - local_player_drag_y, pos[0],
                                                                                   pos[2], 63 - pos[1], NULL);
                                if(amount > 0 && (edit_local || amount <= local_player_blocks)) {
                                        struct PacketBlockLine line;
                                        line.player_id = local_player_id;
                                        line.sx = local_player_drag_x;
                                        line.sy = local_player_drag_z;
                                        line.sz = 63 - local_player_drag_y;
                                        line.ex = pos[0];
                                        line.ey = pos[2];
                                        line.ez = 63 - pos[1];
                                        network_sync_build_state();
                                        network_send(PACKET_BLOCKLINE_ID, &line, sizeof(line));
                                        /* Predict the line cost locally; Edit Mode
                                           never spends blocks. */
                                        if(!edit_local)
                                                local_player_blocks -= amount;
                                }
                                players[local_player_id].item_showup = window_time();
                        }
                }
                local_player_drag_active = 0;
                bool edit_local = edit_mode_local();
                if(action == WINDOW_PRESS && players[local_player_id].held_item == TOOL_BLOCK
                   && (edit_local || window_time() - players[local_player_id].item_showup >= 0.5F)) {
                        int* pos = player_block_pick();
                        if(pos != NULL && pos[1] >= (edit_local ? 1 : 2)
                           && (edit_local || (player_block_in_range(pos[0], pos[1], pos[2])
                                              && !overlaps_with_player(pos[0], pos[1], pos[2])))) {
                                local_player_drag_active = 1;
                                local_player_drag_x = pos[0];
                                local_player_drag_y = pos[1];
                                local_player_drag_z = pos[2];
                        }
                }
                button_map[1] = (action == WINDOW_PRESS);
        }
        if(button == WINDOW_MOUSE_MMB) {
                button_map[2] = (action == WINDOW_PRESS);
                /* XRspades' own reading of the middle click: near the
                   core the wheel opens the store instead. */
                if(action == WINDOW_PRESS && !td_store_open
                   && camera_mode == CAMERAMODE_FPS && screen_current == SCREEN_NONE
                   && !show_exit && !cp_open && chat_input_mode == CHAT_NO_INPUT
                   && !demo_is_playing() && local_player_id >= 0
                   && local_player_id < PLAYERS_MAX && players[local_player_id].alive) {
                        const struct smoke_store* td_store = smoke_ext_store();
                        if(td_store && td_store_near_core(td_store)) {
                                td_store_open = true;
                                td_store_scroll = 0.0F;
                                button_map[0] = button_map[1] = button_map[2] = 0;
                                window_mousemode(WINDOW_CURSOR_ENABLED);
                                return;
                        }
                }
        }
        if(camera_mode == CAMERAMODE_BODYVIEW && button == WINDOW_MOUSE_MMB && action == WINDOW_PRESS) {
                hud_switch_next_player();
        }
        if(button == WINDOW_MOUSE_RMB && action == WINDOW_PRESS) {
                players[local_player_id].input.buttons.rmb_start = window_time();
                if((camera_mode == CAMERAMODE_BODYVIEW || camera_mode == CAMERAMODE_SPECTATOR)
                   && !(edit_mode_local() && (players[local_player_id].held_item == TOOL_BLOCK
                                              || players[local_player_id].held_item == TOOL_SPADE))) {
                        if(camera_mode == CAMERAMODE_SPECTATOR)
                                cameracontroller_bodyview_mode = 1;
                        int found = 0;
                        for(int k = 0; k < PLAYERS_MAX; k++) {
                                cameracontroller_bodyview_player = (cameracontroller_bodyview_player + 1) % PLAYERS_MAX;
                                // Validate cameracontroller_bodyview_player before accessing players array
                                if(cameracontroller_bodyview_player >= PLAYERS_MAX) {
                                        cameracontroller_bodyview_player = 0;
                                }
                                if(player_can_spectate(&players[cameracontroller_bodyview_player])) {
                                        found = 1;
                                        break;
                                }
                        }
                        // If no valid player found, disable bodyview mode
                        if(!found) {
                                cameracontroller_bodyview_mode = 0;
                        }
                        cameracontroller_bodyview_zoom = 0.0F;
                }
        }
        if(button == WINDOW_MOUSE_LMB) {
                if(camera_mode == CAMERAMODE_FPS && window_time() - players[local_player_id].item_showup >= 0.5F) {
                        if(players[local_player_id].held_item == TOOL_GRENADE && local_player_grenades > 0) {
                                if(action == WINDOW_RELEASE) {
                                        local_player_grenades = max(local_player_grenades - 1, 0);
                                        struct PacketGrenade g;
                                        g.player_id = local_player_id;
                                        /* The RPG's own round speaks another word
                                           on the wire: a fuse below zero, the
                                           direction alone in the velocity - the
                                           dress the store sold decides which
                                           throw leaves the tube */
                                        if(smoke_ext_store_tier(4) >= 1) {
                                                g.fuse_length = -1.0F;
                                                g.x = players[local_player_id].pos.x;
                                                g.y = players[local_player_id].pos.z;
                                                g.z = 63.0F - players[local_player_id].pos.y;
                                                g.vx = players[local_player_id].orientation.x;
                                                g.vy = players[local_player_id].orientation.z;
                                                g.vz = -players[local_player_id].orientation.y;
                                        } else {
                                        g.fuse_length
                                                = max(3.0F - (window_time() - players[local_player_id].input.buttons.lmb_start), 0.0F);
                                        g.x = players[local_player_id].pos.x;
                                        g.y = players[local_player_id].pos.z;
                                        g.z = 63.0F - players[local_player_id].pos.y;
                                        g.vx = (g.fuse_length == 0.0F) ?
                                                0.0F :
                                                (players[local_player_id].orientation.x + players[local_player_id].physics.velocity.x);
                                        g.vy = (g.fuse_length == 0.0F) ?
                                                0.0F :
                                                (players[local_player_id].orientation.z + players[local_player_id].physics.velocity.z);
                                        g.vz = (g.fuse_length == 0.0F) ?
                                                0.0F :
                                                (-players[local_player_id].orientation.y - players[local_player_id].physics.velocity.y);
                                        }
                                        network_send(PACKET_GRENADE_ID, &g, sizeof(g));
                                        read_PacketGrenade(&g, sizeof(g)); // server won't loop packet back
                                        players[local_player_id].item_showup = window_time();
                                }
                                if(action == WINDOW_PRESS) {
                                        sound_create(SOUND_LOCAL, &sound_grenade_pin, 0.0F, 0.0F, 0.0F);
                                }
                        }
                }
        }
        if(button == WINDOW_MOUSE_LMB && action == WINDOW_PRESS) {
                players[local_player_id].input.buttons.lmb_start = window_time();
                if(screen_current == SCREEN_NONE && players[local_player_id].held_item == TOOL_BLOCK)
                        player_try_place_block();

                if(camera_mode == CAMERAMODE_FPS) {
                        if(players[local_player_id].held_item == TOOL_GUN) {
                                if(weapon_reloading()) {
                                        weapon_reload_abort();
                                }
                                if(local_player_ammo == 0 && window_time() - players[local_player_id].item_showup >= 0.5F) {
                                        sound_create(SOUND_LOCAL, &sound_empty, 0.0F, 0.0F, 0.0F);
                                        chat_showpopup("RELOAD", 0.4F, rgb(255, 0, 0));
                                }
                        }
                }

                if((camera_mode == CAMERAMODE_BODYVIEW || camera_mode == CAMERAMODE_SPECTATOR)
                   && !(edit_mode_local() && (players[local_player_id].held_item == TOOL_BLOCK
                                              || players[local_player_id].held_item == TOOL_SPADE))) {
                        if(camera_mode == CAMERAMODE_SPECTATOR)
                                cameracontroller_bodyview_mode = 1;
                        int found = 0;
                        for(int k = 0; k < PLAYERS_MAX; k++) {
                                cameracontroller_bodyview_player = (cameracontroller_bodyview_player - 1) % PLAYERS_MAX;
                                if(cameracontroller_bodyview_player < 0)
                                        cameracontroller_bodyview_player = PLAYERS_MAX - 1;
                                // Validate cameracontroller_bodyview_player before accessing players array
                                if(cameracontroller_bodyview_player >= PLAYERS_MAX) {
                                        cameracontroller_bodyview_player = 0;
                                }
                                if(player_can_spectate(&players[cameracontroller_bodyview_player])) {
                                        found = 1;
                                        break;
                                }
                        }
                        // If no valid player found, disable bodyview mode
                        if(!found) {
                                cameracontroller_bodyview_mode = 0;
                        }
                        cameracontroller_bodyview_zoom = 0.0F;
                }
        }
}

struct autocomplete_type {
        const char* str;
        int acceptance;
};

static int autocomplete_type_cmp(const void* a, const void* b) {
        struct autocomplete_type* aa = (struct autocomplete_type*)a;
        struct autocomplete_type* bb = (struct autocomplete_type*)b;
        return bb->acceptance - aa->acceptance;
}

static const char* hud_ingame_completeword(const char* s) {
        // find most likely player name or command

        struct autocomplete_type candidates[PLAYERS_MAX * 2 + 64] = {0};
        int candidates_cnt = 0;

        for(int k = 0; k < PLAYERS_MAX; k++) {
                if(players[k].connected)
                        candidates[candidates_cnt++] = (struct autocomplete_type) {
                                players[k].name,
                                0,
                        };
        }

        candidates[candidates_cnt++] = (struct autocomplete_type) {
                gamestate.team_1.name,
                0,
        };
        candidates[candidates_cnt++] = (struct autocomplete_type) {
                gamestate.team_2.name,
                0,
        };
        candidates[candidates_cnt++] = (struct autocomplete_type) {"/help", 0};
        candidates[candidates_cnt++] = (struct autocomplete_type) {"/medkit", 0};
        candidates[candidates_cnt++] = (struct autocomplete_type) {"/squad", 0};
        candidates[candidates_cnt++] = (struct autocomplete_type) {"/votekick", 0};
        candidates[candidates_cnt++] = (struct autocomplete_type) {"/login", 0};
        candidates[candidates_cnt++] = (struct autocomplete_type) {"/airstrike", 0};
        candidates[candidates_cnt++] = (struct autocomplete_type) {"/streak", 0};
        candidates[candidates_cnt++] = (struct autocomplete_type) {"/ratio", 0};
        candidates[candidates_cnt++] = (struct autocomplete_type) {"/intel", 0};
        candidates[candidates_cnt++] = (struct autocomplete_type) {"/time", 0};
        candidates[candidates_cnt++] = (struct autocomplete_type) {"/admin", 0};
        candidates[candidates_cnt++] = (struct autocomplete_type) {"/ping", 0};

        // valuate all strings
        for(int k = 0; k < candidates_cnt; k++) {
                for(int i = 0; i < strlen(candidates[k].str) && i < strlen(s); i++) {
                        if(candidates[k].str[i] == s[i])
                                candidates[k].acceptance += 2;
                        else if(tolower(candidates[k].str[i]) == tolower(s[i]) || s[i] == '*') {
                                candidates[k].acceptance++;
                        } else {
                                candidates[k].acceptance = 0;
                                break;
                        }
                }
        }

        qsort(candidates, candidates_cnt, sizeof(struct autocomplete_type), autocomplete_type_cmp);
        return (strlen(candidates[0].str) > 0 && candidates[0].acceptance > 0) ? candidates[0].str : NULL;
}

static void hud_ingame_keyboard(int key, int action, int mods, int internal) {
        /* The mode's page owns the keyboard: any key closes it. */
        if(td_intro_open) {
                if(action == WINDOW_PRESS) td_intro_close();
                return;
        }
        /* The store window owns the keyboard: any key closes it. */
        if(td_store_open) {
                if(action == WINDOW_PRESS)
                        td_store_close();
                return;
        }
        if(key == WINDOW_KEY_TEAM_OVERLAY) {
                if(action == WINDOW_PRESS && network_connected && network_logged_in
                   && camera_mode == CAMERAMODE_FPS && chat_input_mode == CHAT_NO_INPUT
                   && screen_current == SCREEN_NONE && !show_exit && !cp_open
                   && !teamplay_can_overlay())
                        chat_showpopup("This server does not allow showing teammates.", 3.f, rgb(255, 255, 255));
                return;
        }
        if(pie_menu_opened() && (key == WINDOW_KEY_CHAT || key == WINDOW_KEY_COMMAND
           || key == WINDOW_KEY_COLORPICKER || key == WINDOW_KEY_CHANGETEAM
           || key == WINDOW_KEY_CHANGEWEAPON)) pie_menu_close(false);
        if(key == WINDOW_KEY_PIE_MENU) {
                if(action == WINDOW_RELEASE) pie_key_down = 0;
                else if(action == WINDOW_PRESS && !pie_key_down) {
                        pie_key_down = 1; /* SDL repeats KEYDOWN, GLFW uses REPEAT */
                        /* XRspades' own reading of the menu key: near the
                           core the store stands up in the pie's place. */
                        if(!td_store_open && !demo_is_playing() && !show_exit
                           && !cp_open && chat_input_mode == CHAT_NO_INPUT
                           && screen_current == SCREEN_NONE
                           && camera_mode == CAMERAMODE_FPS && local_player_id >= 0
                           && local_player_id < PLAYERS_MAX
                           && players[local_player_id].alive) {
                                const struct smoke_store* td_store = smoke_ext_store();
                                if(td_store && td_store_near_core(td_store)) {
                                        td_store_open = true;
                                        td_store_scroll = 0.0F;
                                        button_map[0] = button_map[1] = button_map[2] = 0;
                                        local_player_drag_active = 0;
                                        window_mousemode(WINDOW_CURSOR_ENABLED);
                                        return;
                                }
                        }
                        if(pie_menu_opened()) pie_menu_cycle(1);
                        else if(!demo_is_playing() && !show_exit && !cp_open
                                && chat_input_mode == CHAT_NO_INPUT && screen_current == SCREEN_NONE
                                && pie_menu_open()) {
                                pie_attack_suppressed[0] |= button_map[0] != 0;
                                pie_attack_suppressed[1] |= button_map[1] != 0;
                                button_map[0] = button_map[1] = 0;
                                local_player_drag_active = 0;
                        }
                }
                return;
        }
        if(pie_menu_opened() && action == WINDOW_PRESS && key == WINDOW_KEY_ESCAPE) {
                pie_menu_close(false); return;
        }
        /* Key repeat: GLFW delivers GLFW_REPEAT events that the handler used
           to drop, so holding a key did nothing and actions felt like they
           landed on release.  Normalize repeat to press for the keys that
           are safe (and useful) to auto-repeat: palette cursor movement,
           color picking, and the chat text cursor. */
        if(action == WINDOW_REPEAT) {
                switch(key) {
                        case WINDOW_KEY_CURSOR_UP:
                        case WINDOW_KEY_CURSOR_DOWN:
                        case WINDOW_KEY_CURSOR_LEFT:
                        case WINDOW_KEY_CURSOR_RIGHT:
                        case WINDOW_KEY_PICKCOLOR:
                                action = WINDOW_PRESS;
                                break;
                        default:
                                break;
                }
        }
        if(action == WINDOW_PRESS && internal > 0) {
                for(int i = 0; i < list_size(&config_macros); i++) {
                        struct config_macro* m = list_get(&config_macros, i);
                        if(internal == m->key && m->text[0]) {
                                /* A macro is one chat line: a newline would
                                   split it, and network_send_chat() bounds it
                                   to the message field and marks it UTF-8 when
                                   it is not plain ASCII. */
                                char line[256];
                                snprintf(line, sizeof(line), "%s", m->text);
                                for(size_t i = 0; line[i]; i++)
                                        if(line[i] == '\n') line[i] = ' ';
                                network_send_chat(CHAT_ALL, line);
                                sound_create(SOUND_LOCAL, &sound_chat, 0.0F, 0.0F, 0.0F);
                                chat_add(2, 0, m->text);
                                return;
                        }
                }
        }
        if(chat_input_mode != CHAT_NO_INPUT && action == WINDOW_PRESS && key == WINDOW_KEY_TAB && strlen(chat[0][0]) > 0) {
                // autocomplete word
                /* strrchr() returns NULL when there is no space; NULL + 1 is
                   undefined behaviour and the old (char*)1 comparison never
                   caught it. Autocomplete the whole line in that case. */
                char* space = strrchr(chat[0][0], ' ');
                char* incomplete = space ? space + 1 : chat[0][0];
                const char* match = hud_ingame_completeword(incomplete);
                if(match) {
                        size_t remaining = sizeof(chat[0][0]) - (size_t)(incomplete - chat[0][0]) - 1;
                        size_t mlen = strlen(match);
                        if(mlen > remaining) mlen = remaining;
                        memcpy(incomplete, match, mlen);
                        incomplete[mlen] = '\0';
                }
        }

        if(chat_input_mode == CHAT_NO_INPUT) {
                if(action == WINDOW_PRESS) {
                        if(demo_is_playing()) {
                                if(key == WINDOW_KEY_DEMO_PAUSE) { demo_playback_toggle_pause(); return; }
                                if(key == WINDOW_KEY_DEMO_SEEK_BACK) { demo_playback_seek(DemoPlaybackState.current_time - 10.0f); return; }
                                if(key == WINDOW_KEY_DEMO_SEEK_FWD) { demo_playback_seek(DemoPlaybackState.current_time + 10.0f); return; }
                                if(key == WINDOW_KEY_DEMO_SPEED_DOWN) { demo_playback_set_speed(DemoPlaybackState.speed * 0.5f); return; }
                                if(key == WINDOW_KEY_DEMO_SPEED_UP) { demo_playback_set_speed(DemoPlaybackState.speed * 2.0f); return; }
                        }
                        if(!network_connected && !aimtrainer_active()) {
                                if(key == WINDOW_KEY_F1) {
                                        camera_mode = CAMERAMODE_SELECTION;
                                }
                                if(key == WINDOW_KEY_F2) {
                                        camera_mode = CAMERAMODE_FPS;
                                }
                                if(key == WINDOW_KEY_F3) {
                                        camera_mode = CAMERAMODE_SPECTATOR;
                                        cameracontroller_reset_spectator_velocity();
                                }
                                if(key == WINDOW_KEY_F4) {
                                        camera_mode = CAMERAMODE_BODYVIEW;
                                }
                                if(key == WINDOW_KEY_SNEAK) {
                                        log_debug("%f,%f,%f,%f,%f", camera_x, camera_y, camera_z, camera_rot_x, camera_rot_y);
                                        players[local_player_id].pos.x = 256.0F;
                                        players[local_player_id].pos.y = 63.0F;
                                        players[local_player_id].pos.z = 256.0F;
                                        player_prev_snap(local_player_id);
                                }
                        }

                        if(cp_open && !show_exit) {
                                if(key == WINDOW_KEY_COLORPICKER || key == WINDOW_KEY_ESCAPE) {
                                        hud_colorpicker_close(1);
                                        return;
                                }
                                /* N would re-lock the cursor underneath the open picker. */
                                if(key == WINDOW_KEY_NO)
                                        return;
                        } else if(key == WINDOW_KEY_COLORPICKER && !show_exit
                                  && players[local_player_id].held_item == TOOL_BLOCK
                                  && players[local_player_id].alive
                                  && players[local_player_id].team != TEAM_SPECTATOR
                                  && camera_mode == CAMERAMODE_FPS && screen_current == SCREEN_NONE
                                  && !network_map_transfer) {
                                hud_colorpicker_open();
                                return;
                        }

                        if(key == WINDOW_KEY_NO || (show_exit && key == WINDOW_KEY_ESCAPE)) {
                                show_exit = 0;
                                window_mousemode(WINDOW_CURSOR_DISABLED);
                                return;
                        } else if(key == WINDOW_KEY_YES) {
                                if(show_exit) {
                                        hud_change(&hud_serverlist);
                                } else {
                                        window_textinput(1);
                                        chat_input_mode = CHAT_TEAM_INPUT;
                                        chat_scroll_offset = 0;
                                }
                        }

                        if(show_exit) {
                                return;
                        }

                        if(key == WINDOW_KEY_LASTTOOL && config_key(WINDOW_KEY_LASTTOOL)
                           && (pie_menu_opened()
                               || (config_key(WINDOW_KEY_PIE_MENU)
                                   && config_key(WINDOW_KEY_LASTTOOL)->def == config_key(WINDOW_KEY_PIE_MENU)->def)))
                                return; /* a shared menu binding must not change tools */
                        if(!aimtrainer_active() && key == WINDOW_KEY_LASTTOOL) {
                                int tmp = players[local_player_id].held_item;
                                players[local_player_id].held_item = local_player_lasttool;
                                local_player_lasttool = tmp;
                                player_on_held_item_change(players + local_player_id);
                        }

                        if(key == WINDOW_KEY_VOLUME_UP) {
                                settings.volume = min(settings.volume + 1, 10);
                        }
                        if(key == WINDOW_KEY_VOLUME_DOWN) {
                                settings.volume = max(settings.volume - 1, 0);
                        }
                        if(key == WINDOW_KEY_VOLUME_UP || key == WINDOW_KEY_VOLUME_DOWN) {
                                sound_volume(settings.volume / 10.0F);
                                char volstr[64];
                                sprintf(volstr, "Volume: %i", settings.volume);
                                chat_add(0, 0x00FFFF, volstr);
                        }

                        if(key == WINDOW_KEY_MAP_ZOOM) {
                                settings.minimap_zoom++;
                                if(settings.minimap_zoom > 5)
                                        settings.minimap_zoom = 1;
                        }

                        if(key == WINDOW_KEY_FLASHLIGHT && screen_current == SCREEN_NONE
                           && camera_mode == CAMERAMODE_FPS
                           && players[local_player_id].connected
                           && players[local_player_id].alive
                           && players[local_player_id].team != TEAM_SPECTATOR) {
                                /* A V1 server confirms the new state; do not
                                   locally predict a denied light request. */
                                if(flashlight_ext_negotiated()) {
                                        if(network_connected && !demo_is_playing()) {
                                                uint8_t request[3];
                                                flashlight_ext_request(local_player_id, request);
                                                network_send(FLASHLIGHT_PACKET_ID, request, sizeof(request));
                                        }
                                } else if(lighting_flashlight_toggle()) {
                                        sound_create(SOUND_LOCAL, &sound_switch, 0.0F, 0.0F, 0.0F);
                                }
                        }

                        if(key == WINDOW_KEY_COMMAND) {
                                window_textinput(1);
                                chat_input_mode = CHAT_ALL_INPUT;
                                chat_scroll_offset = 0;
                                strcpy(chat[0][0], "/");
                                /* Cursor must follow the prefilled "/", otherwise stale
                                   chat_cursor (typically 0) places typed chars before the
                                   slash, producing "kill/" instead of "/kill". */
                                chat_cursor = (int)strlen(chat[0][0]);
                        }

                        if(key == WINDOW_KEY_CHAT) {
                                window_textinput(1);
                                chat_input_mode = CHAT_ALL_INPUT;
                                chat_scroll_offset = 0;
                        }

                        if((key == WINDOW_KEY_CURSOR_UP || key == WINDOW_KEY_CURSOR_DOWN || key == WINDOW_KEY_CURSOR_LEFT
                                || key == WINDOW_KEY_CURSOR_RIGHT)
                           && camera_mode == CAMERAMODE_FPS && players[local_player_id].held_item == TOOL_BLOCK) {
                                int found = 0;
                                for(int y = 0; y < 8 && !found; y++) {
                                        for(int x = 0; x < 8; x++) {
                                                if(texture_block_color(x, y) == players[local_player_id].block.packed) {
                                                        switch(key) {
                                                                case WINDOW_KEY_CURSOR_LEFT:
                                                                        x--;
                                                                        if(x < 0)
                                                                                x = 7;
                                                                        break;
                                                                case WINDOW_KEY_CURSOR_RIGHT:
                                                                        x++;
                                                                        if(x > 7)
                                                                                x = 0;
                                                                        break;
                                                                case WINDOW_KEY_CURSOR_UP:
                                                                        y--;
                                                                        if(y < 0)
                                                                                y = 7;
                                                                        break;
                                                                case WINDOW_KEY_CURSOR_DOWN:
                                                                        y++;
                                                                        if(y > 7)
                                                                                y = 0;
                                                                        break;
                                                        }
                                                        players[local_player_id].block.packed = texture_block_color(x, y);
                                                        network_updateColor();
                                                        found = 1;
                                                        break;
                                                }
                                        }
                                }
                if(!found) {
                                players[local_player_id].block.packed = texture_block_color(3, 0);
                                network_updateColor();
                        }
                } else if((key == WINDOW_KEY_CURSOR_UP || key == WINDOW_KEY_CURSOR_DOWN || key == WINDOW_KEY_CURSOR_LEFT
                                   || key == WINDOW_KEY_CURSOR_RIGHT)
                                  && camera_mode == CAMERAMODE_SPECTATOR) {
                        int found = 0;
                        unsigned int cur = rgb((int)(fog_color[0] * 255.0F + 0.5F), (int)(fog_color[1] * 255.0F + 0.5F), (int)(fog_color[2] * 255.0F + 0.5F));
                        for(int py = 0; py < 8 && !found; py++) {
                                for(int px = 0; px < 8; px++) {
                                        if(texture_block_color(px, py) == cur) {
                                                switch(key) {
                                                        case WINDOW_KEY_CURSOR_LEFT:
                                                                px--;
                                                                if(px < 0) px = 7;
                                                                break;
                                                        case WINDOW_KEY_CURSOR_RIGHT:
                                                                px++;
                                                                if(px > 7) px = 0;
                                                                break;
                                                        case WINDOW_KEY_CURSOR_UP:
                                                                py--;
                                                                if(py < 0) py = 7;
                                                                break;
                                                        case WINDOW_KEY_CURSOR_DOWN:
                                                                py++;
                                                                if(py > 7) py = 0;
                                                                break;
                                                }
                                                cur = texture_block_color(px, py);
                                                fog_color[0] = (cur & 0xFF) / 255.0F;
                                                fog_color[1] = ((cur >> 8) & 0xFF) / 255.0F;
                                                fog_color[2] = ((cur >> 16) & 0xFF) / 255.0F;
                                                spec_color_palette_time = window_time() + 2.0;
                                                found = 1;
                                                break;
                                        }
                                }
                        }
                        if(!found) {
                                cur = texture_block_color(3, 0);
                                fog_color[0] = (cur & 0xFF) / 255.0F;
                                fog_color[1] = ((cur >> 8) & 0xFF) / 255.0F;
                                fog_color[2] = ((cur >> 16) & 0xFF) / 255.0F;
                                spec_color_palette_time = window_time() + 2.0;
                        }
                }

                        if(key == WINDOW_KEY_RELOAD && camera_mode == CAMERAMODE_FPS
                           && players[local_player_id].held_item == TOOL_GUN) {
                                weapon_reload();
                        }

                        if(key == WINDOW_KEY_SWITCH_CAMERA && (camera_mode == CAMERAMODE_BODYVIEW || camera_mode == CAMERAMODE_SPECTATOR)) {
                                cameracontroller_bodyview_mode = !cameracontroller_bodyview_mode;
                        }

                        if(key == WINDOW_KEY_NEXT_PLAYER && camera_mode == CAMERAMODE_BODYVIEW) {
                                hud_switch_next_player();
                        }

                        if(!aimtrainer_active() && screen_current == SCREEN_NONE
                           && (camera_mode == CAMERAMODE_FPS
                               || (camera_mode == CAMERAMODE_SPECTATOR && edit_mode_local()))) {
                                unsigned char tool_switch = 0;
                                switch(key) {
                                        case WINDOW_KEY_TOOL1:
                                                if(players[local_player_id].held_item != TOOL_SPADE) {
                                                        local_player_lasttool = players[local_player_id].held_item;
                                                        players[local_player_id].held_item = TOOL_SPADE;
                                                        tool_switch = 1;
                                                }
                                                break;
                                        case WINDOW_KEY_TOOL2:
                                                if(players[local_player_id].held_item != TOOL_BLOCK) {
                                                        local_player_lasttool = players[local_player_id].held_item;
                                                        players[local_player_id].held_item = TOOL_BLOCK;
                                                        tool_switch = 1;
                                                }
                                                break;
                                        case WINDOW_KEY_TOOL3:
                                                if(players[local_player_id].held_item != TOOL_GUN) {
                                                        local_player_lasttool = players[local_player_id].held_item;
                                                        players[local_player_id].held_item = TOOL_GUN;
                                                        tool_switch = 1;
                                                }
                                                break;
                                        case WINDOW_KEY_TOOL4:
                                                if(players[local_player_id].held_item != TOOL_GRENADE) {
                                                        local_player_lasttool = players[local_player_id].held_item;
                                                        players[local_player_id].held_item = TOOL_GRENADE;
                                                        tool_switch = 1;
                                                }
                                                break;
                                }

                                if(tool_switch) {
                                        sound_create(SOUND_LOCAL, &sound_switch, 0.0F, 0.0F, 0.0F);
                                        player_on_held_item_change(players + local_player_id);
                                        /* Direct number-key selection is deliberate:
                                           don't flash the rotating tool-switch
                                           overlay (it only appears when switching
                                           via the scroll wheel / Q, which is the
                                           discoverable path).  The item_showup
                                           cooldown set above is kept, so the new
                                           tool still can't fire instantly. */
                                        players[local_player_id].items_show = 0;
                                }
                        }

                        if(screen_current == SCREEN_NONE) {
                                if(!aimtrainer_active() && key == WINDOW_KEY_CHANGETEAM) {
                                        screen_current = SCREEN_TEAM_SELECT;
                                        return;
                                }
                                /* Aim trainer keeps the normal gun-select key: the
                                   offline screen below swaps the gun directly. */
                                if(key == WINDOW_KEY_CHANGEWEAPON) {
                                        screen_current = SCREEN_GUN_SELECT;
                                        return;
                                }
                        }

                        if(screen_current == SCREEN_TEAM_SELECT) {
                                int new_team = 256;
                                int anonymous_spectator = 0;
                                switch(key) {
                                        case WINDOW_KEY_SELECT1: new_team = TEAM_1; break;
                                        case WINDOW_KEY_SELECT2: new_team = TEAM_2; break;
                                        case WINDOW_KEY_SELECT3: new_team = TEAM_SPECTATOR; break;
                                        case WINDOW_KEY_SELECT4:
                                                new_team = TEAM_SPECTATOR;
                                                anonymous_spectator = !network_logged_in;
                                                break;
                                }
                                if(new_team <= 255) {
                                        if(network_logged_in) {
                                                struct PacketChangeTeam p;
                                                p.player_id = local_player_id;
                                                p.team = new_team;
                                                network_send(PACKET_CHANGETEAM_ID, &p, sizeof(p));
                                                // If switching from spectator to a team, show weapon select
                                                if(players[local_player_id].team == TEAM_SPECTATOR && new_team != TEAM_SPECTATOR) {
                                                        screen_current = SCREEN_GUN_SELECT;
                                                } else {
                                                        screen_current = SCREEN_NONE;
                                                }
                                                return;
                                        } else {
                                                local_player_newteam = new_team;
                                                if(new_team == TEAM_SPECTATOR) {
                                                        struct PacketExistingPlayer login;
                                                        login.player_id = local_player_id;
                                                        login.team = local_player_newteam;
                                                        login.weapon = WEAPON_RIFLE;
                                                        login.held_item = TOOL_GUN;
                                                        login.kills = 0;
                                                        login.blue = players[local_player_id].block.blue;
                                                        login.green = players[local_player_id].block.green;
                                                        login.red = players[local_player_id].block.red;
                                                        const char* join_name = anonymous_spectator ? "Anonymous" : settings.name;
                                                        strncpy(login.name, join_name, sizeof(login.name) - 1);
                                                        login.name[sizeof(login.name) - 1] = '\0';
                                                        network_send(PACKET_EXISTINGPLAYER_ID, &login,
                                                                                 sizeof(login) - sizeof(login.name) + strlen(join_name) + 1);
                                                        screen_current = SCREEN_NONE;
                                                } else {
                                                        screen_current = SCREEN_GUN_SELECT;
                                                }
                                                return;
                                        }
                                }
                                if((key == WINDOW_KEY_CHANGETEAM || key == WINDOW_KEY_ESCAPE)
                                   && (!network_connected || (network_connected && network_logged_in))) {
                                        screen_current = SCREEN_NONE;
                                        return;
                                }
                        }
                        if(screen_current == SCREEN_GUN_SELECT) {
                                int new_gun = 255;
                                switch(key) {
                                        case WINDOW_KEY_SELECT1: new_gun = WEAPON_RIFLE; break;
                                        case WINDOW_KEY_SELECT2: new_gun = WEAPON_SMG; break;
                                        case WINDOW_KEY_SELECT3: new_gun = WEAPON_SHOTGUN; break;
                                }
                                if(new_gun < 255) {
                                        if(aimtrainer_active()) {
                                                players[local_player_id].weapon = new_gun;
                                                players[local_player_id].held_item = TOOL_GUN;
                                                weapon_set(false);
                                                player_on_held_item_change(players + local_player_id);
                                                screen_current = SCREEN_NONE;
                                                return;
                                        }
                                        if(network_logged_in) {
                                                struct PacketChangeWeapon p;
                                                p.player_id = local_player_id;
                                                p.weapon = new_gun;
                                                network_send(PACKET_CHANGEWEAPON_ID, &p, sizeof(p));
                                        } else {
                                                struct PacketExistingPlayer login;
                                                login.player_id = local_player_id;
                                                login.team = local_player_newteam;
                                                login.weapon = new_gun;
                                                login.held_item = TOOL_GUN;
                                                login.kills = 0;
                                                login.blue = players[local_player_id].block.blue;
                                                login.green = players[local_player_id].block.green;
                                                login.red = players[local_player_id].block.red;
                                                strncpy(login.name, settings.name, sizeof(login.name) - 1);
                                                login.name[sizeof(login.name) - 1] = '\0';
                                                network_send(PACKET_EXISTINGPLAYER_ID, &login,
                                                                         sizeof(login) - sizeof(login.name) + strlen(settings.name) + 1);
                                        }
                                        screen_current = SCREEN_NONE;
                                        return;
                                }
                                if((key == WINDOW_KEY_CHANGEWEAPON || key == WINDOW_KEY_ESCAPE)
                                   && (!network_connected || (network_connected && network_logged_in))) {
                                        screen_current = SCREEN_NONE;
                                        return;
                                }
                        }

                        if(key == WINDOW_KEY_ESCAPE) {
                                if(network_map_transfer) {
                                        hud_change(&hud_serverlist);
                                        return;
                                }

                                show_exit ^= 1;
                                if(show_exit) {
                                        hud_change(&hud_settings);
                                }

                                window_mousemode(show_exit ? WINDOW_CURSOR_ENABLED : WINDOW_CURSOR_DISABLED);
                                return;
                        }

                        if(key == WINDOW_KEY_PICKCOLOR && players[local_player_id].held_item == TOOL_BLOCK) {
                                players[local_player_id].item_disabled = window_time();
                                /* No tool-switch overlay here: copying a color
                                   is not a tool change, and showing the overlay
                                   made it peek through the colour palette. */

                                struct Camera_HitType hit;
                                camera_hit_fromplayer(&hit, local_player_id, camera_hit_range());

                                switch(hit.type) {
                                        case CAMERA_HITTYPE_BLOCK:
                                                players[local_player_id].block.packed = map_get(hit.x, hit.y, hit.z);
                                                float dmg = (100.0F - map_damage_get(hit.x, hit.y, hit.z)) / 100.0F * 0.75F + 0.25F;
                                                players[local_player_id].block.red *= dmg;
                                                players[local_player_id].block.green *= dmg;
                                                players[local_player_id].block.blue *= dmg;
                                                break;
                                        case CAMERA_HITTYPE_PLAYER:
                                                players[local_player_id].block.packed = players[hit.player_id].block.packed;
                                                break;
                                        case CAMERA_HITTYPE_NONE:
                                        default:
                                                players[local_player_id].block.red = fog_color[0] * 255.0F + 0.5F;
                                                players[local_player_id].block.green = fog_color[1] * 255.0F + 0.5F;
                                                players[local_player_id].block.blue = fog_color[2] * 255.0F + 0.5F;
                                                break;
                                }
                                network_updateColor();
                        }
                }
        } else {
                if(action != WINDOW_RELEASE) {
                        int shift_held = window_shift_down();

                        if(key == WINDOW_KEY_V && mods) {
                                const char* clipboard = window_clipboard();
                                if(clipboard) {
                                        chat_sel_delete();
                                        chat_cursor_clamp();
                                        size_t len = strlen(chat[0][0]);
                                        size_t cap = sizeof(chat[0][0]);
                                        size_t paste_len = strlen(clipboard);
                                        size_t room = (len < cap - 1) ? (cap - 1 - len) : 0;
                                        if(paste_len > room) paste_len = room;
                                        memmove(chat[0][0] + chat_cursor + paste_len,
                                                        chat[0][0] + chat_cursor,
                                                        len - chat_cursor + 1);
                                        for(size_t i = 0; i < paste_len; i++) {
                                                char c = clipboard[i];
                                                if(c == '\r') c = '\n';
                                                else if(c == '\t') c = ' ';
                                                chat[0][0][chat_cursor + i] = c;
                                        }
                                        chat_cursor += (int)paste_len;
                                        chat_sel_clear();
                                }
                                return;
                        }

                        if(key == WINDOW_KEY_C && mods) {
                                chat_sel_copy_to_clipboard();
                                return;
                        }

#ifdef USE_SDL
                        if(internal == SDLK_x && mods) {
#else
                        if(internal == 88 /* X */ && mods) {
#endif
                                if(chat_sel_active()) {
                                        chat_sel_copy_to_clipboard();
                                        chat_sel_delete();
                                }
                                return;
                        }

#ifdef USE_SDL
                        if(internal == SDLK_a && mods) {
#else
                        if(internal == 65 /* A */ && mods) {
#endif
                                int len = (int)strlen(chat[0][0]);
                                chat_sel_anchor = 0;
                                chat_cursor = len;
                                return;
                        }

                        if(key == WINDOW_KEY_HISTORY_PREVIOUS) {
                                float avail_w = hud_chat_avail_w();
                                int rs[CHAT_INPUT_MAX_ROWS], rl[CHAT_INPUT_MAX_ROWS];
                                int rows = chat_wrap(avail_w, rs, rl, CHAT_INPUT_MAX_ROWS);
                                int cr = 0, cc = 0;
                                chat_cursor_to_rowcol(rs, rl, rows, &cr, &cc);
                                if(cr == 0) {
                                        if(chat_history_pos < 127) {
                                                strncpy(chat[0][0], chat[2][++chat_history_pos], sizeof(chat[0][0]) - 1);
                                                chat[0][0][sizeof(chat[0][0]) - 1] = '\0';
                                                chat_cursor = (int)strlen(chat[0][0]);
                                                chat_sel_clear();
                                        }
                                } else {
                                        int dst = cr - 1;
                                        int target = cc; if(target > rl[dst]) target = rl[dst];
                                        chat_cursor_move_with_shift(rs[dst] + target, shift_held);
                                }
                        }

                        if(key == WINDOW_KEY_HISTORY_NEXT) {
                                float avail_w = hud_chat_avail_w();
                                int rs[CHAT_INPUT_MAX_ROWS], rl[CHAT_INPUT_MAX_ROWS];
                                int rows = chat_wrap(avail_w, rs, rl, CHAT_INPUT_MAX_ROWS);
                                int cr = 0, cc = 0;
                                chat_cursor_to_rowcol(rs, rl, rows, &cr, &cc);
                                if(cr >= rows - 1) {
                                        if(chat_history_pos > 0) {
                                                strncpy(chat[0][0], chat[2][--chat_history_pos], sizeof(chat[0][0]) - 1);
                                                chat[0][0][sizeof(chat[0][0]) - 1] = '\0';
                                                chat_cursor = (int)strlen(chat[0][0]);
                                                chat_sel_clear();
                                        }
                                } else {
                                        int dst = cr + 1;
                                        int target = cc; if(target > rl[dst]) target = rl[dst];
                                        chat_cursor_move_with_shift(rs[dst] + target, shift_held);
                                }
                        }

                        if(key == WINDOW_KEY_CURSOR_LEFT) {
                                if(chat_sel_active() && !shift_held) {
                                        int lo, hi;
                                        chat_sel_range(&lo, &hi);
                                        chat_cursor = lo;
                                        chat_sel_clear();
                                } else {
                                        int new_cur = chat_cursor;
                                        if(new_cur > 0) {
                                                new_cur--;
                                                while(new_cur > 0
                                                          && ((unsigned char)chat[0][0][new_cur] & 0xC0) == 0x80)
                                                        new_cur--;
                                        }
                                        chat_cursor_move_with_shift(new_cur, shift_held);
                                }
                        }
                        if(key == WINDOW_KEY_CURSOR_RIGHT) {
                                if(chat_sel_active() && !shift_held) {
                                        int lo, hi;
                                        chat_sel_range(&lo, &hi);
                                        chat_cursor = hi;
                                        chat_sel_clear();
                                } else {
                                        int len = (int)strlen(chat[0][0]);
                                        int new_cur = chat_cursor;
                                        if(new_cur < len) {
                                                new_cur++;
                                                while(new_cur < len
                                                          && ((unsigned char)chat[0][0][new_cur] & 0xC0) == 0x80)
                                                        new_cur++;
                                        }
                                        chat_cursor_move_with_shift(new_cur, shift_held);
                                }
                        }
                        /* Home/End/Delete are registered bindings (config.c), so
                           window.c routes them by internal id with the raw keycode
                           in `internal`: they never arrive as WINDOW_KEY_UNKNOWN
                           with a legacy scancode, which is why these edits used
                           to do nothing in chat. */
                        if(key == WINDOW_KEY_HOME)
                                chat_cursor_move_with_shift(0, shift_held);
                        if(key == WINDOW_KEY_END)
                                chat_cursor_move_with_shift((int)strlen(chat[0][0]), shift_held);
                        if(key == WINDOW_KEY_DELETE) {
                                int len = (int)strlen(chat[0][0]);
                                if(!chat_sel_delete() && chat_cursor < len) {
                                        int del_end = chat_cursor + 1;
                                        while(del_end < len
                                                  && ((unsigned char)chat[0][0][del_end] & 0xC0) == 0x80)
                                                del_end++;
                                        memmove(chat[0][0] + chat_cursor,
                                                        chat[0][0] + del_end,
                                                        len - del_end + 1);
                                }
                        }

                        if(key == WINDOW_KEY_ESCAPE || key == WINDOW_KEY_ENTER) {
                                chat_history_pos = 0;
                                if(key == WINDOW_KEY_ENTER && strlen(chat[0][0]) > 0) {
                                        for(size_t i = 0; chat[0][0][i]; i++)
                                                if(chat[0][0][i] == '\n') chat[0][0][i] = ' ';
                                        if(!aimtrainer_command(chat[0][0]))
                                                network_send_chat((chat_input_mode == CHAT_ALL_INPUT) ? CHAT_ALL : CHAT_TEAM,
                                                                  chat[0][0]);
                                        sound_create(SOUND_LOCAL, &sound_chat, 0.0F, 0.0F, 0.0F);
                                        chat_add(2, 0, chat[0][0]);
                                }
                                window_textinput(0);
                                chat_input_mode = CHAT_NO_INPUT;
                                chat_scroll_offset = 0;
                                chat[0][0][0] = 0;
                                chat_cursor = 0;
                                chat_input_rows = 1;
                                chat_sel_clear();
                        }
                        if(key == WINDOW_KEY_BACKSPACE) {
                                chat_cursor_clamp();
                                if(chat_sel_delete()) {
                                        /* selection consumed the keystroke */
                                } else if(chat_cursor > 0) {
                                        int del_start = chat_cursor - 1;
                                        while(del_start > 0
                                                  && ((unsigned char)chat[0][0][del_start] & 0xC0) == 0x80)
                                                del_start--;
                                        size_t len = strlen(chat[0][0]);
                                        memmove(chat[0][0] + del_start,
                                                        chat[0][0] + chat_cursor,
                                                        len - chat_cursor + 1);
                                        chat_cursor = del_start;
                                }
                        }
                }
        }
}

static void hud_ingame_touch(void* finger, int action, float x, float y, float dx, float dy) {
        if(!finger) return; /* Touch tracking is full; there is no start position. */
        window_setmouseloc(x, y);
        struct window_finger* f = (struct window_finger*)finger;

#ifdef USE_TOUCH
        if(demo_is_playing()) {
                float scalef = settings.window_height / 600.0f;
                float bar_w  = settings.window_width * 0.6f;
                float bar_h  = 8.0f * scalef;
                float bar_x  = (settings.window_width - bar_w) * 0.5f;
                float bar_y  = settings.window_height - 28.0f * scalef;
                float text_h = 13.0f * scalef;

                /* bar_y is the OpenGL top edge; in touch/screen coords (y=0 at top):
                   bar occupies [bar_top_sc, bar_bot_sc], text row sits below that. */
                float bar_top_sc  = settings.window_height - bar_y;
                float bar_bot_sc  = bar_top_sc + bar_h;
                float text_row_sc = bar_bot_sc + 18.0f * scalef;
                float hit_pad     = 14.0f * scalef;

                /* Update scrub target on MOVE/UP; only actually seek on UP so
                   backward seeks (which require a full world reset + replay) fire
                   once, and forward seeks don't trigger repeated chunk rebuilds. */
                if(demo_scrub_finger == finger && action != TOUCH_DOWN) {
                        float t = (x - bar_x) / bar_w * DemoPlaybackState.duration;
                        if(t < 0.0f) t = 0.0f;
                        if(t > DemoPlaybackState.duration) t = DemoPlaybackState.duration;
                        demo_scrub_target = t;
                        if(action == TOUCH_UP) {
                                demo_playback_seek(demo_scrub_target);
                                demo_scrub_finger = NULL;
                        }
                        return;
                }

                if(action == TOUCH_DOWN) {
                        /* Bar: start scrubbing. */
                        if(f->start.x >= bar_x && f->start.x <= bar_x + bar_w
                           && f->start.y >= bar_top_sc - hit_pad
                           && f->start.y <= bar_bot_sc + hit_pad) {
                                demo_scrub_finger = finger;
                                float t = (f->start.x - bar_x) / bar_w * DemoPlaybackState.duration;
                                if(t < 0.0f) t = 0.0f;
                                if(t > DemoPlaybackState.duration) t = DemoPlaybackState.duration;
                                demo_scrub_target = t;
                                return;
                        }

                        /* Text row: speed label (left) and pause/play/restart button (right). */
                        if(f->start.x >= bar_x && f->start.x <= bar_x + bar_w
                           && f->start.y >= text_row_sc - hit_pad
                           && f->start.y <= text_row_sc + hit_pad) {

                                char speed_buf[8];
                                snprintf(speed_buf, sizeof(speed_buf), "%.4gx",
                                         (double)DemoPlaybackState.speed);
                                float speed_w = font_length(text_h, speed_buf) + 8.0f * scalef;

                                const char* btn = DemoPlaybackState.finished ? "|<" :
                                                  DemoPlaybackState.paused   ? "|>" : "||";
                                float btn_w = font_length(text_h, btn) + 8.0f * scalef;

                                if(f->start.x <= bar_x + speed_w) {
                                        /* Cycle speed: 0.25 -> 0.5 -> 1 -> 2 -> 4 -> 0.25 */
                                        static const float speeds[] = {0.25f, 0.5f, 1.0f, 2.0f, 4.0f};
                                        int n = (int)(sizeof(speeds) / sizeof(speeds[0]));
                                        int idx = 0;
                                        for(int i = 0; i < n; i++) {
                                                if(fabsf(DemoPlaybackState.speed - speeds[i]) < 0.01f) {
                                                        idx = i;
                                                        break;
                                                }
                                        }
                                        demo_playback_set_speed(speeds[(idx + 1) % n]);
                                        return;
                                }

                                if(f->start.x >= bar_x + bar_w - btn_w) {
                                        if(DemoPlaybackState.finished)
                                                demo_playback_seek(0.0f);
                                        else
                                                demo_playback_toggle_pause();
                                        return;
                                }
                        }
                }
        }
#endif

        /* Selection overlays take priority over the on-screen controls below:
           while one is open the screen is divided into thirds (left / middle /
           right tap targets), and the control hit tests must not intercept and
           consume those taps first.

           A selection only fires on a TOUCH_UP whose TOUCH_DOWN this overlay saw
           itself. The top-bar buttons act on TOUCH_DOWN, so the very tap that
           opens the overlay would otherwise deliver its TOUCH_UP here and
           instantly "select" whatever third the button happens to sit in. */
        static void* overlay_down_finger = NULL;
        if(screen_current == SCREEN_TEAM_SELECT || screen_current == SCREEN_GUN_SELECT) {
                int gun = (screen_current == SCREEN_GUN_SELECT);

                /* The top button row stays live while the overlay is open so that
                   tapping Team/Weapon again toggles the popup closed (those buttons
                   send WINDOW_KEY_CHANGETEAM/-WEAPON, which the keyboard handler
                   treats as "close"). Such a tap is a button press, not a thirds
                   selection. */
                if(action != TOUCH_MOVE) {
                        int k = 0;
                        while(hud_ingame_onscreencontrol(k, NULL, -1)) {
                                if(is_inside_centered(f->start.x, settings.window_height - f->start.y,
                                                                          settings.window_height * (0.2F + 0.175F * k),
                                                                          settings.window_height * 0.96F,
                                                                          settings.window_height * 0.15F, settings.window_height * 0.1F)) {
                                        overlay_down_finger = NULL;
                                        hud_ingame_onscreencontrol(k, NULL, (action == TOUCH_DOWN) ? 1 : 0);
                                        return;
                                }
                                k++;
                        }
                }

                if(action == TOUCH_DOWN)
                        overlay_down_finger = finger;
                if(action == TOUCH_UP && finger == overlay_down_finger) {
                        overlay_down_finger = NULL;
                        /* The three visible anchors (labels + 3D models) sit in columns
                           centered at 1/4, 1/2 and 3/4 of the window width, but the model
                           offsets are a *perspective* projection: they scale with window
                           HEIGHT and the FOV, not with width. On wide dev screens the
                           right-hand model happened to fall inside the right third
                           (x > 2/3 w); on narrower aspect ratios / larger FOVs it drifts
                           left of that line, so tapping it selected the MIDDLE zone —
                           i.e. "tap team 2, spawn as spectator". Splitting at the
                           midpoints between the anchor columns (3/8 and 5/8) keeps every
                           anchor safely inside its own zone across aspect ratios. */
                        if(x < settings.window_width * 0.375F)
                                hud_ingame_keyboard(WINDOW_KEY_SELECT1, WINDOW_PRESS, 0, 0);
                        else if(x > settings.window_width * 0.625F)
                                hud_ingame_keyboard(gun ? WINDOW_KEY_SELECT3 : WINDOW_KEY_SELECT2, WINDOW_PRESS, 0, 0);
                        else
                                hud_ingame_keyboard(gun ? WINDOW_KEY_SELECT2 : WINDOW_KEY_SELECT3, WINDOW_PRESS, 0, 0);
                }
                return;
        }
        overlay_down_finger = NULL;

        if(action != TOUCH_MOVE) {
                int k = 0;
                while(hud_ingame_onscreencontrol(k, NULL, -1)) {
                        if(is_inside_centered(f->start.x, settings.window_height - f->start.y,
                                                                  settings.window_height * (0.2F + 0.175F * k), settings.window_height * 0.96F,
                                                                  settings.window_height * 0.15F, settings.window_height * 0.1F)) {
                                hud_ingame_onscreencontrol(k, NULL, (action == TOUCH_DOWN) ? 1 : 0);
                                return;
                        }
                        k++;
                }
                if(is_inside_centered(f->start.x, settings.window_height - f->start.y,
                                                          settings.window_width - settings.window_height * 0.075F, settings.window_height * 0.6F,
                                                          settings.window_height * 0.15F, settings.window_height * 0.1F)) {
                        hud_ingame_onscreencontrol(64, NULL, (action == TOUCH_DOWN) ? 1 : 0);
                        return;
                }
                if(is_inside_centered(f->start.x, settings.window_height - f->start.y,
                                                          settings.window_width - settings.window_height * 0.075F, settings.window_height * 0.45F,
                                                          settings.window_height * 0.15F, settings.window_height * 0.1F)) {
                        hud_ingame_onscreencontrol(65, NULL, (action == TOUCH_DOWN) ? 1 : 0);
                        return;
                }
                /* Spectator free-camera toggle plate. */
                if(hud_ingame_onscreencontrol(68, NULL, -1)
                   && is_inside_centered(f->start.x, settings.window_height - f->start.y,
                                         settings.window_width - settings.window_height * 0.075F, settings.window_height * 0.3F,
                                         settings.window_height * 0.15F, settings.window_height * 0.1F)) {
                        if(action == TOUCH_DOWN)
                                hud_ingame_onscreencontrol(68, NULL, 1);
                        return;
                }
                /* Jump/Crouch plates below the joystick. Hit-testing keys off the
                   finger's START position (like every other control), so a press that
                   begins on a button stays a button even if it wanders, and a stick
                   grab can't slide into a button.
                   VIRTUAL hit rect is much larger than the visual plate
                   (0.24 x 0.22H vs 0.15 x 0.1H) and is the invisible touch zone
                   only — the drawn button is unchanged. Sizing is bounded by two
                   neighbours:
                     - Horizontally: the two plate centers are 0.21H apart
                       (0.195H and 0.405H), so a half-width of 0.12H makes them
                       just meet at x=0.30H. Crouch is tested first, so the seam
                       resolves to crouch — harmless.
                     - Vertically/up: the joystick ring occupies flipped-y
                       ~[0.15H, 0.45H]. The rect top at ~0.20H overlaps the ring's
                       bottom sliver; again buttons-first means a low stick grab
                       that strays down reads as the button, which is the
                       forgiving behaviour anyway.
                     - Vertically/down: extends to the screen bottom. iOS may
                       first-pass eat a touch that STARTS in the home-indicator
                       strip, but presses land near the plate center (cy=0.08H),
                       well clear of it, so the extra downward area is usable. */
                if(camera_mode == CAMERAMODE_FPS || camera_mode == CAMERAMODE_SPECTATOR) {
                        if(is_inside_centered(f->start.x, settings.window_height - f->start.y, settings.window_height * 0.195F,
                                                                  settings.window_height * 0.09F, settings.window_height * 0.24F,
                                                                  settings.window_height * 0.22F)) {
                                hud_ingame_onscreencontrol(67, NULL, (action == TOUCH_DOWN) ? 1 : 0);
                                return;
                        }
                        if(is_inside_centered(f->start.x, settings.window_height - f->start.y, settings.window_height * 0.405F,
                                                                  settings.window_height * 0.09F, settings.window_height * 0.24F,
                                                                  settings.window_height * 0.22F)) {
                                hud_ingame_onscreencontrol(66, NULL, (action == TOUCH_DOWN) ? 1 : 0);
                                return;
                        }
                }
        }

        if(screen_current == SCREEN_NONE) {
                /* Block-colour palette (bottom-right). Only while actually holding
                   the block tool in FPS — that's the only time the grid is drawn,
                   and the only time we steal this corner from camera look. A tap
                   selects the swatch under the finger; that's all that's needed
                   (no drag/scrub). The whole gesture is consumed (return) so a
                   tap that wobbles into a tiny drag can't swing the camera.
                   window.c excludes this same rect from the aim zone under the
                   same condition, so the finger is delivered here, not to look. */
                if(camera_mode == CAMERAMODE_FPS && players[local_player_id].held_item == TOOL_BLOCK
                   && palette_contains(f->start.x, f->start.y)) {
                        if(action == TOUCH_DOWN) {
                                int gx, gy;
                                palette_cell_clamp(x, y, &gx, &gy);
                                players[local_player_id].block.packed = texture_block_color(gx, gy);
                                network_updateColor();
                        }
                        return;
                }
                {
                        /* The minimap's own rect, at whatever HUD scale it is
                           drawn with; the old 0.25*height corner missed the map
                           at high scale and caught empty screen at low scale. */
                        float mm_x0, mm_y0, mm_x1, mm_y1;
                        hud_minimap_rect(&mm_x0, &mm_y0, &mm_x1, &mm_y1);
                        if(action == TOUCH_DOWN && x >= mm_x0 && x <= mm_x1
                           && y >= mm_y0 && y <= mm_y1) {
                                window_pressed_keys[WINDOW_KEY_MAP] = !window_pressed_keys[WINDOW_KEY_MAP];
                                return;
                        }
                }
                if((camera_mode == CAMERAMODE_FPS || camera_mode == CAMERAMODE_SPECTATOR)
                   && distance2D(f->start.x, f->start.y, settings.window_height * 0.3F, settings.window_height * 0.7F)
                           < (settings.window_height * 0.15F) * (settings.window_height * 0.15F)) {
                        float mx = max(min(x - settings.window_height * 0.3F, settings.window_height * 0.2F),
                                                   -settings.window_height * 0.2F);
                        float my = max(min(y - settings.window_height * 0.7F, settings.window_height * 0.2F),
                                                   -settings.window_height * 0.2F);
                        hud_ingame_touch_x = mx;
                        hud_ingame_touch_y = -my;
                        if(absf(mx) > settings.window_height * 0.045F) {
                                window_pressed_keys[WINDOW_KEY_LEFT] = mx < 0;
                                window_pressed_keys[WINDOW_KEY_RIGHT] = mx > 0;
                        } else {
                                window_pressed_keys[WINDOW_KEY_LEFT] = 0;
                                window_pressed_keys[WINDOW_KEY_RIGHT] = 0;
                        }
                        if(absf(my) > settings.window_height * 0.045F) {
                                window_pressed_keys[WINDOW_KEY_UP] = my < 0;
                                window_pressed_keys[WINDOW_KEY_DOWN] = my > 0;
                        } else {
                                window_pressed_keys[WINDOW_KEY_UP] = 0;
                                window_pressed_keys[WINDOW_KEY_DOWN] = 0;
                        }
                        // window_pressed_keys[WINDOW_KEY_CROUCH] = (window_time()-f->down_time)>0.25F &&
                        // absf(mx)<settings.window_height*0.06F && absf(my)<settings.window_height*0.06F;
                        window_pressed_keys[WINDOW_KEY_SPRINT]
                                = absf(mx) > settings.window_height * 0.19F || absf(my) > settings.window_height * 0.19F;
                        if(action == TOUCH_UP) {
                                window_pressed_keys[WINDOW_KEY_LEFT] = 0;
                                window_pressed_keys[WINDOW_KEY_RIGHT] = 0;
                                window_pressed_keys[WINDOW_KEY_UP] = 0;
                                window_pressed_keys[WINDOW_KEY_DOWN] = 0;
                                window_pressed_keys[WINDOW_KEY_SPRINT] = 0;
                                // window_pressed_keys[WINDOW_KEY_CROUCH] = 0;
                                hud_ingame_touch_x = 0;
                                hud_ingame_touch_y = 0;
                        }
                        return;
                }
                if(camera_mode == CAMERAMODE_BODYVIEW && action == TOUCH_UP) {
                        /* A tap is a click, not a hold: button_map[] in
                           hud_ingame_mouseclick() latches on PRESS and only clears on
                           RELEASE, so an unpaired PRESS here left the trigger held
                           forever — the player would respawn firing nonstop. */
                        if(x < settings.window_width / 2) {
                                hud_ingame_mouseclick(0, 0, WINDOW_MOUSE_LMB, WINDOW_PRESS, 0);
                                hud_ingame_mouseclick(0, 0, WINDOW_MOUSE_LMB, WINDOW_RELEASE, 0);
                        }
                        if(x > settings.window_width / 2) {
                                hud_ingame_mouseclick(0, 0, WINDOW_MOUSE_RMB, WINDOW_PRESS, 0);
                                hud_ingame_mouseclick(0, 0, WINDOW_MOUSE_RMB, WINDOW_RELEASE, 0);
                        }
                        return;
                }
                if(chat_input_mode == CHAT_NO_INPUT && f->start.x < settings.window_width * 0.4F
                   && f->start.y > settings.window_height * 0.55F && absf(dy) > absf(dx)) {
                        static float chat_swipe_accum = 0.0F;
                        int max_offset = 127 - chat_messages;
                        if(max_offset < 0) max_offset = 0;
                        chat_swipe_accum += dy / (settings.window_height * 0.04F);
                        int step = (int)chat_swipe_accum;
                        if(step != 0) {
                                chat_swipe_accum -= step;
                                chat_scroll_offset += step;
                                if(chat_scroll_offset < 0) chat_scroll_offset = 0;
                                if(chat_scroll_offset > max_offset) chat_scroll_offset = max_offset;
                        }
                        return;
                }
                if(chat_input_mode != CHAT_NO_INPUT && f->start.x < settings.window_width * 0.4F 
                   && absf(dy) > absf(dx) && action == TOUCH_MOVE) {
                        static float chat_history_input_accum = 0.0F;
                        int max_offset = 127 - chat_messages;
                        if(max_offset < 0) max_offset = 0;
                        chat_history_input_accum += dy / (settings.window_height * 0.04F);
                        int step = (int)chat_history_input_accum;
                        if(step != 0) {
                                chat_history_input_accum -= step;
                                chat_scroll_offset += step;
                                if(chat_scroll_offset < 0) chat_scroll_offset = 0;
                                if(chat_scroll_offset > max_offset) chat_scroll_offset = max_offset;
                        }
                        return;
                }
                if(0) {
                        camera_rot_x -= dx * 0.002F;
                        camera_rot_y += dy * 0.002F;
                        camera_overflow_adjust();
                        return;
                }
        }
}

struct hud hud_ingame = {
        hud_ingame_init,
        hud_ingame_render3D,
        hud_ingame_render,
        hud_ingame_keyboard,
        hud_ingame_mouselocation,
        hud_ingame_mouseclick,
        hud_ingame_scroll,
        hud_ingame_touch,
        NULL,
        1,
        0,
        NULL,
        /* render_2D_overlay */ NULL,
};

/*         HUD_SERVERLIST START        */

static http_t* request_serverlist = NULL;
static http_t* request_version = NULL;
static int server_count = 0;
static int player_count = 0;
static struct serverlist_entry* serverlist;
static int serverlist_source = 0;
static int serverlist_is_outdated;
static int serverlist_checked_for_updates = 0;
static int serverlist_con_established;
static pthread_mutex_t serverlist_lock;

/* REMARK - THE SERVER LIST'S REQUEST LIFECYCLE (read this before changing
   it):
   The server list owns exactly one request, and it is released exactly
   once. The two hands below are the only ones that may touch
   request_serverlist: the stop hand releases the request AND clears the
   pointer before anything else can release it again, so a request can
   never be freed twice.

   The old code did not do this. A failed fetch released the request and
   then called hud_serverlist_init(), which released it a second time - a
   double free - and tore the whole screen down: the connection, the
   pings, the news strip and the list itself (hud_serverlist_init sets
   server_count to zero). Every failed fetch therefore blanked the list
   and kicked the client off the server, and the list flickered between
   "Fetching servers..." and its rows. A failed fetch now only starts the
   request again; the screen is left alone. */
static void hud_serverlist_request_stop(void) {
        if(!request_serverlist)
                return;
        http_release(request_serverlist);
        request_serverlist = NULL;
}

static void hud_serverlist_request_start(void) {
        const char* url = serverlist_source == 0 ? "http://services.buildandshoot.com/serverlist.json" : "http://checkpoint.aos.coffee/serverlist.json";
        /* This screen doubles as its own refresh: the request that is
           still running is given up before a new one starts, or every
           visit would leak a request and its thread. */
        hud_serverlist_request_stop();
        request_serverlist = http_get(url, NULL);
}

static void hud_serverlist_copy_field(char* dst, size_t size, const JSON_Object* object, const char* key) {
        const char* value = json_object_get_string(object, key);
        snprintf(dst, size, "%s", value ? value : "");
}

/* The player counts arrive as JSON numbers. A hostile or broken server
   can send a negative, fractional or endless value, and turning one of
   those into an int is undefined. The value is checked and clamped
   first, so the list only ever holds a number a server can have. */
static int hud_serverlist_count(const JSON_Object* object, const char* key) {
        double value = json_object_get_number(object, key);
        if(!isfinite(value) || value <= 0.0)
                return 0;
        if(value >= 100000.0)
                return 100000;
        return (int)value;
}

/* Two-step server selection for touch: a first tap on a row only highlights it
   (records its identifier here); a second tap on the same, already-highlighted
   row actually joins. Tapping a different row moves the highlight there instead
   of joining. Empty string means nothing is selected. */
static char serverlist_selected[64] = "";

/* Joining is deferred to the end of the render pass: server_c() blocks until
   the connection is up and switches huds, so calling it from inside the row
   loop both truncates the frame at the tapped row (everything below it never
   renders, and that broken frame stays visible for the whole connect) and
   runs hud_change() while microui windows are still open. */
static bool serverlist_join_pending = false;
static char serverlist_join_addr[256];
static char serverlist_join_name[32];
static bool serverlist_join_has_name = false;
static int serverlist_join_max = 0;

/* The strip keeps at most this many tiles; whatever else the book holds is
   read, not shown. */
#define SERVERLIST_NEWS_MAX 7

static struct serverlist_news_entry {
        struct texture image;
        char caption[65];
        char url[129];
        float tile_size;
        int color;
        struct serverlist_news_entry* next;
} serverlist_news;

static int serverlist_news_exists = 0;

static void hud_serverlist_clear_news(void) {
        struct serverlist_news_entry* entry = serverlist_news.next;
        if(serverlist_news.image.texture_id || serverlist_news.image.pixels)
                texture_delete(&serverlist_news.image);
        while(entry) {
                struct serverlist_news_entry* next = entry->next;
                if(entry->image.texture_id || entry->image.pixels)
                        texture_delete(&entry->image);
                free(entry);
                entry = next;
        }
        memset(&serverlist_news, 0, sizeof(serverlist_news));
        serverlist_news_exists = 0;
}

/* Fresh news at every launch: the book lives in the repo, and the client
   asks for it each time it starts. The HTTPS client blocks, so the fetch
   rides its own short-lived thread; until it lands the strip shows the
   local copy, and the strip reloads as the book and then each of its
   pictures land. Pictures download again at every launch - a download
   that fails or stalls on a slow line leaves the old picture in place,
   and the new one takes over the moment it has arrived. */
#define SERVERLIST_NEWS_BASE_URL \
        "https://raw.githubusercontent.com/TheRealSerius/KyroSpades_TD/main/resources/Banner"

static pthread_t serverlist_news_thread;
static int serverlist_news_fetch_started = 0;
/* Set by the fetch thread when a book or a picture has landed. The
   render pass takes the flag with an exchange, so an arrival that
   happens while the strip is being rebuilt is not lost. */
static volatile int serverlist_news_fresh = 0;

/* Where the book is fetched from: the book itself names its home. The
   "source" key holds, in plain text, the base URL of its own folder, so
   the strip can be pointed at another repository without rebuilding the
   client. The local copy carries the key between launches; a book that
   carries none falls back to the built-in home above. */
static void hud_serverlist_news_base(char* out, size_t out_size) {
        snprintf(out, out_size, "%s", SERVERLIST_NEWS_BASE_URL);
        size_t size = 0;
        unsigned char* data = file_load_sized("Banner/news.json", &size);
        JSON_Value* js = data ? json_parse_string((char*)data) : NULL;
        JSON_Object* book = js ? json_value_get_object(js) : NULL;
        const char* source = book ? json_object_get_string(book, "source") : NULL;
        if(source && (!strncmp(source, "http://", 7) || !strncmp(source, "https://", 8))
           && strlen(source) < out_size && !strpbrk(source, " \t\r\n"))
                snprintf(out, out_size, "%s", source);
        if(js)
                json_value_free(js);
        free(data);
        size_t n = strlen(out);
        while(n > 0 && out[n - 1] == '/')
                out[--n] = '\0';
}

/* Every picture the fresh book names, downloaded again each launch. The
   download renames into place, so the old picture shows until the new one
   lands, and each arrival reloads the strip. Names stay plain file names:
   never a path, never a traversal. */
static void hud_serverlist_news_fetch_pictures(const char* base, const httpclient_options* opts) {
        size_t size = 0;
        unsigned char* data = file_load_sized("Banner/news.json", &size);
        JSON_Value* js = data ? json_parse_string((char*)data) : NULL;
        JSON_Object* book = js ? json_value_get_object(js) : NULL;
        JSON_Array* tiles = book ? json_object_get_array(book, "tiles") : NULL;
        for(size_t k = 0; tiles && k < json_array_get_count(tiles); k++) {
                JSON_Object* s = json_array_get_object(tiles, (unsigned)k);
                const char* image = s ? json_object_get_string(s, "image") : NULL;
                if(!image || !*image || strchr(image, '/') || strchr(image, '\\') || strchr(image, ':'))
                        continue;
                char path[256];
                snprintf(path, sizeof(path), "Banner/%s", image);
                char url[768];
                snprintf(url, sizeof(url), "%s/%s", base, image);
                char err[256] = {0};
                httpclient_response res;
                httpclient_response_init(&res);
                if(httpclient_download(url, path, opts, &res, err, sizeof(err)) == 0) {
                        /* the new picture has landed: the strip swaps to it */
                        __atomic_store_n(&serverlist_news_fresh, 1, __ATOMIC_RELEASE);
                } else {
                        log_warn("news fetch: picture %s did not arrive: %s", image, err);
                }
                httpclient_response_free(&res);
        }
        if(js)
                json_value_free(js);
        free(data);
}

static void* hud_serverlist_news_fetch(void* arg) {
        (void)arg;
        /* a release install may not ship the folder; the book needs it */
#ifdef _WIN32
        _mkdir("Banner");
#else
        mkdir("Banner", 0755);
#endif
        httpclient_options opts;
        httpclient_options_init(&opts);
        opts.user_agent = "KyroSpades";
        opts.connect_timeout_ms = 5000;
        opts.io_timeout_ms = 10000;
        httpclient_response res;
        httpclient_response_init(&res);
        char err[256] = {0};
        char base[512];
        hud_serverlist_news_base(base, sizeof(base));
        char url[576];
        snprintf(url, sizeof(url), "%s/news.json", base);
        /* the client writes through a temporary name and renames into
           place, so a failed or interrupted fetch never breaks the local
           copy the strip is already showing */
        if(httpclient_download(url, "Banner/news.json", &opts, &res, err, sizeof(err)) == 0) {
                /* the fresh book landed - said out loud, so a strip that
                   never changes can tell a failed fetch from a slow one */
                log_info("news fetch: the fresh book arrived");
                /* the fresh book may name a new home: its pictures come
                   from there, and the next launch fetches from there */
                hud_serverlist_news_base(base, sizeof(base));
                hud_serverlist_news_fetch_pictures(base, &opts);
                __atomic_store_n(&serverlist_news_fresh, 1, __ATOMIC_RELEASE);
        } else {
                log_warn("news fetch: the fresh book did not arrive: %s", err);
        }
        httpclient_response_free(&res);
        return NULL;
}

/* The news strip rides a plain file in the game's own folder now, not the
   defunct aos.party endpoint: Banner/news.json, one JSON object whose
   "tiles" array carries the strip - the "_help" key beside it is the
   book's own manual, read by people and skipped by the loader. A tile is
   either a coloured card or a picture: the card names its caption and its
   colour (color, the decimal form of 0xRRGGBB), the picture names a PNG
   file that lives beside the book - "banner1.png" is Banner/banner1.png, a
   living file, never base64 - and carries no caption. Both may carry the
   link a click follows (url - an aos:// address joins that server,
   anything else opens in the browser) and the tile's width factor
   (tilesize, a multiple of the tile's height); the array's order is the
   tiles' left-to-right position, and at most SERVERLIST_NEWS_MAX of them
   load. */
static void hud_serverlist_load_news(void) {
        size_t size = 0;
        unsigned char* data = file_load_sized("Banner/news.json", &size);
        if(!data)
                return;

        JSON_Value* js = json_parse_string((char*)data);
        JSON_Object* book = json_value_get_object(js);
        JSON_Array* news = json_object_get_array(book, "tiles");
        int news_entries = json_array_get_count(news);
        if(!js || !book || !news || news_entries < 1) {
                log_warn("Banner/news.json failed to parse; the strip keeps its tiles");
                json_value_free(js);
                free(data);
                return;
        }
        if(news_entries > SERVERLIST_NEWS_MAX)
                news_entries = SERVERLIST_NEWS_MAX;

        hud_serverlist_clear_news();
        struct serverlist_news_entry* current = &serverlist_news;

        for(int k = 0; k < news_entries; k++) {
                JSON_Object* s = json_array_get_object(news, k);
                if(json_object_get_string(s, "caption"))
                        strncpy(current->caption, json_object_get_string(s, "caption"), sizeof(current->caption) - 1);
                if(json_object_get_string(s, "url"))
                        strncpy(current->url, json_object_get_string(s, "url"), sizeof(current->url) - 1);
                current->tile_size = json_object_get_number(s, "tilesize");
                if(current->tile_size <= 0.0F)
                        current->tile_size = 2.0F;
                current->color = json_object_get_number(s, "color");
                const char* image_name = json_object_get_string(s, "image");
                if(image_name && !strchr(image_name, '/') && !strchr(image_name, '\\')
                   && !strchr(image_name, ':') && !strstr(image_name, "..")) {
                        /* the picture is a living file beside the book: a plain
                           PNG in the Banner folder, named in the entry */
                        char path[256];
                        snprintf(path, sizeof(path), "Banner/%s", image_name);
                        size_t img_size = 0;
                        unsigned char* img_data = file_load_sized(path, &img_size);
                        if(img_data && img_size) {
                                unsigned char* buffer = NULL;
                                unsigned width = 0, height = 0;
                                unsigned err = lodepng_decode32(&buffer, &width, &height, img_data, img_size);
                                if(!err && width > 0 && height > 0 && width <= INT_MAX && height <= INT_MAX) {
                                        texture_create_buffer(&current->image, (int)width, (int)height, buffer, 1);
                                        texture_filter(&current->image, TEXTURE_FILTER_LINEAR);
                                } else {
                                        free(buffer);
                                }
                        }
                        free(img_data);
                        log_info("news tile picture %s: %s", path,
                                  (current->image.texture_id || current->image.pixels) ? "loaded" : "missing");
                }
                current->next = (k < news_entries - 1) ? calloc(1, sizeof(struct serverlist_news_entry)) : NULL;
                if(k < news_entries - 1 && !current->next) break;
                current = current->next;
        }

        json_value_free(js);
        free(data);
        serverlist_news_exists = 1;
}

void hud_deinit(void) {
        hud_serverlist_request_stop();
        if(serverlist_news_fetch_started) {
                pthread_join(serverlist_news_thread, NULL);
                serverlist_news_fetch_started = 0;
        }
#ifdef JENKINS_BUILD
        if(request_version) http_release(request_version);
#endif
        hud_serverlist_clear_news();
        free(serverlist);
        serverlist = NULL;
        free(hud_serverlist.ctx);
        free(hud_settings.ctx);
        free(hud_controls.ctx);
        free(hud_chatlog.ctx);
        free(hud_demolist.ctx);
        free(hud_skins.ctx);
        free(hud_macros.ctx);
        free(hud_recording.ctx);
        free(hud_replay.ctx);
        free(hud_towerdefense.ctx);
        free(hud_singleplayer.ctx);
}

static char serverlist_input[128];

static void pinned_load();
static void pinned_save();
static int pinned_contains(const char* identifier);
static void pinned_toggle(const char* identifier);

static bool aimtrainer_requested;

void hud_process_aimtrainer_request(void) {
        if(!aimtrainer_requested)
                return;
        aimtrainer_requested = false;
        if(!aimtrainer_start()) {
                chat_showpopup("Could not open Aim Trainer", 3.0F, rgb(255, 180, 180));
                return;
        }
        ping_stop();
        hud_serverlist_request_stop();
        chat_clear(0);
        show_exit = 0;
        screen_current = SCREEN_NONE;
        window_title("Aim Trainer");
        hud_change(&hud_ingame);
        chat_add(0, rgb(255, 255, 255),
                 "Aim Trainer: /easy, /medium, /hard, /pro for practice.\n"
                 "Timed round: /challenge <easy|medium|hard|pro> (/chalenge also works).");
}

static void hud_serverlist_init() {
        aimtrainer_stop();
        ping_stop();
        network_disconnect();
        window_title(NULL);
        rpc_seti(RPC_VALUE_SLOTS, 0);
        show_exit = 0;

        window_mousemode(WINDOW_CURSOR_ENABLED);

        player_count = 0;
        server_count = 0;
        serverlist_selected[0] = '\0';
        serverlist_join_pending = false;
        hud_serverlist_request_start();
#ifdef JENKINS_BUILD
        if (!serverlist_checked_for_updates) {
                serverlist_is_outdated = 0;
                if(request_version) {
                        http_release(request_version);
                        request_version = NULL;
                }
#if defined(__amd64__) || defined(__x86_64__)
                request_version = http_get("http://butter.penguins.win/api/version/", NULL);
#elif defined(__i386__)
                request_version = http_get("http://butter.penguins.win/api/version32/", NULL);
#endif
                serverlist_checked_for_updates = 1;
        }
#endif
        /* The news tiles read the game's own copy first - instant, and
           there even offline - then a fresh book is fetched once a launch;
           the strip reloads in the render pass as the book and then each
           of its pictures land. */
        if(!serverlist_news_exists)
                hud_serverlist_load_news();
        if(!serverlist_news_fetch_started) {
                if(pthread_create(&serverlist_news_thread, NULL, hud_serverlist_news_fetch, NULL) == 0) {
                        serverlist_news_fetch_started = 1;
                }
        }

        serverlist_con_established = request_serverlist != NULL;
        memcpy(serverlist_input, settings.last_address, sizeof settings.last_address);

        /* hud_serverlist_init doubles as the Refresh handler and runs on every
           visit to this screen. Re-running pthread_mutex_init() on a mutex that
           the async ping-update path may be holding is undefined behavior --
           initialize it exactly once. (The unconditional window_textinput(1)
           that used to live here is gone: the keyboard now opens only when the
           address field is focused, see hud_textbox/hud_ime_update.) */
        static int serverlist_lock_ready = 0;
        if(!serverlist_lock_ready) {
                pthread_mutex_init(&serverlist_lock, NULL);
                serverlist_lock_ready = 1;
        }
        pinned_load();
}

static int compare_pinned(const void* a, const void* b) {
        struct serverlist_entry* aa = (struct serverlist_entry*)a;
        struct serverlist_entry* bb = (struct serverlist_entry*)b;
        if(aa->pinned && !bb->pinned) return -1;
        if(!aa->pinned && bb->pinned) return 1;
        return 0;
}

static int hud_serverlist_sort(const void* a, const void* b) {
        struct serverlist_entry* aa = (struct serverlist_entry*)a;
        struct serverlist_entry* bb = (struct serverlist_entry*)b;

        int cp = compare_pinned(a, b);
        if(cp) return cp;

        /* The comparisons are relational. Subtracting the values could
           overflow for an extreme count, and a comparator that overflows
           breaks the contract qsort expects of it. */
        if(aa->current != bb->current)
                return aa->current > bb->current ? -1 : 1;
        if(aa->max != bb->max)
                return aa->max > bb->max ? -1 : 1;
        if(aa->ping != bb->ping)
                return aa->ping > bb->ping ? 1 : -1;

        return strcmp(aa->name, bb->name);
}

static int hud_serverlist_sort_players(const void* a, const void* b) {
        struct serverlist_entry* aa = (struct serverlist_entry*)a;
        struct serverlist_entry* bb = (struct serverlist_entry*)b;

        int cp = compare_pinned(a, b);
        if(cp) return cp;

        /* Highest player count first; max slots break ties, then name. */
        if(aa->current != bb->current)
                return aa->current > bb->current ? -1 : 1;
        if(aa->max != bb->max)
                return aa->max > bb->max ? -1 : 1;
        return strcmp(aa->name, bb->name);
}

static int hud_serverlist_sort_name(const void* a, const void* b) {
        struct serverlist_entry* aa = (struct serverlist_entry*)a;
        struct serverlist_entry* bb = (struct serverlist_entry*)b;

        int cp = compare_pinned(a, b);
        if(cp) return cp;

        return strcmp(aa->name, bb->name);
}

static int hud_serverlist_sort_map(const void* a, const void* b) {
        struct serverlist_entry* aa = (struct serverlist_entry*)a;
        struct serverlist_entry* bb = (struct serverlist_entry*)b;

        int cp = compare_pinned(a, b);
        if(cp) return cp;

        return strcmp(aa->map, bb->map);
}

static int hud_serverlist_sort_mode(const void* a, const void* b) {
        struct serverlist_entry* aa = (struct serverlist_entry*)a;
        struct serverlist_entry* bb = (struct serverlist_entry*)b;

        int cp = compare_pinned(a, b);
        if(cp) return cp;

        return strcmp(aa->gamemode, bb->gamemode);
}

static int hud_serverlist_sort_ping(const void* a, const void* b) {
        struct serverlist_entry* aa = (struct serverlist_entry*)a;
        struct serverlist_entry* bb = (struct serverlist_entry*)b;

        int cp = compare_pinned(a, b);
        if(cp) return cp;

        if(aa->ping != bb->ping)
                return aa->ping > bb->ping ? 1 : -1;
        return 0;
}

static void hud_serverlist_pingupdate(void* e, float time_delta, char* aos) {
        pthread_mutex_lock(&serverlist_lock);
        if(!e) {
                /* Ping update for an existing entry: bail if the list is empty. */
                if(!serverlist || server_count <= 0) {
                        pthread_mutex_unlock(&serverlist_lock);
                        return;
                }
                for(int k = 0; k < server_count; k++)
                        if(!strcmp(serverlist[k].identifier, aos)) {
                                serverlist[k].ping = ceil(time_delta * 1000.0F);
                                break;
                        }
        } else {
                struct serverlist_entry* grown
                        = realloc(serverlist, (size_t)(server_count + 1) * sizeof(struct serverlist_entry));
                if(!grown) {
                        pthread_mutex_unlock(&serverlist_lock);
                        log_warn("serverlist: out of memory, entry dropped");
                        return;
                }
                serverlist = grown;
                memcpy(serverlist + server_count, e, sizeof(struct serverlist_entry));
                server_count++;
        }

        if(serverlist && server_count > 0)
                qsort(serverlist, server_count, sizeof(struct serverlist_entry), hud_serverlist_sort);
        pthread_mutex_unlock(&serverlist_lock);
}

#define MAX_PINNED 128
static char pinned_identifiers[MAX_PINNED][32];
static int pinned_count = 0;

static void pinned_load() {
        if(!file_exists("pinned_servers.txt")) return;
        size_t sz = 0;
        unsigned char* data = file_load_sized("pinned_servers.txt", &sz);
        if(!data) return;
        pinned_count = 0;
        char* p = (char*)data;
        char* end = (char*)data + sz;
        while(p < end && pinned_count < MAX_PINNED) {
                char* nl = strchr(p, '\n');
                ptrdiff_t len = nl ? (nl - p) : (end - p);
                /* A file written on another system ends its lines with a
                   carriage return: it is not part of the name. */
                if(len > 0 && p[len - 1] == '\r') len--;
                if(len > 0 && len < (ptrdiff_t)sizeof(pinned_identifiers[0])) {
                        memcpy(pinned_identifiers[pinned_count], p, (size_t)len);
                        pinned_identifiers[pinned_count][len] = 0;
                        pinned_count++;
                }
                p = nl ? nl + 1 : end;
        }
        free(data);
}

static void pinned_save() {
        void* f = file_open("pinned_servers.txt", "w");
        if(!f) return;
        for(int k = 0; k < pinned_count; k++)
                file_printf(f, "%s\n", pinned_identifiers[k]);
        file_close(f);
}

static int pinned_contains(const char* identifier) {
        for(int k = 0; k < pinned_count; k++)
                if(!strcmp(pinned_identifiers[k], identifier)) return 1;
        return 0;
}

static void pinned_toggle(const char* identifier) {
        int idx = -1;
        for(int k = 0; k < pinned_count; k++)
                if(!strcmp(pinned_identifiers[k], identifier)) { idx = k; break; }
        if(idx >= 0) {
                memmove(&pinned_identifiers[idx], &pinned_identifiers[idx + 1],
                                (pinned_count - idx - 1) * sizeof(pinned_identifiers[0]));
                pinned_count--;
        } else if(pinned_count < MAX_PINNED) {
                strncpy(pinned_identifiers[pinned_count], identifier, sizeof(pinned_identifiers[0]) - 1);
                /* strncpy does not end the string when the source is
                   longer than the count: the terminator is written by
                   hand so the entry is always a proper string. */
                pinned_identifiers[pinned_count][sizeof(pinned_identifiers[0]) - 1] = '\0';
                pinned_count++;
        }
        pinned_save();
}

/* a room that wants a password: asked for in a popup, then joined again */
static char hud_room_pending[16] = "";
static char hud_room_password[64] = "";
static bool hud_room_asking = false;

static void server_c(char* address, char* name, int slots);

static void server_c(char* address, char* name, int slots) {
        chat_clear(0);

        if(file_exists(address)) {
                size_t map_size = 0;
                void* data = file_load_sized(address, &map_size);
                if(!data || !map_size) {
                        log_warn("Could not read map file: %s", address);
                        free(data);
                        return;
                }
                if(!map_vxl_load(data, map_size)) {
                        log_warn("Could not load map file: %s", address);
                        free(data);
                        return;
                }
                free(data);
                chunk_rebuild_all();
                camera_mode = CAMERAMODE_FPS;
                /* Offline local map: there is no server login packet to mark
                   the local player connected/alive, and the FPS controller no
                   longer forces those bits (that used to revive dead networked
                   players). Set up the local player here so physics, HUD and
                   input work. */
                local_player_id = 0;
                players[local_player_id].connected = 1;
                players[local_player_id].alive = 1;
                players[local_player_id].team = TEAM_1;
                players[local_player_id].pos.x = map_size_x / 2.0F;
                players[local_player_id].pos.y = map_size_y - 1.0F;
                players[local_player_id].pos.z = map_size_z / 2.0F;
                players[local_player_id].physics.eye.x = players[local_player_id].pos.x;
                players[local_player_id].physics.eye.y = players[local_player_id].pos.y;
                players[local_player_id].physics.eye.z = players[local_player_id].pos.z;
                players[local_player_id].orientation.x = players[local_player_id].orientation_smooth.x = 1.0F;
                players[local_player_id].orientation.y = players[local_player_id].orientation_smooth.y = 0.0F;
                players[local_player_id].orientation.z = players[local_player_id].orientation_smooth.z = 0.0F;
                local_player_health = 100;
                local_player_blocks = 50;
                local_player_grenades = 3;
                weapon_set(false);
                player_prev_snap(local_player_id);
                window_title(address);
                hud_change(&hud_ingame);
        } else {
                window_title(name);
                if(name && address) {
                        rpc_setv(RPC_VALUE_SERVERNAME, name);
                        rpc_setv(RPC_VALUE_SERVERURL, address);
                        /* Real slot count from the server list when joining
                           from it; 32 (classic AoS max) as fallback. */
                        rpc_seti(RPC_VALUE_SLOTS, slots > 0 ? slots : 32);
                } else {
                        rpc_seti(RPC_VALUE_SLOTS, 0);
                }
                char room_code[16], room_password[64];
                if(network_room_parse(address, room_code, room_password, sizeof room_password)) {
                        /* a friend's match by its room code */
                        if(network_connect_room(room_code, room_password))
                                hud_change(&hud_ingame);
                        else if(network_room_needs_password()) {
                                snprintf(hud_room_pending, sizeof hud_room_pending, "%s", room_code);
                                hud_room_password[0] = 0;
                                hud_room_asking = true;
                        }
                } else if(network_connect_string(address))
                        hud_change(&hud_ingame);
        }

        {
                /* the address is kept for next time; a room's password never is */
                char kept_code[16], kept_password[64];
                if(network_room_parse(address, kept_code, kept_password, sizeof kept_password))
                        snprintf(settings.last_address, sizeof(settings.last_address), "%s", kept_code);
                else
                        snprintf(settings.last_address, sizeof(settings.last_address), "%s", address);
        }
        config_save();
}

static struct texture* hud_serverlist_ui_images(int icon_id, bool* resize) {
        if(icon_id >= 32) {
                struct serverlist_news_entry* current = &serverlist_news;
                int index = 32;
                while(current) {
                        if(index == icon_id) {
                                /* an entry without an image draws no picture: an empty
                                   texture is nothing to sample, and the tile's own
                                   coloured frame carries the entry alone */
                                return (current->image.texture_id || current->image.pixels) ? &current->image : NULL;
                        }

                        index++;
                        current = current->next;
                }
        }

        switch(icon_id) {
                case MU_ICON_CHECK: return &texture_ui_box_check;
                case MU_ICON_EXPANDED: return &texture_ui_expanded;
                case MU_ICON_COLLAPSED: return &texture_ui_collapsed;
                case 16: *resize = true; return &texture_ui_join;
                case 17: *resize = true; return &texture_ui_wait;
                default: return NULL;
        }
}

#define IF_SELECTED(x) x

static void hud_nav_button(mu_Context* ctx, struct hud* hud_struct, const char* name) {
        if(hud_active == hud_struct) {
                mu_Color old_button_bg = ctx->style->colors[MU_COLOR_BUTTON];

                ctx->style->colors[MU_COLOR_BUTTON] = ctx->style->colors[MU_COLOR_BORDER];
                mu_button_ex(ctx, name, 0, MU_OPT_NOINTERACT | MU_OPT_ALIGNCENTER);
                ctx->style->colors[MU_COLOR_BUTTON] = old_button_bg;
        } else {
                if(mu_button(ctx, name))
                        hud_change(hud_struct);
        }
}

void hud_common_sidebar(mu_Context* ctx, float scalex, float scaley) {
        /* Callers pass a scalex that already carries the UI Scale, so the
           navigation column widens with the menu instead of clipping labels
           like "Tower Defense (beta)" at 200%. */
        int sidebar_w = (int)(160 * scalex);
        /* scalex already carries the resolution factor and the UI scale, so on
           a wide screen the column could grow past half of the window and
           leave the settings panel narrower than its label column. */
        int sidebar_cap = (int)((float)settings.window_width * 0.35F);
        if(sidebar_cap > 0 && sidebar_w > sidebar_cap)
                sidebar_w = sidebar_cap;
        mu_layout_row(ctx, 2, (int[]) {sidebar_w, -1}, -1);

        mu_begin_panel(ctx, "Navigation");
        mu_layout_row(ctx, 1, (int[]) {-1}, 0);

#if defined(OS_IOS)
        /* iOS has no hardware back button and no Escape key, and while a menu
           hud is active the in-game HUD (with its on-screen Menu button) isn't
           drawn — so without this there is NO way back into a running game once
           any menu is opened mid-match. Mirror hud_settings_keyboard's Escape
           handler: return to the in-game hud, clear the exit-menu flag,
           recapture the pointer. Connected-only (nothing to resume from the
           disconnected main menu). NOTE: the sidebar superseded the old top
           nav bar, which is where this button used to live - that bar has
           since been removed, so if this sidebar is ever replaced again, the
           Resume entry must move with it. */
        if(network_connected) {
                mu_text_color(ctx, 120, 230, 120);
                if(mu_button(ctx, "Resume")) {
                        hud_change(&hud_ingame);
                        show_exit = 0;
                        window_mousemode(WINDOW_CURSOR_DISABLED);
                }
                mu_text_color_default(ctx);
        }
#endif

        if(!network_connected && !aimtrainer_active()) {
                hud_nav_button(ctx, &hud_serverlist, "Servers");
                if(localserver_available())
                        hud_nav_button(ctx, &hud_singleplayer, "Singleplayer");
                hud_nav_button(ctx, &hud_towerdefense, "Tower Defense (beta)");
                if(mu_button(ctx, "Aim Trainer"))
                        aimtrainer_requested = true;
        }
        if(aimtrainer_active() && mu_button(ctx, "Resume training")) {
                show_exit = 0;
                hud_change(&hud_ingame);
        }

        hud_nav_button(ctx, &hud_settings, "Settings");
        hud_nav_button(ctx, &hud_controls, "Controls");
        hud_nav_button(ctx, &hud_skins, "Skins");
        hud_nav_button(ctx, &hud_macros, "Macros");
        hud_nav_button(ctx, &hud_recording, "Video Recording");
        hud_nav_button(ctx, &hud_replay, "Replay Settings");


        if(!network_connected && !aimtrainer_active())
                hud_nav_button(ctx, &hud_demolist, "Demos");

        if(network_connected)
                hud_nav_button(ctx, &hud_chatlog, "Chat Log");

        if(serverlist_is_outdated) {
                mu_text_color(ctx, 255, 255, 60);
                if(mu_button(ctx, "New updates"))
                        show_update_popup = 1;
                mu_text_color_default(ctx);
        }

        /* The in-game updater offers the new release on the home screen
           only, and only when the background check actually found one.
           The sidebar is shared by every menu, so the button has to be
           tied to the home screen itself. */
        if(hud_active == &hud_serverlist) {
                updater_status update_status;
                updater_get_status(&update_status);

                if(update_status.has_update) {
                        mu_text_color(ctx, 120, 230, 120);
                        if(mu_button(ctx, "update")) {
                                if(updater_can_install())
                                        updater_request_update();
                                else
                                        window_open_url(updater_release_page_url());
                        }
                        mu_text_color_default(ctx);

                        /* While the update runs, the button says what it
                           is doing instead of pretending to be idle. */
                        if(update_status.state == UPDATER_DOWNLOADING || update_status.state == UPDATER_INSTALLING) {
                                char progress[64];
                                if(update_status.total > 0)
                                        snprintf(progress, sizeof(progress), "%d%%", (int) (update_status.progress * 100.0));
                                else
                                        snprintf(progress, sizeof(progress), "...");
                                mu_text(ctx, progress);
                        }
                } else if(update_status.state == UPDATER_FAILED) {
                        mu_text_color(ctx, 255, 60, 60);
                        if(mu_button(ctx, "update failed"))
                                updater_request_check();
                        mu_text_color_default(ctx);
                }
        }

        /* the code friends type to join this match, when it is open to them */
        if(network_connected && localserver_code()[0]) {
                mu_label(ctx, "Room code:");
                mu_text_color(ctx, 120, 230, 120);
                mu_label(ctx, localserver_code());
                mu_text_color_default(ctx);
        }

        mu_text_color(ctx, 255, 60, 60);
        if(mu_button(ctx, aimtrainer_active() ? "Leave training" : (network_connected ? "Disconnect" : "Exit"))) {
                if(network_connected || aimtrainer_active())
                        hud_change(&hud_serverlist);
                else
                        exit(0);
        }
        mu_text_color_default(ctx);

        mu_end_panel(ctx);
}

static void hud_serverlist_render(mu_Context* ctx, float scalex, float scaley) {
        hud_common_render(ctx);

        /* back at the menu: the match of your own is over */
        if(!network_connected && localserver_running())
                localserver_stop();

        mu_Rect frame = mu_rect(0, 0, settings.window_width, settings.window_height);

        if(mu_begin_window_ex(ctx, "Main", frame, MU_OPT_NOFRAME | MU_OPT_NOTITLE | MU_OPT_NORESIZE)) {
                mu_Container* cnt = mu_get_current_container(ctx);
                cnt->rect = frame;

                hud_common_sidebar(ctx, scalex * hud_ui_scale(), scaley);

                hud_entrance(ctx, 0.0F, 0.160F, 4.0F, 0.75F);
                mu_begin_panel(ctx, "Content");
                hud_entrance(ctx, 0.020F, 0.165F, 7.0F, 0.65F);

                mu_layout_row(ctx, 1, (int[]) {-1}, settings.window_height * 0.3F);

                /* the fetch thread lands the book and then each picture;
                   the strip rereads the folder the moment one arrives.
                   The flag is taken with an exchange: an arrival that
                   happens while the strip is being rebuilt must not be
                   swallowed by the clear. */
                if(__atomic_exchange_n(&serverlist_news_fresh, 0, __ATOMIC_ACQ_REL)) {
                        hud_serverlist_load_news();
                }
                if(serverlist_news_exists && settings.show_news) {
                        mu_begin_panel(ctx, "News");
                        mu_Container* news_cnt = mu_get_current_container(ctx);
                        /* The tiles ride the panel's full height: the strip owns no
                           vertical overflow of its own, so no vertical scrollbar
                           ever grows, and the wheel over the panel walks the width
                           instead - the stride that would scroll nowhere vertically
                           goes to the horizontal axis, the panel's own horizontal
                           scrollbar still drags, and other panels keep their wheel. */
                        int tile_h = news_cnt->body.h - ctx->style->padding * 2;
                        if(ctx->scroll_target == news_cnt && ctx->scroll_delta_y)
                                mu_input_scroll(ctx, ctx->scroll_delta_y, -ctx->scroll_delta_y);
                        mu_layout_row(ctx, 0, NULL, 0);

                        struct serverlist_news_entry* current = &serverlist_news;
                        int index = 0;
                        while(current) {
                                int has_image = current->image.texture_id || current->image.pixels;
                                /* an entry shows either its picture or its coloured card:
                                   a caption names the card, a file names the picture, and
                                   an entry with neither is a note the strip skips */
                                if((current->caption[0] || has_image) && tile_h > 0) {
                                        mu_layout_begin_column(ctx);
                                        mu_layout_row(ctx, 1, (int[]) {tile_h * current->tile_size}, tile_h);
                                        if(mu_button_ex(ctx, NULL, 32 + index, MU_OPT_NOFRAME)) {
                                                if(!strncmp("aos://", current->url, 6)) {
                                                        strncpy(serverlist_join_addr, current->url,
                                                                        sizeof(serverlist_join_addr) - 1);
                                                        serverlist_join_addr[sizeof(serverlist_join_addr) - 1] = '\0';
                                                        strncpy(serverlist_join_name, current->caption,
                                                                        sizeof(serverlist_join_name) - 1);
                                                        serverlist_join_name[sizeof(serverlist_join_name) - 1] = '\0';
                                                        serverlist_join_has_name = true;
                                                        serverlist_join_max = 0; /* news tiles carry no player counts */
                                                        serverlist_join_pending = true;
                                                } else {
                                                        file_url(current->url);
                                                }
                                        }
                                        if(!has_image) {
                                                /* The card's own coloured frame, and the caption inside
                                                   it: the entry's colour paints the field as a wash and
                                                   the border at full strength, and the caption rides
                                                   centred over it in the same colour. A picture tile
                                                   draws its file and nothing else - no caption, no
                                                   frame, the picture is the tile. */
                                                mu_Rect tile = ctx->last_rect;
                                                mu_Color tile_color = mu_color(red(current->color), green(current->color), blue(current->color), 255);
                                                mu_draw_rect(ctx, tile, mu_color(red(current->color), green(current->color), blue(current->color), 48));
                                                mu_draw_box(ctx, tile, tile_color);
                                                mu_Color old_text = ctx->style->colors[MU_COLOR_TEXT];
                                                ctx->style->colors[MU_COLOR_TEXT] = tile_color;
/* the caption's own line breaks: a \n in the book splits the
                                                   word over rows - each row centred in the tile, the stack
                                                   itself centred top to bottom. A word without a break
                                                   rides the old one-row answer. */
                                                if(strchr(current->caption, '\n')) {
                                                    char line[sizeof(current->caption)];
                                                    const char* start = current->caption;
                                                    int rows = 1;
                                                    mu_Rect row_rect = tile;
                                                    for(const char* p = current->caption; *p; p++)
                                                        if(*p == '\n')
                                                            rows++;
                                                    row_rect.h = ctx->text_height(ctx->style->font);
                                                    row_rect.y = tile.y + (tile.h - row_rect.h * rows) / 2;
                                                    for(int r = 0; r < rows; r++) {
                                                        size_t n = 0;
                                                        while(start[n] && start[n] != '\n' && n < sizeof(line) - 1)
                                                            n++;
                                                        memcpy(line, start, n);
                                                        line[n] = '\0';
                                                        mu_draw_control_text(ctx, line, row_rect, MU_COLOR_TEXT, MU_OPT_ALIGNCENTER);
                                                        start += n + (start[n] == '\n' ? 1 : 0);
                                                        row_rect.y += row_rect.h;
                                                    }
                                                } else
                                                    mu_draw_control_text(ctx, current->caption, tile, MU_COLOR_TEXT, MU_OPT_ALIGNCENTER);
                                                ctx->style->colors[MU_COLOR_TEXT] = old_text;
                                        }
                                        mu_layout_end_column(ctx);
                                }
                                index++;
                                current = current->next;
                        }

                        mu_end_panel(ctx);
                }

                int a = ctx->text_width(ctx->style->font, "Refresh", 0) * 1.6F;
                int b = ctx->text_width(ctx->style->font, "Local", 0) * 4.0F;
                int c = ctx->text_width(ctx->style->font, "Join", 0) * 2.0F;
                mu_layout_row(ctx, 4, (int[]) {-c - b, -b, -a, -1}, 0);

                if(hud_textbox(ctx, serverlist_input, sizeof(serverlist_input), 0) & MU_RES_SUBMIT)
                        server_c(serverlist_input, NULL, 0);
                if(mu_button_ex(ctx, "Join", 16, MU_OPT_ALIGNRIGHT))
                        server_c(serverlist_input, NULL, 0);

                if(mu_button_ex(ctx, "Local", 16, MU_OPT_ALIGNRIGHT))
                        server_c("aos://16777343:32887", NULL, 0);

                if(mu_button_ex(ctx, "Refresh", 17, MU_OPT_ALIGNRIGHT) && !request_serverlist)
                        hud_serverlist_init();

                mu_layout_row(ctx, 1, (int[]) {-1}, -1);

                mu_begin_panel(ctx, "Servers");
                mu_layout_row(ctx, 1, (int[]) {-1}, 0);
                char source_label[64];
                sprintf(source_label, "Serverlist: %s", serverlist_source == 0 ? "Master" : "checkpoint.aos.coffee");
                if(mu_button(ctx, source_label)) {
                        serverlist_source = !serverlist_source;
                        hud_serverlist_init();
                }

                int width = mu_get_current_container(ctx)->body.w;

                int flag_width = ctx->style->size.y + ctx->style->padding * 2;
                int players_w = ctx->text_width(ctx->style->font, "Players", 0) + ctx->style->padding * 2;
                int col0_w = fminf(82.F * hud_ui_scale(), 0.12F * width);
                if(col0_w < players_w)
                        col0_w = players_w;
                mu_layout_row(ctx, 5, (int[]) {col0_w, 0.418F * width, 0.22F * width, 0.117F * width, -1}, 0);

                if(mu_button(ctx, "Players")) {
                        pthread_mutex_lock(&serverlist_lock);
                        qsort(serverlist, server_count, sizeof(struct serverlist_entry), hud_serverlist_sort_players);
                        pthread_mutex_unlock(&serverlist_lock);
                }
                if(mu_button(ctx, "Name")) {
                        pthread_mutex_lock(&serverlist_lock);
                        qsort(serverlist, server_count, sizeof(struct serverlist_entry), hud_serverlist_sort_name);
                        pthread_mutex_unlock(&serverlist_lock);
                }
                if(mu_button(ctx, "Map")) {
                        pthread_mutex_lock(&serverlist_lock);
                        qsort(serverlist, server_count, sizeof(struct serverlist_entry), hud_serverlist_sort_map);
                        pthread_mutex_unlock(&serverlist_lock);
                }
                if(mu_button(ctx, "Mode")) {
                        pthread_mutex_lock(&serverlist_lock);
                        qsort(serverlist, server_count, sizeof(struct serverlist_entry), hud_serverlist_sort_mode);
                        pthread_mutex_unlock(&serverlist_lock);
                }
                if(mu_button(ctx, "Ping")) {
                        pthread_mutex_lock(&serverlist_lock);
                        qsort(serverlist, server_count, sizeof(struct serverlist_entry), hud_serverlist_sort_ping);
                        pthread_mutex_unlock(&serverlist_lock);
                }

                mu_layout_row(ctx, 6,
                                          (int[]) {col0_w, flag_width, 0.418F * width - flag_width - ctx->style->spacing * 2,
                                                           0.22F * width, 0.117F * width, -1},
                                          0);

                pthread_mutex_lock(&serverlist_lock);
                bool any_row_tapped = false;
                if(server_count > 0) {
                        char total_str[128];
                        int serverlist_need_sort = 0;
                        for(int k = 0; k < server_count; k++) {
                                if(serverlist[k].current >= 0)
                                        sprintf(total_str, "%i/%i", serverlist[k].current, serverlist[k].max);
                                else
                                        strcpy(total_str, "-");

                                int f = ((serverlist[k].current && serverlist[k].current < serverlist[k].max)
                                                 || serverlist[k].current < 0) ?
                                        1 :
                                        2;

                                mu_push_id(ctx, &serverlist[k].identifier, strlen(serverlist[k].identifier));

                                bool is_selected = strcmp(serverlist_selected, serverlist[k].identifier) == 0;

                                if(is_selected)
                                        f = 1;

                                if(is_selected) {
                                        mu_Container* panel = mu_get_current_container(ctx);
                                        mu_Layout* lay = &ctx->layout_stack.items[ctx->layout_stack.idx - 1];
                                        mu_Layout saved = *lay;
                                        mu_Rect cell = mu_layout_next(ctx);
                                        *lay = saved;
                                        mu_Rect band = mu_rect(panel->body.x, cell.y, panel->body.w, cell.h);
                                        mu_draw_surface(ctx, band,
                                                mu_color(hud_accent_red() * 2 / 5, hud_accent_green() * 2 / 5,
                                                                 hud_accent_blue() * 2 / 5, 255),
                                                mu_color(hud_accent_red(), hud_accent_green(),
                                                                 hud_accent_blue(), 255), ctx->style->corner_radius, 0);
                                }


                                mu_text_color(ctx, 230 / f, 230 / f, 230 / f);
                                bool tapped = false;
                                if(mu_button_ex(ctx, total_str, 0, MU_OPT_NOFRAME | MU_OPT_ALIGNCENTER))
                                        tapped = true;
                                if(mu_button_ex(ctx, "", texture_flag_index(serverlist[k].country) + HUD_FLAG_INDEX_START,
                                                                MU_OPT_NOFRAME))
                                        tapped = true;
                                if(mu_button_ex(ctx, serverlist[k].name, 0, MU_OPT_NOFRAME))
                                        tapped = true;
                                if(mu_button_ex(ctx, serverlist[k].map, 0, MU_OPT_NOFRAME))
                                        tapped = true;
                                if(mu_button_ex(ctx, serverlist[k].gamemode, 0, MU_OPT_NOFRAME | MU_OPT_ALIGNCENTER))
                                        tapped = true;

                                if(serverlist[k].ping >= 0) {
                                        if(serverlist[k].ping < 110)
                                                mu_text_color(ctx, 0, 255 / f, 0);
                                        else if(serverlist[k].ping < 200)
                                                mu_text_color(ctx, 255 / f, 255 / f, 0);
                                        else
                                                mu_text_color(ctx, 255 / f, 0, 0);
                                }

                                sprintf(total_str, "%ims", serverlist[k].ping);
                                if(mu_button_ex(ctx, (serverlist[k].ping >= 0) ? total_str : "?", 0,
                                                                MU_OPT_NOFRAME | MU_OPT_ALIGNCENTER))
                                        tapped = true;

                                if(serverlist[k].pinned) {
                                        mu_Container* cnt = mu_get_current_container(ctx);
                                        mu_draw_rect(ctx, mu_rect(cnt->body.x, ctx->last_rect.y, cnt->body.w, ctx->last_rect.h),
                                                                 mu_color(255, 220, 0, 20));
                                }

                                if(ctx->mouse_pressed & MU_MOUSE_RIGHT) {
                                        mu_Container* cnt = mu_get_current_container(ctx);
                                        mu_Rect row_rect = mu_rect(cnt->body.x, ctx->last_rect.y, cnt->body.w, ctx->last_rect.h);
                                        if(mu_mouse_over(ctx, row_rect)) {
                                                pinned_toggle(serverlist[k].identifier);
                                                serverlist[k].pinned = !serverlist[k].pinned;
                                                serverlist_need_sort = 1;
                                        }
                                }

                                mu_pop_id(ctx);

                                if(tapped) {
                                        any_row_tapped = true;
                                        if(is_selected) {
                                                serverlist_selected[0] = '\0';
                                                strncpy(serverlist_join_addr, serverlist[k].identifier,
                                                                sizeof(serverlist_join_addr) - 1);
                                                serverlist_join_addr[sizeof(serverlist_join_addr) - 1] = '\0';
                                                strncpy(serverlist_join_name, serverlist[k].name,
                                                                sizeof(serverlist_join_name) - 1);
                                                serverlist_join_name[sizeof(serverlist_join_name) - 1] = '\0';
                                                serverlist_join_has_name = true;
                                                serverlist_join_max = serverlist[k].max;
                                                serverlist_join_pending = true;
                                        } else {
                                                strncpy(serverlist_selected, serverlist[k].identifier,
                                                                sizeof(serverlist_selected) - 1);
                                                serverlist_selected[sizeof(serverlist_selected) - 1] = '\0';
                                        }
                                }
                        }
                        if(serverlist_need_sort)
                                qsort(serverlist, server_count, sizeof(struct serverlist_entry), hud_serverlist_sort);
                } else {
                        mu_layout_row(ctx, 1, (int[]) {-1}, 0);
                        mu_button_ex(ctx, "Fetching servers...", 0, MU_OPT_NOFRAME | MU_OPT_ALIGNCENTER);
                }
                pthread_mutex_unlock(&serverlist_lock);

                if(ctx->mouse_pressed == MU_MOUSE_LEFT && !any_row_tapped
                   && mu_mouse_over(ctx, mu_get_current_container(ctx)->body))
                        serverlist_selected[0] = '\0';

                mu_text_color_default(ctx);
                mu_end_panel(ctx);

                mu_end_panel(ctx);

                mu_paint_reset(ctx);
                mu_end_window(ctx);
        }

        /* the room asks for a password */
        if(hud_room_asking) {
                int pw_w = hud_ui_len(380.0F);
                int pw_h = hud_ui_len(150.0F);
                int pw_x = (settings.window_width - pw_w) / 2;
                int pw_y = (settings.window_height - pw_h) / 2;
                if(mu_begin_window_ex(ctx, "This room needs a password", mu_rect(pw_x, pw_y, pw_w, pw_h),
                                      MU_OPT_HOLDFOCUS | MU_OPT_NORESIZE | MU_OPT_NOCLOSE)) {
                        mu_Container* pcnt = mu_get_current_container(ctx);
                        mu_bring_to_front(ctx, pcnt);
                        pcnt->rect = mu_rect(pw_x, pw_y, pw_w, pw_h);
                        mu_layout_row(ctx, 1, (int[]) {-1}, 0);
                        mu_label(ctx, hud_room_pending);
                        bool submit = hud_textbox(ctx, hud_room_password, sizeof hud_room_password, 0) & MU_RES_SUBMIT;
                        mu_layout_row(ctx, 2, (int[]) {-hud_ui_len(90.0F), -1}, 0);
                        if(mu_button(ctx, "Join") || submit) {
                                char address[96];
                                snprintf(address, sizeof address, "%s/%s", hud_room_pending, hud_room_password);
                                hud_room_asking = false;
                                hud_room_password[0] = 0;
                                server_c(address, NULL, 0);
                                /* the password is not kept: the line above wiped the copy server_c saved */
                                memset(address, 0, sizeof address);
                        }
                        if(mu_button(ctx, "Cancel")) {
                                hud_room_asking = false;
                                hud_room_password[0] = 0;
                        }
                        mu_end_window(ctx);
                }
        }

        if(window_time() - chat_popup_timer < chat_popup_duration
           && mu_begin_window_ex(ctx, "Disconnected from server", mu_rect(200, 250, 300, 100),
                                                         MU_OPT_HOLDFOCUS | MU_OPT_NORESIZE | MU_OPT_NOCLOSE)) {
                mu_Container* cnt = mu_get_current_container(ctx);
                mu_bring_to_front(ctx, cnt);
                /* Size everything off the font, like the chat-log link modal: the
                   old fixed 300x100 px box truncated both the title and the reason
                   text once the UI font is scaled up on high-DPI / mobile screens. */
                int th = ctx->text_height(ctx->style->font);
                int pad = th;
                int reason_w = ctx->text_width(ctx->style->font, "Reason:", 0) * 1.5F;
                int w = ctx->text_width(ctx->style->font, "Disconnected from server", 0) + 4 * th;
                int t = reason_w + ctx->text_width(ctx->style->font, chat_popup, 0) + 2 * pad;
                if(t > w) w = t;
                int max_w = settings.window_width * 92 / 100;
                if(w > max_w) w = max_w;
                int h = ctx->style->title_height + th + 3 * pad;
                cnt->rect = mu_rect((settings.window_width - w) / 2, (settings.window_height - h) / 3, w, h);
                mu_layout_row(ctx, 2, (int[]) {reason_w, -1}, 0);
                mu_text(ctx, "Reason:");
                mu_text(ctx, chat_popup);
                mu_end_window(ctx);
        }


#ifdef JENKINS_BUILD
        if(request_version) {
                switch(http_process(request_version)) {
                        case HTTP_STATUS_COMPLETED:
                                serverlist_is_outdated = 1;
                                snprintf(latest_ver, sizeof(latest_ver), "%s", request_version->response_data ? request_version->response_data : "");
                                log_info("newest game version: %s", latest_ver);
                                log_info("current game version: %s", JENKINS_BUILD);
                                serverlist_is_outdated = strcmp(latest_ver, JENKINS_BUILD) != 0;
                                http_release(request_version);
                                request_version = NULL;
                                break;
                        case HTTP_STATUS_FAILED:
                                http_release(request_version);
                                request_version = NULL;
                                break;
                }
        }
#endif

        if(request_serverlist) {
                switch(http_process(request_serverlist)) {
                        case HTTP_STATUS_PENDING: break;
                        case HTTP_STATUS_COMPLETED: {
                                if(serverlist_source != 0) {
                                        void* f = file_open("serverlist_debug.txt", "w");
                                        if(f) {
                                                file_printf(f, "%s", request_serverlist->response_data ? request_serverlist->response_data : "");
                                                file_close(f);
                                        }
                                }
                                JSON_Value* js = json_parse_string(request_serverlist->response_data);
                                JSON_Array* servers = json_value_get_array(js);
                                size_t count = json_array_get_count(servers);
                                if(!servers || count > INT_MAX || count > SIZE_MAX / sizeof(struct serverlist_entry)) {
                                        log_warn("Invalid server-list response");
                                        json_value_free(js);
                                        hud_serverlist_request_stop();
                                        break;
                                }
                                struct serverlist_entry* entries = count ? calloc(count, sizeof(*entries)) : NULL;
                                if(count && !entries) {
                                        log_warn("Could not allocate server list");
                                        json_value_free(js);
                                        hud_serverlist_request_stop();
                                        break;
                                }

                                pthread_mutex_lock(&serverlist_lock);
                                free(serverlist);
                                serverlist = entries;
                                server_count = (int)count;
                                ping_start(hud_serverlist_pingupdate);

                                player_count = 0;
                                for(int k = 0; k < server_count; k++) {
                                        JSON_Object* s = json_array_get_object(servers, k);
                                        memset(&serverlist[k], 0, sizeof(struct serverlist_entry));

                                        serverlist[k].current = hud_serverlist_count(s, "players_current");
                                        serverlist[k].max = hud_serverlist_count(s, "players_max");
                                        serverlist[k].ping = -1;

                                        hud_serverlist_copy_field(serverlist[k].name, sizeof(serverlist[k].name), s, "name");
                                        hud_serverlist_copy_field(serverlist[k].map, sizeof(serverlist[k].map), s, "map");
                                        hud_serverlist_copy_field(serverlist[k].gamemode, sizeof(serverlist[k].gamemode), s, "game_mode");
                                        hud_serverlist_copy_field(serverlist[k].identifier, sizeof(serverlist[k].identifier), s, "identifier");
                                        hud_serverlist_copy_field(serverlist[k].country, sizeof(serverlist[k].country), s, "country");

                                        int port;
                                        char ip[32];
                                        if(network_identifier_split(serverlist[k].identifier, ip, &port))
                                                ping_check(ip, port, serverlist[k].identifier);

                                        /* The sum of every server's players is
                                           shown in the header: a list of
                                           extreme counts would wrap it. */
                                        if(player_count > INT_MAX - serverlist[k].current)
                                                player_count = INT_MAX;
                                        else
                                                player_count += serverlist[k].current;
                                }

                                for(int k = 0; k < server_count; k++)
                                        serverlist[k].pinned = pinned_contains(serverlist[k].identifier);

                                if(server_count > 1)
                                        qsort(serverlist, server_count, sizeof(struct serverlist_entry), hud_serverlist_sort);
                                pthread_mutex_unlock(&serverlist_lock);

                                hud_serverlist_request_stop();
                                json_value_free(js);
                                break;
                        }
                        case HTTP_STATUS_FAILED:
                                /* The fetch failed. Only the request is
                                   started again: the screen is left alone.
                                   The old code called hud_serverlist_init()
                                   here, which released the request a second
                                   time (a double free) and tore the whole
                                   screen down - the connection, the pings,
                                   the news strip and the list itself - on
                                   every failed fetch, which is what made
                                   the server list flicker. */
                                hud_serverlist_request_stop();
                                hud_serverlist_request_start();
                                break;
                }
        }

        /* Deferred join: every microui window of this frame is closed by now, so
           the frame the user sees during the (blocking) connect is complete. */
        if(serverlist_join_pending) {
                serverlist_join_pending = false;
                server_c(serverlist_join_addr,
                                 serverlist_join_has_name ? serverlist_join_name : NULL,
                                 serverlist_join_max);
                serverlist_join_max = 0;
        }
}

static void hud_serverlist_touch(void* finger, int action, float x, float y, float dx, float dy) {
        (void)finger;
        window_setmouseloc(x, y);
        /* Drag pans the list; taps fall through to the generic synthetic-mouse path
           which single-clicks like every other menu. */
        if(action == TOUCH_MOVE && hud_serverlist.ctx)
                mu_input_scroll_direct(hud_serverlist.ctx, 0, -dy);
}

struct hud hud_serverlist = {
        hud_serverlist_init,
        NULL,
        hud_serverlist_render,
        NULL,
        NULL,
        NULL,
        NULL,
        hud_serverlist_touch,
        hud_serverlist_ui_images,
        0,
        0,
        NULL,
        /* render_2D_overlay */ NULL,
};

/*         HUD_TOWERDEFENSE START        */

/* The mode's own home screen, opened by the sidebar's Tower Defense (beta)
   tile. The course it plays against is the XRspades training server on
   127.0.0.1:32890; its maps are the .vxl files of the Maps folder that
   server runs beside, headed by the built-in Termina Fields course, and
   its record book is towerdefense_scores.txt, one "mapname wave" line per
   map - the same book XRspades reads its best waves from. The friend code
   and the public games list are the coop plumbing: the code only sits in
   its field for now, and the list stays empty until its lookup endpoint
   exists. */

#define TOWERDEFENSE_MAX_MAPS 48
#define TOWERDEFENSE_MAX_SCORES 128
#define TOWERDEFENSE_MAX_COOP_GAMES 32

static char towerdefense_roster_path[TOWERDEFENSE_MAX_MAPS][256];
static char towerdefense_roster_name[TOWERDEFENSE_MAX_MAPS][80];
static int towerdefense_roster_count = 0;
static int towerdefense_selected = 0;
/* The roster is the menu's own, but the embedded server's /va word asks
   it from the server thread. Every hand that touches the roster takes
   this lock, so a rescan cannot replace the arrays between the count
   and the entries the server thread reads. */
static pthread_mutex_t towerdefense_roster_lock = PTHREAD_MUTEX_INITIALIZER;
static char towerdefense_root[256] = "";
static char towerdefense_maps_dir[512] = "";
static char towerdefense_friend_code[24] = "";
static char towerdefense_score_name[TOWERDEFENSE_MAX_SCORES][80];
static int towerdefense_score_wave[TOWERDEFENSE_MAX_SCORES];
static int towerdefense_score_count = 0;
static char towerdefense_coop_name[TOWERDEFENSE_MAX_COOP_GAMES][48];
static char towerdefense_coop_code[TOWERDEFENSE_MAX_COOP_GAMES][16];
static int towerdefense_coop_players[TOWERDEFENSE_MAX_COOP_GAMES];
static int towerdefense_coop_count = 0;
/* The public games endpoint arrives with the coop feature; until then the
   list stays empty and nothing is fetched. */
static const char* towerdefense_coop_url = NULL;
static http_t* towerdefense_coop_request = NULL;
/* Joining waits for the end of the render pass: server_c() blocks until the
   connection stands and switches huds, the same truncation the server list
   defers. Both Start and Play only request the join here. */
static bool towerdefense_join_pending = false;
/* The join the Join button asks: a fellow's host, not the embedded
   server - the field's word is the whole address.  The beta stands the
   Join button down (it wears the border's grey and answers nothing),
   so nothing sets this flag yet and the branch that reads it waits for
   the day the beta ends.  It stays whole and correct meanwhile. */
static bool towerdefense_join_host = false;

/* The short name of a map file: no folder, no suffix - the spelling the
   server writes into its record book. */
static void towerdefense_short_name(char* dst, size_t size, const char* path) {
        const char* name = strrchr(path, '/');
        name = name ? name + 1 : path;
        snprintf(dst, size, "%s", name);
        char* dot = strrchr(dst, '.');
        if(dot)
                *dot = '\0';
}

/* Where the training server lives: the folder that holds its record
   book, towerdefense_scores.txt, and the mode's maps. An explicit
   towerdefense_dir setting names it outright; otherwise the usual
   XRspades checkout - the folder the training server runs from, beside
   its towerdefense.toml - and only then the game folder itself. The
   checkout comes first: on case-insensitive Windows the game folder's
   stock bsresources "maps" also answers for "Maps", and its
   shot0560.vxl would head the roster. The maps themselves live under
   Resources/TowerDefense/Maps in the checkout; a runtime install
   flattens that - cmake's copy_directory pours the contents of
   resources/ out beside the exe, so TowerDefense/Maps sits at the
   install's root - and a server of its own keeps a plain Maps folder
   beside it. The mode's own spellings answer first; the plain one
   waits. */
/* Where the executable itself lives: shortcuts and launchers start the
   game from working directories that are not the install folder, and the
   maps travel with the exe. SDL answers this on the platforms that use it;
   otherwise the OS does. */
static void td_exe_dir(char* out, size_t cap) {
        out[0] = '\0';
#if defined(USE_SDL)
        char* base = SDL_GetBasePath();
        if(base) {
                size_t n = strlen(base);
                while(n > 0 && (base[n - 1] == '/' || base[n - 1] == '\\'))
                        base[--n] = '\0';
                snprintf(out, cap, "%s", base);
                SDL_free(base);
        }
#elif defined(_WIN32)
        if(GetModuleFileNameA(NULL, out, (unsigned long)cap)) {
                char* slash = strrchr(out, '/');
                char* bslash = strrchr(out, '\\');
                char* cut = slash && bslash ? (slash > bslash ? slash : bslash) : (slash ? slash : bslash);
                if(cut)
                        cut[0] = '\0';
        }
#elif defined(__APPLE__)
        {
                unsigned int n = (unsigned int)cap;
                if(_NSGetExecutablePath(out, &n) == 0) {
                        char* slash = strrchr(out, '/');
                        if(slash)
                                slash[0] = '\0';
                } else
                        out[0] = '\0';
        }
#elif defined(__linux__)
        {
                ssize_t n = readlink("/proc/self/exe", out, cap - 1);
                if(n > 0) {
                        out[n] = '\0';
                        char* slash = strrchr(out, '/');
                        if(slash)
                                slash[0] = '\0';
                } else
                        out[0] = '\0';
        }
#endif
}

static void towerdefense_find_root(void) {
        towerdefense_root[0] = '\0';
        towerdefense_maps_dir[0] = '\0';
        if(settings.towerdefense_dir[0] && file_dir_exists(settings.towerdefense_dir)) {
                snprintf(towerdefense_root, sizeof(towerdefense_root), "%s", settings.towerdefense_dir);
        } else if(file_dir_exists("C:/Ace_of_Spades/ZEROSPADES/Seriuspadesx")) {
                snprintf(towerdefense_root, sizeof(towerdefense_root), "C:/Ace_of_Spades/ZEROSPADES/Seriuspadesx");
        } else {
                snprintf(towerdefense_root, sizeof(towerdefense_root), ".");
        }
        /* Two roots to search: the picked folder first, then the folder the
           executable itself lives in. A shortcut, a launcher or an archive
           viewer can start the game from a working directory that is not the
           install folder, and the maps travel with the exe in resources/. */
        char roots[2][512];
        snprintf(roots[0], sizeof(roots[0]), "%s", towerdefense_root);
        roots[1][0] = '\0';
        td_exe_dir(roots[1], sizeof(roots[1]));
        /* Both spellings: Windows matches any case, the case-sensitive Linux
           and macOS file systems do not. A runtime install flattens
           resources/ beside the exe (TowerDefense/Maps), so the mode's own
           folders answer first on every root; the plain "Maps" - the stock
           bsresources folder every install also carries, or a stale one an
           old checkout keeps - only answers when no folder of the mode's
           own does, or shot0560.vxl heads the roster again. */
        static const char* maps_subdirs[] = {"Resources/TowerDefense/Maps", "resources/TowerDefense/Maps",
                                             "TowerDefense/Maps", "TowerDefense/maps"};
        static const char* stock_subdirs[] = {"Maps"};
        for(int pass = 0; pass < 2; pass++) {
                for(int r = 0; r < 2; r++) {
                        if(!roots[r][0])
                                continue;
                        const char* const* list = pass ? stock_subdirs : maps_subdirs;
                        const size_t listsz = pass ? 1 : sizeof(maps_subdirs) / sizeof(maps_subdirs[0]);
                        for(size_t k = 0; k < listsz; k++) {
                                char dir[600];
                                snprintf(dir, sizeof(dir), "%s/%s", roots[r], list[k]);
                                if(file_dir_exists(dir)) {
                                        snprintf(towerdefense_root, sizeof(towerdefense_root), "%s", roots[r]);
                                        snprintf(towerdefense_maps_dir, sizeof(towerdefense_maps_dir), "%s", dir);
                                        return;
                                }
                        }
                }
        }
        log_warn("Tower Defense: no Maps folder found beside the game or in %s", towerdefense_root);
}

static void towerdefense_roster_cb(const char* name, void* user) {
        int* count = user;
        if(*count >= TOWERDEFENSE_MAX_MAPS)
                return;
        char lowered[256];
        snprintf(lowered, sizeof(lowered), "%s", name);
        for(char* p = lowered; *p; p++)
                *p = (char)tolower((unsigned char)*p);
        size_t len = strlen(lowered);
        if(len < 5 || strcmp(lowered + len - 4, ".vxl"))
                return;
        if(!strcmp(lowered, "termina_fieldstd.vxl") || !strcmp(lowered, "title.vxl"))
                return;
        snprintf(towerdefense_roster_path[*count], sizeof(towerdefense_roster_path[*count]),
                 "%s/%s", towerdefense_maps_dir, name);
        towerdefense_short_name(towerdefense_roster_name[*count],
                                sizeof(towerdefense_roster_name[*count]), name);
        (*count)++;
}

static void towerdefense_scan_maps(void) {
        pthread_mutex_lock(&towerdefense_roster_lock);
        towerdefense_roster_count = 0;
        if(!towerdefense_maps_dir[0]) {
                pthread_mutex_unlock(&towerdefense_roster_lock);
                return;
        }
        file_dir_list(towerdefense_maps_dir, towerdefense_roster_cb, &towerdefense_roster_count);
        /* alphabetical, the order XRspades lists them in */
        for(int i = 1; i < towerdefense_roster_count; i++) {
                char path[256];
                char name[80];
                memcpy(path, towerdefense_roster_path[i], sizeof(path));
                memcpy(name, towerdefense_roster_name[i], sizeof(name));
                int j = i - 1;
                while(j >= 0 && strcmp(towerdefense_roster_name[j], name) > 0) {
                        memcpy(towerdefense_roster_path[j + 1], towerdefense_roster_path[j], sizeof(path));
                        memcpy(towerdefense_roster_name[j + 1], towerdefense_roster_name[j], sizeof(name));
                        j--;
                }
                memcpy(towerdefense_roster_path[j + 1], path, sizeof(path));
                memcpy(towerdefense_roster_name[j + 1], name, sizeof(name));
        }
        pthread_mutex_unlock(&towerdefense_roster_lock);
}

static void towerdefense_scan_scores(void) {
        towerdefense_score_count = 0;
        char path[300];
        if(towerdefense_root[0])
                snprintf(path, sizeof(path), "%s/towerdefense_scores.txt", towerdefense_root);
        else
                snprintf(path, sizeof(path), "towerdefense_scores.txt");
        size_t size = 0;
        unsigned char* data = file_load_sized(path, &size);
        if(!data)
                return;
        char* line = (char*)data;
        while(line && towerdefense_score_count < TOWERDEFENSE_MAX_SCORES) {
                char* end = strchr(line, '\n');
                if(end)
                        *end = '\0';
                char* hash = strchr(line, '#');
                if(hash)
                        *hash = '\0';
                char name[80] = "";
                int wave = -1;
                if(sscanf(line, "%79s %d", name, &wave) == 2 && name[0] && wave >= 0) {
                        snprintf(towerdefense_score_name[towerdefense_score_count],
                                 sizeof(towerdefense_score_name[towerdefense_score_count]), "%s", name);
                        towerdefense_score_wave[towerdefense_score_count] = wave;
                        towerdefense_score_count++;
                }
                line = end ? end + 1 : NULL;
        }
        free(data);
}

/* The best wave a map stood: the record book's key is the map's short
   name, and the built-in course keeps its waves under Termina_FieldsTD. */
static int towerdefense_best_wave(const char* map) {
        const char* key = map && map[0] ? map : "Termina_FieldsTD";
        for(int k = 0; k < towerdefense_score_count; k++)
                if(!strcmp(towerdefense_score_name[k], key))
                        return towerdefense_score_wave[k];
        return -1;
}

/* The public games list: polled in the render pass like the server list,
   parsed into the roster above. Stays empty while no endpoint is set. */
static void towerdefense_coop_poll(void) {
        if(!towerdefense_coop_request)
                return;
        switch(http_process(towerdefense_coop_request)) {
                case HTTP_STATUS_PENDING:
                        break;
                case HTTP_STATUS_COMPLETED: {
                        JSON_Value* js = json_parse_string(towerdefense_coop_request->response_data);
                        JSON_Array* games = json_value_get_array(js);
                        int entries = json_array_get_count(games);
                        towerdefense_coop_count = 0;
                        for(int k = 0; k < entries && towerdefense_coop_count < TOWERDEFENSE_MAX_COOP_GAMES; k++) {
                                JSON_Object* g = json_array_get_object(games, k);
                                const char* name = json_object_get_string(g, "name");
                                const char* code = json_object_get_string(g, "code");
                                if(!name || !code)
                                        continue;
                                snprintf(towerdefense_coop_name[towerdefense_coop_count],
                                         sizeof(towerdefense_coop_name[towerdefense_coop_count]), "%s", name);
                                snprintf(towerdefense_coop_code[towerdefense_coop_count],
                                         sizeof(towerdefense_coop_code[towerdefense_coop_count]), "%s", code);
                                towerdefense_coop_players[towerdefense_coop_count] = (int)json_object_get_number(g, "players");
                                towerdefense_coop_count++;
                        }
                        json_value_free(js);
                        http_release(towerdefense_coop_request);
                        towerdefense_coop_request = NULL;
                        break;
                }
                case HTTP_STATUS_FAILED:
                        http_release(towerdefense_coop_request);
                        towerdefense_coop_request = NULL;
                        break;
        }
}

/* The /va word's own client side: the roster of the course's maps is
   the client's own, so the embedded server's word asks this hand. The
   hand reads the roster against the map the host serves, moves the
   menu's selection to the map after it - the flag read when the mode
   starts again - and gives that map's own display name back, or NULL
   when the course has no other map beside it. Leaving and pressing
   Tower Defense plays the map the selection now names. */
static const char* towerdefense_map_advance_next(void) {
        /* The server thread asks this hand. The roster belongs to the
           menu's thread, so the answer is taken under the roster's lock
           and copied out: the caller may use the name after the lock is
           gone. Only the server thread ever asks, so one buffer serves
           them all. */
        static char next_name[80];
        const char* hosted = td_server_map_path();
        int n;
        int idx = 0;
        int i;
        pthread_mutex_lock(&towerdefense_roster_lock);
        n = towerdefense_roster_count;
        if(n <= 0) {
                pthread_mutex_unlock(&towerdefense_roster_lock);
                return NULL;
        }
        for(i = 0; i < n; ++i) {
                if(hosted[0] && !strcmp(hosted, towerdefense_roster_path[i])) {
                        idx = (i + 1) % n;
                        break;
                }
        }
        snprintf(next_name, sizeof(next_name), "%s", towerdefense_roster_name[idx]);
        towerdefense_selected = idx + 1;
        pthread_mutex_unlock(&towerdefense_roster_lock);
        return next_name;
}

static void hud_towerdefense_init() {
        window_title(NULL);
        window_mousemode(WINDOW_CURSOR_ENABLED);
        towerdefense_find_root();
        towerdefense_scan_maps();
        towerdefense_scan_scores();
        /* the server's /va word asks the roster through this hand */
        td_server_set_map_advance_hook(towerdefense_map_advance_next);
        pthread_mutex_lock(&towerdefense_roster_lock);
        if(towerdefense_selected > towerdefense_roster_count)
                towerdefense_selected = 0;
        pthread_mutex_unlock(&towerdefense_roster_lock);
        if(towerdefense_coop_url && !towerdefense_coop_request) {
                towerdefense_coop_count = 0;
                towerdefense_coop_request = http_get(towerdefense_coop_url, NULL);
        }
}

static void hud_towerdefense_render(mu_Context* ctx, float scalex, float scaley) {
        hud_common_render(ctx);

        towerdefense_coop_poll();

        mu_Rect frame = mu_rect(0, 0, settings.window_width, settings.window_height);
        if(mu_begin_window_ex(ctx, "TowerDefense", frame, MU_OPT_NOFRAME | MU_OPT_NOTITLE | MU_OPT_NORESIZE)) {
                mu_Container* cnt = mu_get_current_container(ctx);
                cnt->rect = frame;

                hud_common_sidebar(ctx, scalex * hud_ui_scale(), scaley);

                hud_entrance(ctx, 0.0F, 0.160F, 4.0F, 0.75F);
                mu_begin_panel(ctx, "Content");
                hud_entrance(ctx, 0.020F, 0.165F, 7.0F, 0.65F);

                /* microui expands a negative width from where the cell
                   sits, so a filling cell only ever comes LAST: the button
                   cells name the space they leave, {-start_w, -1}, the
                   same convention the server list's Join/Local row uses.
                   The old {-1, -start_w} let the first cell eat the whole
                   row and clipped the button outside the panel. */
                mu_layout_row(ctx, 1, (int[]) {-1}, 0);
                mu_button_ex(ctx, "Hold your ground against endless waves of zombies.", 0, MU_OPT_NOINTERACT);

                /* the maps and their records: the panel the screen is about,
                   close to half the window tall whatever the list holds */
                mu_layout_row(ctx, 1, (int[]) {-1}, settings.window_height * 0.42F);
                mu_begin_panel(ctx, "Maps");
                int start_w = ctx->text_width(ctx->style->font, "Start", 0) * 2.0F;
                mu_layout_row(ctx, 2, (int[]) {-start_w, -1}, 0);
                /* The roster is read under its lock and copied out: the
                   server thread may move the selection while the panel
                   is drawn. */
                char roster_names[TOWERDEFENSE_MAX_MAPS][80];
                int roster_count = 0;
                int roster_selected = 0;
                pthread_mutex_lock(&towerdefense_roster_lock);
                roster_count = towerdefense_roster_count;
                if(roster_count > TOWERDEFENSE_MAX_MAPS)
                        roster_count = TOWERDEFENSE_MAX_MAPS;
                for(int i = 0; i < roster_count; i++)
                        memcpy(roster_names[i], towerdefense_roster_name[i], sizeof(roster_names[0]));
                roster_selected = towerdefense_selected;
                pthread_mutex_unlock(&towerdefense_roster_lock);
                char selected_label[96];
                snprintf(selected_label, sizeof(selected_label), "Selected: %s",
                         roster_selected ? roster_names[roster_selected - 1]
                                               : "Termina Fields");
                mu_button_ex(ctx, selected_label, 0, MU_OPT_NOINTERACT);
                /* the one button that plays: it stands beside the selected
                   map and launches the embedded server for it */
                if(mu_button(ctx, "Start"))
                        towerdefense_join_pending = true;
                mu_layout_row(ctx, 1, (int[]) {-1}, 0);
                for(int i = 0; i <= roster_count; i++) {
                        const char* name = i ? roster_names[i - 1] : "Termina Fields";
                        int wave = towerdefense_best_wave(i ? roster_names[i - 1] : "");
                        char caption[160];
                        if(wave >= 0)
                                snprintf(caption, sizeof(caption), "%s   (best wave %d)", name, wave);
                        else
                                snprintf(caption, sizeof(caption), "%s   - no wave survived yet", name);
                        if(i == roster_selected) {
                                mu_Color old_button_bg = ctx->style->colors[MU_COLOR_BUTTON];
                                ctx->style->colors[MU_COLOR_BUTTON] = ctx->style->colors[MU_COLOR_BORDER];
                                mu_button_ex(ctx, caption, 0, MU_OPT_NOINTERACT);
                                ctx->style->colors[MU_COLOR_BUTTON] = old_button_bg;
                        } else if(mu_button(ctx, caption)) {
                                pthread_mutex_lock(&towerdefense_roster_lock);
                                towerdefense_selected = i;
                                pthread_mutex_unlock(&towerdefense_roster_lock);
                        }
                }
                mu_end_panel(ctx);

                /* the coop invite code: the field takes a host's own word -
                   16777343:32890 or 192.168.1.4:32890 - and the Join button
                   beside it walks there. The word a host hands its fellows
                   is its own machine's address; the veils are gone, the
                   field spends its word now */
                int code_w = ctx->text_width(ctx->style->font, "Friend code:", 0) * 2.0F;
                int join_w = ctx->text_width(ctx->style->font, "Join", 0) * 2.0F;
                mu_layout_row(ctx, 3, (int[]) {code_w, -join_w, -1}, 0);
                /* the coop invite code, stood down for the beta: the
                   field and the Join beside it wear the border's own
                   grey and answer nothing - the online coop is not
                   supported yet, and the page says so below, where
                   the games would stand */
                {
                        mu_Color old_button_bg = ctx->style->colors[MU_COLOR_BUTTON];
                        mu_Color old_base_bg = ctx->style->colors[MU_COLOR_BASE];
                        ctx->style->colors[MU_COLOR_BUTTON] = ctx->style->colors[MU_COLOR_BORDER];
                        ctx->style->colors[MU_COLOR_BASE] = ctx->style->colors[MU_COLOR_BORDER];
                        mu_button_ex(ctx, "Friend code:", 0, MU_OPT_ALIGNRIGHT | MU_OPT_NOINTERACT);
                        hud_textbox(ctx, towerdefense_friend_code, sizeof(towerdefense_friend_code), MU_OPT_NOINTERACT);
                        mu_button_ex(ctx, "Join", 0, MU_OPT_NOINTERACT);
                        ctx->style->colors[MU_COLOR_BUTTON] = old_button_bg;
                        ctx->style->colors[MU_COLOR_BASE] = old_base_bg;
                }

                /* half the space it used to fill: the maps own the screen */
                mu_layout_row(ctx, 1, (int[]) {-1}, settings.window_height * 0.14F);
                mu_begin_panel(ctx, "Public games");
                mu_layout_row(ctx, 1, (int[]) {-1}, 0);
                if(!towerdefense_coop_count) {
                        mu_button_ex(ctx, "Beta version - online co-op not yet supported", 0,
                                     MU_OPT_NOFRAME | MU_OPT_ALIGNCENTER | MU_OPT_NOINTERACT);
                }
                for(int i = 0; i < towerdefense_coop_count; i++) {
                        char caption[96];
                        snprintf(caption, sizeof(caption), "%s   [%s]   %d player%s",
                                 towerdefense_coop_name[i], towerdefense_coop_code[i],
                                 towerdefense_coop_players[i], towerdefense_coop_players[i] == 1 ? "" : "s");
                        mu_button_ex(ctx, caption, 0, MU_OPT_NOINTERACT);
                }
                mu_end_panel(ctx);

                mu_end_panel(ctx);

                mu_paint_reset(ctx);
                mu_end_window(ctx);
        }

        /* the mode's own failures never showed: the chat popup only
           draws in-game and on the server list, so the tower carries its
           own copy of the modal, sized off the font like the server
           list's reason box */
        if(window_time() - chat_popup_timer < chat_popup_duration
           && mu_begin_window_ex(ctx, "Tower Defense", mu_rect(200, 250, 300, 100),
                                                         MU_OPT_HOLDFOCUS | MU_OPT_NORESIZE | MU_OPT_NOCLOSE)) {
                mu_Container* cnt = mu_get_current_container(ctx);
                mu_bring_to_front(ctx, cnt);
                int th = ctx->text_height(ctx->style->font);
                int pad = th;
                int w = ctx->text_width(ctx->style->font, chat_popup, 0) + 4 * th;
                int max_w = settings.window_width * 92 / 100;
                if(w > max_w) w = max_w;
                int h = ctx->style->title_height + 2 * th + 2 * pad;
                cnt->rect = mu_rect((settings.window_width - w) / 2, (settings.window_height - h) / 3, w, h);
                mu_layout_row(ctx, 1, (int[]) {-1}, 0);
                mu_text(ctx, chat_popup);
                mu_end_window(ctx);
        }

        /* the join the buttons requested runs now that the frame is built */
        if(towerdefense_join_pending) {
                towerdefense_join_pending = false;
                if(towerdefense_join_host) {
                        /* The coop word: a fellow's own host, walked to
                           directly - no embedded server to start, no map to
                           pick, the field's whole word is the address. The
                           dotted form is packed into the integer the aos://
                           link speaks; the integer form rides as it is.

                           The beta stands this road down: the friend code
                           field and the Join beside it wear the border's
                           grey and answer nothing, so nothing sets the
                           flag and this branch waits for the day the beta
                           ends.  It is no accident - it is kept whole and
                           correct so that switching the road on is a
                           matter of letting the button speak, not of
                           writing the join again. */
                        char addr[64];
                        const char* code = towerdefense_friend_code;
                        unsigned a, b, c, d, port;
                        towerdefense_join_host = false;
                        if(!code[0]) {
                                log_warn("Tower Defense: no friend code to join");
                                chat_showpopup("Type the host's code first", 5.0F, rgb(255, 0, 0));
                                return;
                        }
                        if(sscanf(code, "%u.%u.%u.%u:%u", &a, &b, &c, &d, &port) == 5
                           && a < 256u && b < 256u && c < 256u && d < 256u
                           && port > 0u && port < 65536u) {
                                snprintf(addr, sizeof(addr), "aos://%u:%u",
                                         (a << 24) | (b << 16) | (c << 8) | d, port);
                        } else if(sscanf(code, "%u:%u", &a, &b) == 2 && b > 0u && b < 65536u) {
                                snprintf(addr, sizeof(addr), "aos://%u:%u", a, b);
                        } else {
                                log_warn("Tower Defense: the code does not read as an address");
                                chat_showpopup("The code does not read as an address", 5.0F, rgb(255, 0, 0));
                                return;
                        }
                        server_c(addr, "Tower Defense", 0);
                        return;
                }
                /* The mode's own ground: the embedded server hosts the picked
                   map in-process on 127.0.0.1:32890 before the join walks the
                   loopback to it - the same port the XRspades training host
                   kept, so when an external host already owns the port the
                   start call says so and the join below still finds that one.
                   Every failure says so too now: a join at a dead port used
                   to search for a few seconds and die without a word. */
                const char* td_map_path = NULL;
                /* the pick is copied out of the roster under its lock: the
                   server thread may move the selection while the menu is
                   drawn */
                static char td_picked_map[512];
                char td_default_name[512] = {0};
                int td_selected = 0;
                int td_count = 0;
                pthread_mutex_lock(&towerdefense_roster_lock);
                td_selected = towerdefense_selected;
                td_count = towerdefense_roster_count;
                if(td_count > TOWERDEFENSE_MAX_MAPS)
                        td_count = TOWERDEFENSE_MAX_MAPS;
                if(td_selected > 0 && td_selected <= td_count)
                        snprintf(td_picked_map, sizeof(td_picked_map), "%s",
                                 towerdefense_roster_path[td_selected - 1]);
                for(int i = 0; i < td_count; i++) {
                        if(!strcmp(towerdefense_roster_name[i], "Termina_FieldsTD")) {
                                snprintf(td_default_name, sizeof(td_default_name), "%s",
                                         towerdefense_roster_path[i]);
                                break;
                        }
                }
                pthread_mutex_unlock(&towerdefense_roster_lock);
                if(td_picked_map[0])
                        td_map_path = td_picked_map;
                if(!td_map_path && td_default_name[0])
                        td_map_path = td_default_name;
                if(!td_map_path && towerdefense_maps_dir[0]) {
                        static char td_default_map[512];
                        snprintf(td_default_map, sizeof(td_default_map), "%s/Termina_FieldsTD.vxl", towerdefense_maps_dir);
                        if(file_exists(td_default_map))
                                td_map_path = td_default_map;
                }
                if(!td_map_path) {
                        log_warn("Tower Defense: the map file could not be found");
                        chat_showpopup("The map could not be found on disk", 5.0F, rgb(255, 0, 0));
                        return;
                }
                if(!td_server_start(td_map_path)) {
                        log_warn("Tower Defense: the embedded server could not start for %s", td_map_path);
                        chat_showpopup("The embedded server could not start (see the log)", 5.0F, rgb(255, 0, 0));
                        return;
                }
                server_c("aos://16777343:32890", "Tower Defense", 0);
        }
}

static void hud_towerdefense_keyboard(int key, int action, int mods, int internal) {
        (void)key; (void)action; (void)mods; (void)internal;
}

static void hud_towerdefense_touch(void* finger, int action, float x, float y, float dx, float dy) {
        (void)finger; (void)action; (void)dx; (void)dy;
        window_setmouseloc(x, y);
}

struct hud hud_towerdefense = {
        hud_towerdefense_init,
        NULL,
        hud_towerdefense_render,
        hud_towerdefense_keyboard,
        NULL,
        NULL,
        NULL,
        hud_towerdefense_touch,
        NULL,
        0,
        0,
        NULL,
        /* render_2D_overlay */ NULL,
};

/*         HUD_SETTINGS START        */

static int selected_category = 0;
static char settings_search[128] = "";

/* Case-insensitive settings search. Every whitespace-separated word in the
   query must occur somewhere in the setting name, category or subcategory.
   This makes searches such as "weapon fov" useful without requiring the
   words to be adjacent. */
static int settings_search_matches(struct config_setting* setting) {
        const unsigned char* q = (const unsigned char*)settings_search;
        char haystack[256];
        snprintf(haystack, sizeof(haystack), "%s %s %s",
                 setting->name, setting->category, setting->subcategory);
        for(char* p = haystack; *p; p++)
                *p = (char)tolower((unsigned char)*p);

        while(*q) {
                while(*q && isspace(*q)) q++;
                if(!*q) break;

                char word[64];
                int n = 0;
                while(*q && !isspace(*q)) {
                        if(n < (int)sizeof(word) - 1)
                                word[n++] = (char)tolower(*q);
                        q++;
                }
                word[n] = 0;
                if(n > 0 && !strstr(haystack, word))
                        return 0;
        }
        return 1;
}

static int settings_search_active(void) {
        const unsigned char* q = (const unsigned char*)settings_search;
        while(*q && isspace(*q)) q++;
        return *q != 0;
}

static void hud_settings_init() {
        memcpy(&settings_tmp, &settings, sizeof(struct RENDER_OPTIONS));
        window_windowed_size(&settings_windowed_width, &settings_windowed_height);
        selected_category = 0;
        settings_search[0] = '\0';
}

/* Also invoked when leaving settings, so interrupted drags are not lost. */
static void hud_settings_commit(void) {
        int old_width, old_height;
        window_windowed_size(&old_width, &old_height);
        if(settings_windowed_width < 1) settings_windowed_width = 1;
        if(settings_windowed_height < 1) settings_windowed_height = 1;
        int size_changed = settings_windowed_width != old_width || settings_windowed_height != old_height;
        if(size_changed || memcmp(&settings, &settings_tmp, sizeof(struct RENDER_OPTIONS)) != 0) {
                int lighting_changed = settings.dynamic_lights != settings_tmp.dynamic_lights;
                int shadow_changed = settings.shadow_quality != settings_tmp.shadow_quality
                        || settings.shadow_intensity != settings_tmp.shadow_intensity;
                int water_mesh_changed = !!(settings.water_shader || settings.water_waves)
                        != !!(settings_tmp.water_shader || settings_tmp.water_waves);
                /* Vertex-lit terrain and baked directional shadows must be
                   regenerated; shader-lit terrain reads the percentage live. */
                int baked_sunlight_changed = settings.sunlight_intensity != settings_tmp.sunlight_intensity
                        && (!lighting_world_supported() || shadow_baked_enabled());
                int remesh = settings.textured_blocks != settings_tmp.textured_blocks
                        || settings.ambient_occlusion != settings_tmp.ambient_occlusion
                        || settings.greedy_meshing != settings_tmp.greedy_meshing
                        || settings.ao_multiplier != settings_tmp.ao_multiplier
                        || shadow_changed
                        || water_mesh_changed
                        || lighting_changed
                        || baked_sunlight_changed
                        || (settings.force_displaylist != settings_tmp.force_displaylist
                            && (settings.sunlight_intensity != 100 || settings_tmp.sunlight_intensity != 100));

                if(size_changed)
                        window_set_windowed_size(settings_windowed_width, settings_windowed_height);

                /* Enabling a storm weather mode replaces the basic emitter and
                   any other storm, so particles are never spawned twice. */
                if(settings_tmp.snow_storm && !settings.snow_storm) {
                        settings_tmp.dust_storm = 0;
                        settings_tmp.rain = 0;
                        settings_tmp.snow = 0;
                }
                if(settings_tmp.dust_storm && !settings.dust_storm) {
                        settings_tmp.snow_storm = 0;
                        settings_tmp.rain = 0;
                        settings_tmp.snow = 0;
                }
                if((settings_tmp.rain && !settings.rain) || (settings_tmp.snow && !settings.snow)) {
                        settings_tmp.snow_storm = 0;
                        settings_tmp.dust_storm = 0;
                }

                memcpy(&settings, &settings_tmp, sizeof(struct RENDER_OPTIONS));
                if(lighting_changed || shadow_changed) {
                        lighting_set_enabled(settings.dynamic_lights != 0);
                        /* set_enabled() turns the option back off when this
                           context cannot compile the lighting program. */
                        settings_tmp.dynamic_lights = settings.dynamic_lights;
                        if(lighting_world_supported())
                                texture_blocks_prepare_normal_map();
                        else
                                texture_blocks_release_normal_map();
                }
                window_fromsettings();
                sound_volume(settings.volume / 10.0F);
                config_save();
                if(remesh)
                        chunk_rebuild_all();
        }
}

static int int_slider_defaults(mu_Context* ctx, struct config_setting* setting) {
        /* Percentage settings edit the real percentage value (e.g. 125%),
           not the default-list index that used to leave a single digit on
           right-click. Dragging still snaps to the preset values. */
        if(setting->label_callback == config_label_percent) {
                float snaps[8];
                int n = setting->defaults_length;
                if(n > 8) n = 8;
                for(int i = 0; i < n; i++)
                        snaps[i] = (float)setting->defaults[i];
                float low = (float)setting->min;
                float high = (float)setting->max;
                if(!(high > low) && n > 0) {
                        low = snaps[0];
                        high = snaps[n - 1];
                }
                float tmp = (float)*(int*)setting->value;
                mu_push_id(ctx, setting, sizeof(setting));
                int res = mu_slider_snap_ex(ctx, &tmp, low, high, snaps, n, "",
                                            MU_OPT_ALIGNCENTER);
                if(res & MU_RES_CHANGE) {
                        int value = (int)round(tmp);
                        if(setting->min < setting->max) {
                                if(value < setting->min) value = setting->min;
                                if(value > setting->max) value = setting->max;
                        }
                        *(int*)setting->value = value;
                        /* Apply immediately: commit otherwise only runs on a
                           left-mouse release, so a right-click typed value
                           (or any committed slider change) would look inert. */
                        hud_settings_commit();
                }
                if(setting->label_callback && !mu_textbox_active(ctx)) {
                        char buf[64];
                        int value = *(int*)setting->value;
                        setting->label_callback(buf, sizeof(buf), value, 0);
                        mu_draw_control_text(ctx, buf, ctx->last_rect, MU_COLOR_TEXT, MU_OPT_ALIGNCENTER);
                }
                mu_pop_id(ctx);
                return res;
        }

        int k = setting->defaults_length - 1;
        while(k > 0 && setting->defaults[k] > *(int*)setting->value)
                k--;

        float tmp = k;

        mu_push_id(ctx, setting, sizeof(setting));
        int res = mu_slider_ex(ctx, &tmp, 0, setting->defaults_length - 1, 0, "", MU_OPT_ALIGNCENTER);

        if(res & MU_RES_CHANGE)
                *(int*)setting->value = setting->defaults[(int)round(tmp)];

        if(setting->label_callback && !mu_textbox_active(ctx)) {
                char buf[64];
                setting->label_callback(buf, sizeof(buf), setting->defaults[(int)round(tmp)], (int)round(tmp));
                mu_draw_control_text(ctx, buf, ctx->last_rect, MU_COLOR_TEXT, MU_OPT_ALIGNCENTER);
        }

        mu_pop_id(ctx);
        return res;
}

static int int_slider(mu_Context* ctx, int* value, int low, int high) {
        float tmp = *value;
        mu_push_id(ctx, &value, sizeof(value));
        int res = mu_slider_ex(ctx, &tmp, low, high, 0, "%.0f", MU_OPT_ALIGNCENTER);
        mu_pop_id(ctx);
        *value = round(tmp);
        return res;
}

/* Plain text entry for an integer setting (used by the percentage scale
   fields): type a number, it clamps and applies immediately. */
static int int_textbox_setting(mu_Context* ctx, struct config_setting* setting) {
        struct slot { struct config_setting* setting; char buf[16]; };
        static struct slot slots[8];
        static int used;
        struct slot* sl = NULL;
        for(int i = 0; i < used; i++)
                if(slots[i].setting == setting) { sl = &slots[i]; break; }
        if(!sl) {
                if(used >= 8) used = 0;
                sl = &slots[used++];
                sl->setting = setting;
                snprintf(sl->buf, sizeof(sl->buf), "%d", *(int*)setting->value);
        }

        int active = mu_textbox_active(ctx);
        if(!active)
                snprintf(sl->buf, sizeof(sl->buf), "%d", *(int*)setting->value);

        int res = hud_textbox(ctx, sl->buf, sizeof(sl->buf), 0);
        if(res & MU_RES_CHANGE) {
                char* end = NULL;
                long v = strtol(sl->buf, &end, 10);
                if(end != sl->buf) {
                        if(setting->max > setting->min) {
                                if(v < setting->min) v = setting->min;
                                if(v > setting->max) v = setting->max;
                        }
                        *(int*)setting->value = (int)v;
                        hud_settings_commit();
                }
        }
        if(res & MU_RES_SUBMIT) {
                snprintf(sl->buf, sizeof(sl->buf), "%d", *(int*)setting->value);
        }
        return res;
}

static int int_number(mu_Context* ctx, int* value) {
        float tmp = *value;
        mu_push_id(ctx, &value, sizeof(value));
        int res = mu_number_ex(ctx, &tmp, 1, "%.0f", MU_OPT_ALIGNCENTER);
        mu_pop_id(ctx);
        *value = max(round(tmp), 0);
        return res;
}

static struct texture* hud_settings_ui_images(int icon_id, bool* resize) {
        switch(icon_id) {
                case MU_ICON_CHECK: return &texture_ui_box_check;
                case MU_ICON_EXPANDED: return &texture_ui_expanded;
                case MU_ICON_COLLAPSED: return &texture_ui_collapsed;
                default: return NULL;
        }
}

static void render_setting_row(mu_Context* ctx, struct config_setting* a, int width) {
        mu_layout_row(ctx, 2, (int[]) {0.65F * width, -1}, 0);

        /* Hover highlight: when the mouse is over this row, draw a tinted
           band behind the entire row (spanning the panel width) so the user
           can see which setting they're about to interact with. Mirrors the
           selected-row highlight in the server list, but driven by mouse
           hover instead of selection. Peek the next layout cell to learn
           the row's Y/height, then rewind the layout cursor so the real
           row content lays out exactly where it would have. */
        {
                mu_Layout* lay = &ctx->layout_stack.items[ctx->layout_stack.idx - 1];
                mu_Layout saved = *lay;
                mu_Rect cell = mu_layout_next(ctx);
                *lay = saved; /* undo the slot the peek consumed */

                mu_Rect row_rect = mu_rect(lay->body.x, cell.y, lay->body.w, cell.h);

                if(mu_mouse_over(ctx, row_rect)) {
                        /* Dark accent tint (40% of accent color) for the fill,
                           full accent for the outline — matches the server
                           list selection style. */
                        mu_draw_surface(ctx, row_rect,
                                mu_color(hud_accent_red() * 2 / 5,
                                                 hud_accent_green() * 2 / 5,
                                                 hud_accent_blue() * 2 / 5, 255),
                                mu_color(hud_accent_red(), hud_accent_green(),
                                                 hud_accent_blue(), 255), ctx->style->corner_radius, 0);
                }
        }

        switch(a->type) {
                case CONFIG_TYPE_STRING:
                        mu_text(ctx, a->name);
                        hud_textbox(ctx, a->value, a->max + 1, 0);
                        break;
                case CONFIG_TYPE_INT:
                        if(a->max == 1 && a->min == 0) {
                                mu_text(ctx, a->name);
                                mu_checkbox(ctx, "", a->value);
                        } else if(a->numeric_input) {
                                mu_text(ctx, a->name);
                                int_textbox_setting(ctx, a);
                        } else if(a->defaults_length > 0) {
                                mu_text(ctx, a->name);
                                int_slider_defaults(ctx, a);
                        } else if(a->max == INT_MAX) {
                                mu_text(ctx, a->name);
                                int_number(ctx, a->value);
                        } else {
                                mu_text(ctx, a->name);
                                int_slider(ctx, a->value, a->min, a->max);
                        }
                        break;
                case CONFIG_TYPE_FLOAT:
                        mu_text(ctx, a->name);
                        if(a->max == INT_MAX || a->numeric_input) {
                                mu_number(ctx, a->value, 0.1F);
                                float minimum = a->numeric_input ? a->float_min : (float)a->min;
                                float maximum = a->numeric_input ? a->float_max : (float)a->max;
                                *(float*)a->value = max(minimum, min(maximum, *(float*)a->value));
                        } else {
                                mu_slider(ctx, a->value, a->min, a->max);
                        }
                        break;
        }

}

static int setting_in_category(struct config_setting* a, int cat) {
        switch(cat) {
                case 0:
                        return strcmp(a->category, "Weapon Settings") != 0
                                && strcmp(a->category, "Weather") != 0
                                && strcmp(a->category, "Spectator Mode Settings") != 0
                                && strcmp(a->category, "Graphic Settings") != 0
                                && strcmp(a->category, "HUD/UI Settings") != 0
                                && strcmp(a->category, "Chat Settings") != 0
                                && strcmp(a->category, "Recording & Replay") != 0
                                && strcmp(a->category, "Visual Effects") != 0
                                && strcmp(a->category, "Custom Crosshair") != 0;
                case 1: return strcmp(a->category, "Weapon Settings") == 0;
                case 2: return strcmp(a->category, "Weather") == 0;
                case 3: return strcmp(a->category, "Spectator Mode Settings") == 0;
                case 4: return strcmp(a->category, "Graphic Settings") == 0;
                case 5: return strcmp(a->category, "HUD/UI Settings") == 0;
                case 6: return strcmp(a->category, "Chat Settings") == 0;
                case 7: return strcmp(a->category, "Visual Effects") == 0;
                case 8: return strcmp(a->category, "Custom Crosshair") == 0;
                default: return 0;
        }
}

static mu_Rect crosshair_preview_rect;
static int crosshair_preview_visible;

static void crosshair_editor_reset(void) {
        settings_tmp.custom_crosshair_lines = 1;
        settings_tmp.custom_crosshair_color = 0;
        settings_tmp.custom_crosshair_color_r = 255;
        settings_tmp.custom_crosshair_color_g = 255;
        settings_tmp.custom_crosshair_color_b = 255;
        settings_tmp.custom_crosshair_alpha = 255;
        settings_tmp.custom_crosshair_gap = 4;
        settings_tmp.custom_crosshair_size_h = 5;
        settings_tmp.custom_crosshair_size_v = 5;
        settings_tmp.custom_crosshair_thickness = 1;
        settings_tmp.custom_crosshair_t_style = 0;
        settings_tmp.custom_crosshair_dot = 0;
        settings_tmp.custom_crosshair_dot_r = 255;
        settings_tmp.custom_crosshair_dot_g = 255;
        settings_tmp.custom_crosshair_dot_b = 255;
        settings_tmp.custom_crosshair_dot_alpha = 255;
        settings_tmp.custom_crosshair_dot_thickness = 1;
        settings_tmp.custom_crosshair_outline = 1;
        settings_tmp.custom_crosshair_outline_r = 0;
        settings_tmp.custom_crosshair_outline_g = 0;
        settings_tmp.custom_crosshair_outline_b = 0;
        settings_tmp.custom_crosshair_outline_alpha = 255;
        settings_tmp.custom_crosshair_outline_thickness = 1;
        settings_tmp.custom_crosshair_outline_rounded = 0;
        settings_tmp.custom_crosshair_dynamic = 1;
        settings_tmp.custom_crosshair_dynamic_splitdist = 7;
}

static int crosshair_rand_range(int lo, int hi) {
        if(hi <= lo)
                return lo;
        return lo + (int)(rand() % (hi - lo + 1));
}

static void crosshair_editor_randomize(void) {
        crosshair_editor_reset();
        settings_tmp.custom_crosshair_color = 0;
        settings_tmp.custom_crosshair_color_r = crosshair_rand_range(0, 255);
        settings_tmp.custom_crosshair_color_g = crosshair_rand_range(0, 255);
        settings_tmp.custom_crosshair_color_b = crosshair_rand_range(0, 255);
        settings_tmp.custom_crosshair_alpha = crosshair_rand_range(50, 255);
        settings_tmp.custom_crosshair_gap = crosshair_rand_range(1, 10);
        settings_tmp.custom_crosshair_size_h = crosshair_rand_range(1, 10);
        settings_tmp.custom_crosshair_size_v = settings_tmp.custom_crosshair_size_h;
        settings_tmp.custom_crosshair_thickness = crosshair_rand_range(1, 4);
        settings_tmp.custom_crosshair_dot = crosshair_rand_range(0, 1);
        settings_tmp.custom_crosshair_dot_r = crosshair_rand_range(0, 255);
        settings_tmp.custom_crosshair_dot_g = crosshair_rand_range(0, 255);
        settings_tmp.custom_crosshair_dot_b = crosshair_rand_range(0, 255);
        settings_tmp.custom_crosshair_dot_alpha = crosshair_rand_range(50, 255);
        settings_tmp.custom_crosshair_dot_thickness = settings_tmp.custom_crosshair_thickness;
        settings_tmp.custom_crosshair_outline = crosshair_rand_range(0, 1);
        settings_tmp.custom_crosshair_outline_r = crosshair_rand_range(0, 255);
        settings_tmp.custom_crosshair_outline_g = crosshair_rand_range(0, 255);
        settings_tmp.custom_crosshair_outline_b = crosshair_rand_range(0, 255);
        settings_tmp.custom_crosshair_outline_alpha = crosshair_rand_range(50, 255);
        settings_tmp.custom_crosshair_outline_rounded = crosshair_rand_range(0, 1);
}

static void hud_settings_render(mu_Context* ctx, float scalex, float scaley) {
        hud_common_render(ctx);

        mu_Rect frame = mu_rect(0, 0, settings.window_width, settings.window_height);

        if(mu_begin_window_ex(ctx, "Main", frame, MU_OPT_NOFRAME | MU_OPT_NOTITLE | MU_OPT_NORESIZE)) {
                mu_Container* cnt = mu_get_current_container(ctx);
                cnt->rect = frame;

                hud_common_sidebar(ctx, scalex * hud_ui_scale(), scaley);

                hud_entrance(ctx, 0.0F, 0.160F, 4.0F, 0.75F);
                mu_begin_panel(ctx, "Content");
                hud_entrance(ctx, 0.012F, 0.155F, 6.0F, 0.65F);

                /* Keep search outside the scrolling settings panel so it remains
                   visible while browsing results. A search spans every category;
                   clearing it immediately returns to the selected category. */
                int search_label_w = ctx->text_width(ctx->style->font, "Search settings:", 0)
                        + ctx->style->padding * 2;
                int clear_w = ctx->text_width(ctx->style->font, "Clear", 0)
                        + ctx->style->padding * 2;
                mu_layout_row(ctx, 3, (int[]) {search_label_w, -clear_w, -1}, 0);
                mu_label(ctx, "Search settings:");
                int filter_changed = hud_textbox(ctx, settings_search, sizeof(settings_search), 0) & MU_RES_CHANGE;
                if(mu_button(ctx, "Clear")) {
                        filter_changed |= settings_search[0] != '\0';
                        settings_search[0] = '\0';
                        ctx->focus = 0;
                }

                mu_layout_row(ctx, 2, (int[]) {hud_ui_len(150.0F), -1}, -1);

                hud_entrance(ctx, 0.024F, 0.160F, 7.0F, 0.60F);
                mu_begin_panel(ctx, "Categories");
                mu_layout_row(ctx, 1, (int[]) {-1}, 0);

                static const char* cat_names[] = {
                        "General",
                        "Weapons",
                        "Weather",
                        "Spectator",
                        "Graphics",
                        "HUD/UI",
                        "Chat",
                        "Visual Effects",
                        "Custom Crosshair",
                };
                int cat_count = sizeof(cat_names) / sizeof(cat_names[0]);

                int previous_category = selected_category;
                for(int i = 0; i < cat_count; i++) {
                        if(selected_category == i) {
                                mu_Color old_border = ctx->style->colors[MU_COLOR_BORDER];
                                mu_Color old_text = ctx->style->colors[MU_COLOR_TEXT];
                                mu_Color accent = {hud_accent_red(), hud_accent_green(), hud_accent_blue(), 255};
                                mu_Color black = {0, 0, 0, 255};
                                ctx->style->colors[MU_COLOR_BORDER] = accent;
                                ctx->style->colors[MU_COLOR_TEXT] = black;
                                mu_button_ex(ctx, cat_names[i], 0, MU_OPT_NOINTERACT);
                                ctx->style->colors[MU_COLOR_TEXT] = old_text;
                                ctx->style->colors[MU_COLOR_BORDER] = old_border;
                        } else {
                                if(mu_button(ctx, cat_names[i]))
                                        selected_category = i;
                        }
                }

                mu_end_panel(ctx);

                if(filter_changed || previous_category != selected_category) {
                        mu_reset_scroll(mu_get_container(ctx, "Settings"));
                        if(!filter_changed && !settings_search_active() && !ctx->reduced_motion) {
                                ctx->local_active = 1;
                                ctx->local_start = ctx->time;
                                ctx->local_id = 0;
                        }
                }
                hud_entrance(ctx, 0.030F, 0.160F, 4.0F, 0.75F);
                mu_begin_panel(ctx, "Settings");
                int motion_row = 0;
                hud_settings_row_motion(ctx, motion_row++, 0);

                int width = mu_get_current_container(ctx)->body.w;

                crosshair_preview_visible = 0;
                if(selected_category == 8 && !settings_search_active()) {
                        mu_layout_row(ctx, 1, (int[]) {-1}, hud_ui_len(104.0F));
                        mu_button_ex(ctx, "", 0, MU_OPT_NOINTERACT | MU_OPT_ALIGNCENTER);
                        crosshair_preview_rect = ctx->last_rect;
                        crosshair_preview_visible = 1;
                        mu_layout_row(ctx, 2, (int[]) {-1, -1}, 0);
                        if(mu_button(ctx, "Reset"))
                                crosshair_editor_reset();
                        if(mu_button(ctx, "Randomize"))
                                crosshair_editor_randomize();
                }

                /* Two-pass rendering:
                   Pass 1: render all settings with NO subcategory (directly, no dropdown)
                   Pass 2: for each unique subcategory, render one collapsible dropdown
                           containing ALL settings in that subcategory (grouped together
                           regardless of their order in the config_settings list). */

                /* Helper: check if a setting should be skipped (hidden recording settings) */
                #define SHOULD_SKIP(a) ( \
                        strcmp((a)->name, "Recording FPS") == 0 || \
                        strcmp((a)->name, "Recording bitrate (kbps)") == 0 || \
                        strcmp((a)->name, "Replay Enabled") == 0 || \
                        strcmp((a)->name, "Replay Duration (s)") == 0 || \
                        strcmp((a)->name, "Replay Save Hotkey") == 0)

                if(settings_search_active()) {
                        int matches = 0;
                        for(int k = 0; k < list_size(&config_settings); k++) {
                                struct config_setting* a = list_get(&config_settings, k);
                                if(!SHOULD_SKIP(a) && settings_search_matches(a))
                                        matches++;
                        }

                        char result_text[64];
                        if(matches == 0)
                                strcpy(result_text, "No matching settings");
                        else
                                snprintf(result_text, sizeof(result_text), "%d matching setting%s",
                                         matches, matches == 1 ? "" : "s");
                        mu_layout_row(ctx, 1, (int[]) {-1}, 0);
                        mu_button_ex(ctx, result_text, 0,
                                     MU_OPT_NOINTERACT | MU_OPT_ALIGNCENTER);

                        /* Search results are expanded directly, regardless of
                           category or subcategory, for one-tap access. */
                        for(int k = 0; k < list_size(&config_settings); k++) {
                                struct config_setting* a = list_get(&config_settings, k);
                                if(!SHOULD_SKIP(a) && settings_search_matches(a)) {
                                        hud_settings_row_motion(ctx, motion_row++, 0);
                                        render_setting_row(ctx, a, width);
                                }
                        }
                } else {
                /* Pass 1: settings with no subcategory */
                for(int k = 0; k < list_size(&config_settings); k++) {
                        struct config_setting* a = list_get(&config_settings, k);
                        if(!setting_in_category(a, selected_category) || SHOULD_SKIP(a))
                                continue;
                        if(a->subcategory[0] != 0)
                                continue; /* skip subcategorized settings — handled in pass 2 */
                        hud_settings_row_motion(ctx, motion_row++, 0);
                        render_setting_row(ctx, a, width);
                }

                /* Pass 2: for each unique subcategory, render a dropdown */
                char seen_subcats[32][32]; /* track which subcategories we've already rendered */
                int num_seen = 0;

                for(int k = 0; k < list_size(&config_settings); k++) {
                        struct config_setting* a = list_get(&config_settings, k);
                        if(!setting_in_category(a, selected_category) || SHOULD_SKIP(a))
                                continue;
                        if(a->subcategory[0] == 0)
                                continue; /* already rendered in pass 1 */

                        /* Check if we already rendered this subcategory */
                        int already_seen = 0;
                        for(int s = 0; s < num_seen; s++) {
                                if(strcmp(seen_subcats[s], a->subcategory) == 0) {
                                        already_seen = 1;
                                        break;
                                }
                        }
                        if(already_seen)
                                continue;

                        /* Record this subcategory as seen */
                        strncpy(seen_subcats[num_seen], a->subcategory, 31);
                        seen_subcats[num_seen][31] = 0;
                        num_seen++;
                        if(num_seen >= 32) break;

                        hud_settings_row_motion(ctx, motion_row++, 0);
                        /* A layout column grows with its children and doesn't
                           introduce a second scrolling container. */
                        mu_layout_row(ctx, 1, (int[]) {-1}, 0);
                        mu_layout_begin_column(ctx);
                        mu_Rect section_rect = ctx->last_rect;
                        mu_Layout* section_layout = &ctx->layout_stack.items[ctx->layout_stack.idx - 1];
                        int inset = max(2, ctx->style->padding);
                        section_layout->next_row = 2;
                        section_layout->body.x += inset;
                        section_layout->body.w = max(1, section_layout->body.w - 2 * inset);
                        mu_push_id(ctx, &selected_category, sizeof(selected_category));

                        /* Highlight the treenode header with accent color */
                        mu_Color old_border = ctx->style->colors[MU_COLOR_BORDER];
                        mu_Color old_text = ctx->style->colors[MU_COLOR_TEXT];
                        mu_Color accent = {hud_accent_red(), hud_accent_green(), hud_accent_blue(), 255};
                        mu_Color white = {255, 255, 255, 255};
                        ctx->style->colors[MU_COLOR_BORDER] = accent;
                        ctx->style->colors[MU_COLOR_TEXT] = white;

                        int expanded = mu_begin_treenode_ex(ctx, a->subcategory, MU_OPT_EXPANDED);

                        ctx->style->colors[MU_COLOR_TEXT] = old_text;
                        ctx->style->colors[MU_COLOR_BORDER] = old_border;

                        /* The treenode reports its pre-click state this frame. */
                        mu_Id section = ctx->last_id;
                        if(!expanded && !ctx->reduced_motion && ctx->mouse_pressed == MU_MOUSE_LEFT
                           && ctx->focus == section) {
                                ctx->local_active = 1;
                                ctx->local_start = ctx->time;
                                ctx->local_id = section;
                        }
                        if(expanded) {
                                /* Render all settings in this subcategory */
                                for(int j = 0; j < list_size(&config_settings); j++) {
                                        struct config_setting* b = list_get(&config_settings, j);
                                        if(!setting_in_category(b, selected_category) || SHOULD_SKIP(b))
                                                continue;
                                        if(strcmp(b->subcategory, a->subcategory) != 0)
                                                continue;
                                        hud_settings_row_motion(ctx, motion_row++, section);
                                        render_setting_row(ctx, b, section_layout->body.w);
                                }
                                mu_end_treenode(ctx);
                                /* Leave space after the final child before the
                                   following header and draw a quiet outline. */
                                int tail = max(1, (int)ceilf(8.0F * hud_ui_scale()) - ctx->style->spacing + 1);
                                section_rect.h = section_layout->next_row + tail;
                                mu_layout_row(ctx, 1, (int[]) {-1}, tail);
                                mu_layout_next(ctx);
                                mu_paint_reset(ctx);
                                accent.a = 140;
                                mu_draw_surface(ctx, section_rect, mu_color(0, 0, 0, 0),
                                                accent, ctx->style->corner_radius, 0);
                        }
                        mu_pop_id(ctx);
                        mu_layout_end_column(ctx);
                }
                } /* !settings_search_active() */

                #undef SHOULD_SKIP
                mu_paint_reset(ctx);

                mu_end_panel(ctx);

                mu_end_panel(ctx);

                mu_end_window(ctx);
        }

        /* Commit once on release; the working copy remains visible while dragging. */
        static int settings_was_mouse_down = 0;
        int settings_is_mouse_down = !!(ctx->mouse_down & MU_MOUSE_LEFT);
        if(settings_was_mouse_down && !settings_is_mouse_down)
                hud_settings_commit();
        settings_was_mouse_down = settings_is_mouse_down;
}

static void hud_settings_overlay(float scalex, float scaley) {
        (void)scalex;
        (void)scaley;
        if(!crosshair_preview_visible || selected_category != 8)
                return;
        float cx = (float)crosshair_preview_rect.x + (float)crosshair_preview_rect.w * 0.5F;
        float cy = (float)crosshair_preview_rect.y + (float)crosshair_preview_rect.h * 0.5F;
        hud_custom_crosshair_draw(&settings_tmp, cx, cy, 0.0F);
}

static void hud_settings_keyboard(int key, int action, int mods, int internal) {
        if(action == WINDOW_PRESS && show_exit && key == WINDOW_KEY_ESCAPE) {
                hud_change(&hud_ingame);
                show_exit = 0;
                window_mousemode(WINDOW_CURSOR_DISABLED);
        }
}

static void hud_settings_touch(void* finger, int action, float x, float y, float dx, float dy) {
        (void)finger;
        window_setmouseloc(x, y);
        if(action == TOUCH_MOVE && hud_settings.ctx)
                mu_input_scroll_direct(hud_settings.ctx, 0, -dy);
}

struct hud hud_settings = {
        hud_settings_init,
        NULL,
        hud_settings_render,
        hud_settings_keyboard,
        NULL,
        NULL,
        NULL,
        hud_settings_touch,
        hud_settings_ui_images,
        0,
        0,
        NULL,
        /* render_2D_overlay */ hud_settings_overlay,
};


/*         HUD_SKINS START        */

static int skins_selected_category = 0;
static int skins_selected_entry[SKIN_CATEGORIES] = {0, 0, 0, 0, 0, 0, 0, 0};
/* Deferred 3D previews.
   hud_skins_render() only *builds* microui's command list - main.c replays it
   afterwards - so the models can no longer be drawn at the end of that function:
   they would be painted first and then covered by the panels' translucent tints
   (MU_COLOR_PANELBG is alpha 192 and is drawn twice here, once for the Content
   panel and once for the Skins panel, which left only ~6% of the model colour -
   the "models look dim / are behind the background" bug). The cells are
   collected below and drawn by hud_skins_render_overlay(), which main.c runs
   after the last microui command. */
static mu_Rect skins_preview_area[256];
static int skins_preview_cat[256];
static int skins_preview_ent[256];
/* Per-preview scissor box in microui coordinates (origin top-left, y down): the
   cell minus its name strip, intersected with the panel's clip rect. Required
   now that the models are on top of the UI - microui clips its own rects to the
   panel body, so a cell scrolled out of view draws no button/label at all, and
   an unclipped model would paint over the sidebar, the category list or the
   neighbouring cells (and over its own name label). */
static mu_Rect skins_preview_clip[256];
static int skins_preview_cell_count = 0;

/* microui keeps intersect_rects() private, so the overlay needs its own copy.
   Empty intersections collapse to a zero-sized rect at the top-left corner,
   which the overlay skips. */
static mu_Rect hud_skins_intersect_rect(mu_Rect a, mu_Rect b) {
        int x1 = max(a.x, b.x);
        int y1 = max(a.y, b.y);
        int x2 = min(a.x + a.w, b.x + b.w);
        int y2 = min(a.y + a.h, b.y + b.h);
        if(x2 < x1)
                x2 = x1;
        if(y2 < y1)
                y2 = y1;
        return mu_rect(x1, y1, x2 - x1, y2 - y1);
}

static void mu_draw_control_frame_inner(mu_Context* ctx, mu_Rect rect, mu_Color color) {
        mu_draw_rect(ctx, rect, color);
}

static void hud_skins_init() {
        skins_selected_category = 0;
        /* hud_change() runs init() for the hud being switched TO, and a nav
           button can trigger that from inside another hud's render_2D - i.e.
           after this frame's overlay data was already collected. Drop it so the
           overlay can never draw cells belonging to a previous visit. */
        skins_preview_cell_count = 0;
        skins_selected_entry[0] = settings.skin_spade;
        skins_selected_entry[1] = settings.skin_grenade;
        skins_selected_entry[2] = settings.skin_rifle;
        skins_selected_entry[3] = settings.skin_smg;
        skins_selected_entry[4] = settings.skin_shotgun;
        skins_selected_entry[6] = settings.skin_intel;
        skins_selected_entry[7] = settings.skin_tent;
        skins_scan();
}

static void hud_skins_render(mu_Context* ctx, float scalex, float scaley) {
        hud_common_render(ctx);

        /* Collected fresh every frame; the overlay pass runs after this function
           returns, so it must never see leftovers from an earlier frame (window
           failed to open, category without entries, ...). */
        skins_preview_cell_count = 0;

        mu_Rect frame = mu_rect(0, 0, settings.window_width, settings.window_height);

        if(mu_begin_window_ex(ctx, "Main", frame, MU_OPT_NOFRAME | MU_OPT_NOTITLE | MU_OPT_NORESIZE)) {
                mu_Container* cnt = mu_get_current_container(ctx);
                cnt->rect = frame;

                hud_common_sidebar(ctx, scalex * hud_ui_scale(), scaley);

                hud_entrance(ctx, 0.0F, 0.160F, 4.0F, 0.75F);
                mu_begin_panel(ctx, "Content");
                hud_entrance(ctx, 0.020F, 0.165F, 7.0F, 0.65F);

                mu_layout_row(ctx, 2, (int[]) {hud_ui_len(150.0F), -1}, -1);

                mu_begin_panel(ctx, "Categories");
                mu_layout_row(ctx, 1, (int[]) {-1}, 0);

                for(int i = 0; i < SKIN_CATEGORIES; i++) {
                        if(i == SKIN_PLAYER) continue;
                        mu_Color old_border = ctx->style->colors[MU_COLOR_BORDER];
                        mu_Color old_text = ctx->style->colors[MU_COLOR_TEXT];
                        mu_Color accent = {hud_accent_red(), hud_accent_green(), hud_accent_blue(), 255};
                        ctx->style->colors[MU_COLOR_BORDER] = accent;
                        if(skins_selected_category == i) {
                                ctx->style->colors[MU_COLOR_TEXT] = (mu_Color){0, 0, 0, 255};
                                mu_button_ex(ctx, skin_categories[i].label, 0, MU_OPT_NOINTERACT);
                        } else {
                                ctx->style->colors[MU_COLOR_TEXT] = (mu_Color){255, 255, 255, 255};
                                if(mu_button(ctx, skin_categories[i].label))
                                        skins_selected_category = i;
                        }
                        ctx->style->colors[MU_COLOR_TEXT] = old_text;
                        ctx->style->colors[MU_COLOR_BORDER] = old_border;
                }

                mu_end_panel(ctx);

                /* Preview models are drawn in a separate pass with their own scissors. */
                mu_paint_reset(ctx);
                mu_begin_panel_ex(ctx, "Skins", MU_OPT_NOHSCROLL);
                struct skin_category* cat = &skin_categories[skins_selected_category];

                if(cat->count > 0) {
                        int selected = skins_selected_entry[skins_selected_category];
                        if(skins_weapon_category(skins_selected_category) && selected >= 0 && selected < cat->count) {
                                char flip_label[128];
                                snprintf(flip_label, sizeof(flip_label), "Flip selected weapon: %s",
                                         skins_flip_get(skins_selected_category, selected) ? "On" : "Off");
                                mu_layout_row(ctx, 1, (int[]) {-1}, 0);
                                if(mu_button(ctx, flip_label))
                                        skins_flip_toggle(skins_selected_category, selected);
                        }
                        int cell_w = hud_ui_len(140.0F * scalex);
                        int cell_h = hud_ui_len(160.0F * scaley);
                        int panel_w = mu_get_current_container(ctx)->body.w - ctx->style->padding * 2;
                        if(panel_w < 1) panel_w = 1;
                        int cols = panel_w / cell_w;
                        if(cols < 1) cols = 1;

                        if(cols > MU_SKINS_PREVIEW_COLS_MAX)
                                cols = MU_SKINS_PREVIEW_COLS_MAX;
                        int widths[MU_SKINS_PREVIEW_COLS_MAX];
                        for(int c = 0; c < cols; c++)
                                widths[c] = panel_w / cols;

                        int font_h = ctx->text_height(ctx->style->font);

                        mu_layout_row(ctx, cols, widths, cell_h);

                        for(int i = 0; i < cat->count; i++) {
                                if(skins_preview_cell_count >= 256)
                                        break;

                                mu_push_id(ctx, &i, sizeof(i));

                                mu_layout_begin_column(ctx);

                                mu_layout_row(ctx, 1, (int[]) {-1}, cell_h);

                                int is_selected = (skins_selected_entry[skins_selected_category] == i);

                                mu_Color old_button = ctx->style->colors[MU_COLOR_BUTTON];
                                mu_Color old_border = ctx->style->colors[MU_COLOR_BORDER];
                                mu_Color old_text = ctx->style->colors[MU_COLOR_TEXT];

                                if(is_selected) {
                                        ctx->style->colors[MU_COLOR_BORDER] = (mu_Color){255, 255, 0, 255};
                                        ctx->style->colors[MU_COLOR_BUTTON] = (mu_Color){0, 0, 0, 60};
                                } else {
                                        ctx->style->colors[MU_COLOR_BORDER] = (mu_Color){hud_accent_red(), hud_accent_green(), hud_accent_blue(), 255};
                                        ctx->style->colors[MU_COLOR_BUTTON] = (mu_Color){0, 0, 0, 30};
                                }

                                if(mu_button_ex(ctx, "", 0, MU_OPT_ALIGNCENTER)) {
                                        if(skins_apply(skins_selected_category, i, 1) == 0) {
                                                skins_selected_entry[skins_selected_category] = i;
                                                switch(skins_selected_category) {
                                                        case SKIN_SPADE: settings.skin_spade = i; break;
                                                        case SKIN_GRENADE: settings.skin_grenade = i; break;
                                                        case SKIN_RIFLE: settings.skin_rifle = i; break;
                                                        case SKIN_SMG: settings.skin_smg = i; break;
                                                        case SKIN_SHOTGUN: settings.skin_shotgun = i; break;
                                                        case SKIN_INTEL: settings.skin_intel = i; break;
                                                        case SKIN_TENT: settings.skin_tent = i; break;
                                                }
                                                config_save();
                                        }
                                }

                                ctx->style->colors[MU_COLOR_BUTTON] = old_button;
                                ctx->style->colors[MU_COLOR_BORDER] = old_border;

                                mu_Rect r = ctx->last_rect;

                                if(r.w > 0 && r.h > 0) {
                                        int name_overlay_h = font_h + ctx->style->padding * 2;
                                        mu_Rect name_rect = {r.x, r.y + r.h - name_overlay_h, r.w, name_overlay_h};
                                        mu_draw_rect(ctx, name_rect, (mu_Color){0, 0, 0, 140});
                                        ctx->style->colors[MU_COLOR_TEXT] = (mu_Color){255, 255, 255, 255};
                                        mu_draw_control_text(ctx, cat->entries[i].name, name_rect, MU_COLOR_TEXT, MU_OPT_ALIGNCENTER);
                                        ctx->style->colors[MU_COLOR_TEXT] = old_text;

                                        /* Frame against the full thumbnail, not its scrolled intersection. */
                                        int model_area_h = max(0, r.h - name_overlay_h);
                                        skins_preview_area[skins_preview_cell_count] = mu_rect(r.x, r.y, r.w, model_area_h);
                                        skins_preview_cat[skins_preview_cell_count] = skins_selected_category;
                                        skins_preview_ent[skins_preview_cell_count] = i;
                                        /* mu_get_clip_rect() is the Skins panel body (already
                                           shrunk for the scrollbar and intersected with the parent
                                           clips), so cells that scrolled out of the panel collapse
                                           to an empty rect and are skipped by the overlay. */
                                        skins_preview_clip[skins_preview_cell_count] = hud_skins_intersect_rect(
                                                mu_rect(r.x, r.y, r.w, model_area_h), mu_get_clip_rect(ctx));
                                        skins_preview_cell_count++;
                                }

                                mu_layout_end_column(ctx);

                                mu_pop_id(ctx);
                        }
                } else {
                        mu_layout_row(ctx, 1, (int[]) {-1}, 0);
                        mu_text(ctx, "No skins found for this weapon");
                }

                mu_end_panel(ctx);

                mu_end_panel(ctx);

                mu_end_window(ctx);
        }
}

/* Called by main.c AFTER microui's command list built above has been replayed,
   i.e. once the menu is actually on screen - so the previews composite ON TOP of
   it instead of underneath (see struct hud::render_2D_overlay). This is the fix
   for the models looking dim: they used to be drawn at the end of
   hud_skins_render(), before the UI, which blended the Content + Skins panel
   tints (MU_COLOR_PANELBG, alpha 192, twice), the cell button fill and the black
   name strip over every model. */
static void hud_skins_render_overlay(float scalex, float scaley) {
        /* Only the horizontal scale feeds the preview size, exactly as before. */
        (void)scaley;

        /* Consume the list: hud_change() can switch away from this hud in the same
           frame (nav clicks are handled while the UI is being built), and the next
           hud_skins_render() rebuilds it from scratch anyway. */
        int count = skins_preview_cell_count;
        skins_preview_cell_count = 0;

        if(count <= 0)
                return;

        /* Preview models are opaque, so blending MUST stay off
           here or the models would come out invisible. main.c disables it after
           the command list, but state it again so this pass never depends on what
           the UI replay happened to leave behind. Same for the current colour:
           the last UI command may have left a dark text colour bound. */
        glDisable(GL_BLEND);
        glColor4f(1.0F, 1.0F, 1.0F, 1.0F);

        /* Deterministic preview lighting. GL_LIGHT0's ambient/diffuse are whatever
           kv6_calclight() last computed for a world position (0.5 * the sunlight
           there), so opening this menu straight from a dark cave rendered the
           previews almost black, while a fresh main-menu visit fell back to the GL
           defaults - the same skin looked different depending on where you had last
           been standing. (-1,-1,-1) is the "full sun, no map position" form the
           engine already uses for the first-person weapon in main.c; it skips
           map_sunblock() entirely, so it is safe with no map loaded. Nothing to
           restore: every world model draw calls kv6_calclight() again first. The
           fixed-function and strict Core model paths consume this value; the ES 2.0
           fallback keeps its existing shader lighting behavior. */
        kv6_calclight(-1, -1, -1);

        glEnable(GL_SCISSOR_TEST);

        for(int k = 0; k < count; k++) {
                mu_Rect c = skins_preview_clip[k];

                /* Empty when the cell scrolled out of the Skins panel: microui
                   clips its own rects to the panel body, so such a cell draws no
                   button, no border and no name - its model must not draw either. */
                if(c.w <= 0 || c.h <= 0)
                        continue;

                /* microui's y grows downwards, GL's scissor y upwards - the same
                   conversion main.c applies to MU_COMMAND_CLIP. */
                glScissor(c.x, settings.window_height - (c.y + c.h), c.w, c.h);

                mu_Rect area = skins_preview_area[k];
                /* An enlarged Skins grid must enlarge the models in it too, or
                   they stay small in the middle of a doubled cell. */
                skins_render_preview(skins_preview_cat[k], skins_preview_ent[k],
                        area.x + area.w * 0.5F, settings.window_height - (area.y + area.h * 0.5F),
                        100.0F * scalex * hud_ui_scale(), area.w, area.h);
        }

        glDisable(GL_SCISSOR_TEST);
}

static void hud_skins_keyboard(int key, int action, int mods, int internal) {
        if(action == WINDOW_PRESS && show_exit && key == WINDOW_KEY_ESCAPE) {
                hud_change(&hud_ingame);
                show_exit = 0;
                window_mousemode(WINDOW_CURSOR_DISABLED);
        }
}

static void hud_skins_touch(void* finger, int action, float x, float y, float dx, float dy) {
        window_setmouseloc(x, y);
}

static struct texture* hud_skins_ui_images(int icon_id, bool* resize) {
        switch(icon_id) {
                case MU_ICON_CHECK: return &texture_ui_box_check;
                case MU_ICON_EXPANDED: return &texture_ui_expanded;
                case MU_ICON_COLLAPSED: return &texture_ui_collapsed;
                default: return NULL;
        }
}

struct hud hud_skins = {
        hud_skins_init,
        NULL,
        hud_skins_render,
        hud_skins_keyboard,
        NULL,
        NULL,
        NULL,
        hud_skins_touch,
        hud_skins_ui_images,
        0,
        0,
        NULL,
        /* render_2D_overlay - last member of struct hud: draws the spinning skin
           previews on top of the finished menu. */
        hud_skins_render_overlay,
};


/*         HUD_CONTROLS START        */

static struct config_key_pair* hud_controls_edit;
static int macro_edit_index = -1;
/* The macro text is typed into a text box. The edit is remembered here
   and written to the config file when the menu is left, so the file is
   not rewritten on every keystroke. */
static bool hud_macros_dirty = false;

static void hud_macros_commit(void) {
        if(!hud_macros_dirty)
                return;
        hud_macros_dirty = false;
        config_save();
}

static void hud_controls_init() {
        hud_controls_edit = NULL;
}

int demo_list_files(char*** out);
static char** demo_files = NULL;
static int    demo_file_count = 0;

static int demo_delete_index = -1;
static int demo_rename_index = -1;
static char demo_rename_buf[256];

static void hud_demolist_init(void) {
        if(!hud_demolist.ctx) hud_demolist.ctx = malloc(sizeof(mu_Context));
        /* NOTE: this used to also do `hud_skins.ctx = malloc(...)` - a copy-paste of
           the line above, which leaked a context on every visit to this menu (and on
           every "Refresh" click) and swapped hud_skins' live, mu_init()'ed context
           for a fresh uninitialised one. hud_skins.ctx is allocated once in
           hud_init() and must not be touched from here. */
        if(demo_files) { for(int i = 0; i < demo_file_count; i++) free(demo_files[i]); free(demo_files); demo_files = NULL; }
        demo_file_count = demo_list_files(&demo_files);
        if(demo_file_count > 0 && !demo_files) {
                /* demo_list_files reported entries but allocation failed;
                   treat as empty rather than dereferencing NULL below. */
                demo_file_count = 0;
        }
}

static void hud_demolist_render(mu_Context* ctx, float scalex, float scaley) {
        hud_common_render(ctx);
        mu_Rect frame = mu_rect(0, 0, settings.window_width, settings.window_height);
        if(mu_begin_window_ex(ctx, "Demos", frame, MU_OPT_NOFRAME|MU_OPT_NOTITLE|MU_OPT_NORESIZE)) {
                mu_Container* cnt = mu_get_current_container(ctx);
                cnt->rect = frame;
                hud_common_sidebar(ctx, scalex * hud_ui_scale(), scaley);
                hud_entrance(ctx, 0.0F, 0.160F, 4.0F, 0.75F);
                mu_begin_panel(ctx, "Content");
                hud_entrance(ctx, 0.020F, 0.165F, 7.0F, 0.65F);
                int rb = ctx->text_width(ctx->style->font, "Refresh", 0) * 1.6F;
                mu_layout_row(ctx, 2, (int[]) {-rb, -1}, 0);
                char count_str[64];
                snprintf(count_str, sizeof(count_str), demo_file_count ? "%d demo%s" : "No .demo files found in demos/",
                        demo_file_count, demo_file_count == 1 ? "" : "s");
                mu_button_ex(ctx, count_str, 0, MU_OPT_NOINTERACT);
                if(mu_button_ex(ctx, "Refresh", 17, MU_OPT_ALIGNRIGHT)) hud_demolist_init();
                mu_layout_row(ctx, 1, (int[]) {-1}, -1);
                mu_begin_panel(ctx, "DemoFiles");
                for(int i = 0; i < demo_file_count; i++) {
                        const char* slash = strrchr(demo_files[i], '/');
                        const char* name = slash ? slash+1 : demo_files[i];
                        mu_push_id(ctx, &i, sizeof(i));
                        int bw = ctx->text_width(ctx->style->font, "Delete", 0) * 1.6F;
                        int sp = ctx->style->spacing;
#ifdef __ANDROID__
                        /* Share exports the demo through the system share sheet,
                           the only way off the app's sandboxed storage on Android. */
                        mu_layout_row(ctx, 4, (int[]) {-(bw * 3 + sp * 4 + 1), bw, bw, bw}, 0);
#else
                        mu_layout_row(ctx, 3, (int[]) {-(bw * 2 + sp * 3 + 1), bw, bw}, 0);
#endif
                        if(mu_button_ex(ctx, name, 0, MU_OPT_NOFRAME)) {
                                if(demo_playback_open(demo_files[i])) {
                                        /* Initialize game state for demo playback */
                                        camera_mode = CAMERAMODE_SPECTATOR;
                                        cameracontroller_reset_spectator_velocity();
                                        /* Process initial packets to load map and set up world state */
                                        network_update();
                                        hud_change(&hud_ingame);
                                }
                        }
#ifdef __ANDROID__
                        if(mu_button_ex(ctx, "Share", 0, MU_OPT_NOFRAME)) {
                                window_share_file(demo_files[i]);
                        }
#endif
                        if(mu_button_ex(ctx, "Delete", 0, MU_OPT_NOFRAME)) {
                                demo_delete_index = i;
                        }
                        if(mu_button_ex(ctx, "Rename", 0, MU_OPT_NOFRAME)) {
                                demo_rename_index = i;
                                const char* slash2 = strrchr(demo_files[i], '/');
                                const char* base = slash2 ? slash2+1 : demo_files[i];
                                strncpy(demo_rename_buf, base, sizeof(demo_rename_buf) - 1);
                                demo_rename_buf[sizeof(demo_rename_buf) - 1] = 0;
                        }
                        mu_pop_id(ctx);
                }
                if(!demo_file_count) {
                        mu_layout_row(ctx, 1, (int[]) {-1}, 0);
                        mu_button_ex(ctx, "Use auto-record in Settings, or drop .demo files into demos/",
                                0, MU_OPT_NOFRAME|MU_OPT_ALIGNCENTER|MU_OPT_NOINTERACT);
                }
                mu_end_panel(ctx);
                mu_end_panel(ctx);
                mu_paint_reset(ctx);
                mu_end_window(ctx);
        }

        /* --- Delete confirm dialog --- */
        if(demo_delete_index >= 0 && demo_delete_index < demo_file_count) {
                int dlg_w = hud_ui_len(320.0F);
                int dlg_h = hud_ui_len(130.0F);
                if(mu_begin_window_ex(ctx, "Confirm Delete", mu_rect(0, 0, dlg_w, dlg_h),
                         MU_OPT_HOLDFOCUS | MU_OPT_NORESIZE | MU_OPT_NOCLOSE)) {
                        mu_Container* cnt = mu_get_current_container(ctx);
                        mu_bring_to_front(ctx, cnt);
                        /* Centred and clamped like the other modals. */
                        int dlg_y = (settings.window_height - dlg_h) / 2;
                        if(dlg_y < 0) dlg_y = 0;
                        cnt->rect = mu_rect((settings.window_width - dlg_w) / 2, dlg_y, dlg_w, dlg_h);
                        mu_layout_row(ctx, 1, (int[]) {-1}, -ctx->text_height(ctx->style->font) * 1.5F);
                        mu_text(ctx, "Are you sure you want to delete this demo?");
                        int bw = ctx->text_width(ctx->style->font, "Yes", 0) * 1.6F;
                        mu_layout_row(ctx, 2, (int[]) {-bw, -1}, 0);
                        if(mu_button(ctx, "Yes")) {
                                if(remove(demo_files[demo_delete_index]) != 0)
                                        log_warn("Could not delete the demo %s", demo_files[demo_delete_index]);
                                demo_delete_index = -1;
                                hud_demolist_init();
                        }
                        if(mu_button(ctx, "No")) {
                                demo_delete_index = -1;
                        }
                        mu_end_window(ctx);
                }
        }

        /* --- Rename dialog --- */
        if(demo_rename_index >= 0 && demo_rename_index < demo_file_count) {
                int dlg_w = hud_ui_len(400.0F);
                int dlg_h = hud_ui_len(130.0F);
                if(mu_begin_window_ex(ctx, "Rename Demo", mu_rect(0, 0, dlg_w, dlg_h),
                         MU_OPT_HOLDFOCUS | MU_OPT_NORESIZE | MU_OPT_NOCLOSE)) {
                        mu_Container* cnt = mu_get_current_container(ctx);
                        mu_bring_to_front(ctx, cnt);
                        /* Centred and clamped like the other modals. */
                        int dlg_y = (settings.window_height - dlg_h) / 2;
                        if(dlg_y < 0) dlg_y = 0;
                        cnt->rect = mu_rect((settings.window_width - dlg_w) / 2, dlg_y, dlg_w, dlg_h);
                        mu_layout_row(ctx, 1, (int[]) {-1}, -ctx->text_height(ctx->style->font) * 1.5F);
                        mu_text(ctx, "Enter new name for the demo file:");
                        mu_layout_row(ctx, 1, (int[]) {-1}, 0);
                        int res = hud_textbox(ctx, demo_rename_buf, sizeof(demo_rename_buf), 0);
                        int bw = ctx->text_width(ctx->style->font, "Rename", 0) * 1.6F;
                        mu_layout_row(ctx, 2, (int[]) {-bw, -1}, 0);
                        if(mu_button(ctx, "Rename") || (res & MU_RES_SUBMIT)) {
                                const char* slash = strrchr(demo_files[demo_rename_index], '/');
                                char new_path[512];
                                new_path[0] = 0;
                                bool path_ok = true;
                                if(slash) {
                                        size_t dir_len = (size_t)(slash - demo_files[demo_rename_index]);
                                        if(dir_len >= sizeof(new_path) - 2) {
                                                log_warn("The demo's path is too long to rename");
                                                path_ok = false;
                                        } else {
                                                memcpy(new_path, demo_files[demo_rename_index], dir_len);
                                                new_path[dir_len] = '/';
                                                new_path[dir_len + 1] = 0;
                                        }
                                }
                                /* The new name is a name, not a path: a name
                                   with a separator or a parent reference would
                                   move the file out of the demos folder. */
                                bool bad_name = !demo_rename_buf[0]
                                        || strchr(demo_rename_buf, '/') != NULL
                                        || strchr(demo_rename_buf, '\\') != NULL
                                        || !strcmp(demo_rename_buf, ".")
                                        || !strcmp(demo_rename_buf, "..");
                                char* ext = strrchr(demo_rename_buf, '.');
                                if(!bad_name && (!ext || strcmp(ext, ".demo") != 0)) {
                                        size_t room = sizeof(demo_rename_buf) - strlen(demo_rename_buf) - 1;
                                        if(room >= strlen(".demo"))
                                                strncat(demo_rename_buf, ".demo", room);
                                }
                                if(!path_ok) {
                                        /* the path was already refused */
                                } else if(bad_name) {
                                        log_warn("That is not a usable demo name");
                                } else if(strlen(new_path) + strlen(demo_rename_buf) >= sizeof(new_path)) {
                                        log_warn("The new name is too long");
                                } else {
                                        strncat(new_path, demo_rename_buf, sizeof(new_path) - strlen(new_path) - 1);
                                        if(rename(demo_files[demo_rename_index], new_path) != 0)
                                                log_warn("Could not rename the demo to %s", new_path);
                                }
                                demo_rename_index = -1;
                                hud_demolist_init();
                        }
                        if(mu_button(ctx, "Cancel")) {
                                demo_rename_index = -1;
                        }
                        mu_end_window(ctx);
                }
        }
}
static void hud_demolist_keyboard(int key, int action, int mods, int internal) {
        (void)key; (void)action; (void)mods; (void)internal;
}
static void hud_demolist_touch(void* finger, int action, float x, float y, float dx, float dy) {
        (void)finger; (void)action; (void)dx; (void)dy;
        window_setmouseloc(x, y);
}
struct hud hud_demolist = { hud_demolist_init, NULL, hud_demolist_render, hud_demolist_keyboard,
        NULL, NULL, NULL, hud_demolist_touch, NULL, 0, 0, NULL,
        /* render_2D_overlay */ NULL,
};

static void hud_controls_render(mu_Context* ctx, float scalex, float scaley) {
        hud_common_render(ctx);

        mu_Rect frame = mu_rect(0, 0, settings.window_width, settings.window_height);

        if(mu_begin_window_ex(ctx, "Main", frame, MU_OPT_NOFRAME | MU_OPT_NOTITLE | MU_OPT_NORESIZE)) {
                mu_Container* cnt = mu_get_current_container(ctx);
                cnt->rect = frame;

                hud_common_sidebar(ctx, scalex * hud_ui_scale(), scaley);

                hud_entrance(ctx, 0.0F, 0.160F, 4.0F, 0.75F);
                mu_begin_panel(ctx, "ControlsContent");
                hud_entrance(ctx, 0.020F, 0.165F, 7.0F, 0.65F);

                mu_layout_row(ctx, 1, (int[]) {-1}, -1);

                mu_begin_panel(ctx, "Content");

                char* category = NULL;
                int open = 0;
                for(int k = 0; k < list_size(&config_keys); k++) {
                        struct config_key_pair* a = list_get(&config_keys, k);

                        if(*a->display) {
                                if(!category || strcmp(category, a->category)) {
                                        category = a->category;

                                        open = mu_header_ex(ctx, a->category, MU_OPT_EXPANDED);
                                }

                                if(open) {
                                        int width = mu_get_current_container(ctx)->body.w;
                                        if(a->def != a->original) {
                                                mu_layout_row(ctx, 4,
                                                                          (int[]) {0.65F * width, ctx->text_width(ctx->style->font, "Reset", 0) * 1.5F,
                                                                                           -0.05F * width, -1},
                                                                          0);
                                        } else {
                                                mu_layout_row(ctx, 3, (int[]) {0.65F * width, -0.05F * width, -1}, 0);
                                        }

                                        mu_push_id(ctx, a->display, sizeof(a->display));
                                        mu_text(ctx, a->display);

                                        if(a->def != a->original && mu_button(ctx, "Reset")) {
                                                a->def = a->original;
                                                config_save();
                                        }

                                        char name[32];
                                        window_keyname(a->def, name, sizeof(name));

                                        if(hud_controls_edit == a)
                                                mu_text_color(ctx, 255, 0, 0);
                                        if(mu_button(ctx, name))
                                                hud_controls_edit = (hud_controls_edit == a) ? NULL : a;
                                        mu_text_color_default(ctx);
                                        mu_pop_id(ctx);

                                        mu_push_id(ctx, a->name, sizeof(a->name));
                                        int pw = ctx->text_width(ctx->style->font, a->name, 0) + ctx->style->padding * 4;
                                        int ph = ctx->style->size.y + ctx->style->padding * 4 + ctx->style->title_height;
                                        if(mu_begin_window_ex(ctx, "Help",
                                                                                  mu_rect((settings.window_width - pw) / 2,
                                                                                                  (settings.window_height - ph) / 2, pw, ph),
                                                                                  MU_OPT_AUTOSIZE | MU_OPT_NORESIZE | MU_OPT_NOSCROLL | MU_OPT_POPUP | MU_OPT_CLOSED)) {
                                mu_layout_row(ctx, 1, (int[]) {-1}, 0);
                                                mu_text(ctx, a->name);
                                                mu_end_window(ctx);
                                        }
                                        if(mu_button(ctx, "?")) {
                                                mu_open_popup(ctx, "Help");
                                                mu_Container* cnt = mu_get_container(ctx, "Help");
                                                if(cnt)
                                                        cnt->rect = mu_rect((settings.window_width - pw) / 2,
                                                                                                (settings.window_height - ph) / 2, pw, ph);
                                        }
                                        mu_pop_id(ctx);
                                }
                        }
                }

                mu_end_panel(ctx);

                mu_end_panel(ctx);

                mu_paint_reset(ctx);
                mu_end_window(ctx);
        }
}

static void hud_controls_touch(void* finger, int action, float x, float y, float dx, float dy) {
        window_setmouseloc(x, y);
}

static void hud_controls_keyboard(int key, int action, int mods, int internal) {
        if(hud_controls_edit) {
                hud_controls_edit->def = internal;
                hud_controls_edit = NULL;
                config_save();
        }

        if(action == WINDOW_PRESS && show_exit && key == WINDOW_KEY_ESCAPE) {
                hud_change(&hud_ingame);
                show_exit = 0;
                window_mousemode(WINDOW_CURSOR_DISABLED);
        }
}

struct hud hud_controls = {
        hud_controls_init,
        NULL,
        hud_controls_render,
        hud_controls_keyboard,
        NULL,
        NULL,
        NULL,
        hud_controls_touch,
        hud_settings_ui_images,
        0,
        0,
        NULL,
        /* render_2D_overlay */ NULL,
};

/*         HUD_MACROS START        */

static void hud_macros_init(void) {
        macro_edit_index = -1;
}

static void hud_macros_touch(void* finger, int action, float x, float y, float dx, float dy) {
        (void)finger;
        window_setmouseloc(x, y);
        if(action == TOUCH_MOVE && hud_macros.ctx)
                mu_input_scroll_direct(hud_macros.ctx, 0, -dy);
}

static void hud_macros_keyboard(int key, int action, int mods, int internal) {
        if(key == WINDOW_KEY_ESCAPE && action == WINDOW_PRESS) {
                if(macro_edit_index >= 0) {
                        macro_edit_index = -1;
                        return;
                }
                hud_change(&hud_serverlist);
        }
        if(macro_edit_index >= 0 && action == WINDOW_PRESS
           && hud_macros.ctx && hud_macros.ctx->focus == 0) {
                struct config_macro* m = list_get(&config_macros, macro_edit_index);
                m->key = internal;
                macro_edit_index = -1;
                config_save();
                return;
        }
}

static void hud_macros_render(mu_Context* ctx, float scalex, float scaley) {
        hud_common_render(ctx);
        mu_Rect frame = mu_rect(0, 0, settings.window_width, settings.window_height);
        if(mu_begin_window_ex(ctx, "Main", frame, MU_OPT_NOFRAME | MU_OPT_NOTITLE | MU_OPT_NORESIZE)) {
                mu_Container* cnt = mu_get_current_container(ctx);
                cnt->rect = frame;
                hud_common_sidebar(ctx, scalex * hud_ui_scale(), scaley);
                hud_entrance(ctx, 0.0F, 0.160F, 4.0F, 0.75F);
                mu_begin_panel(ctx, "Content");
                hud_entrance(ctx, 0.020F, 0.165F, 7.0F, 0.65F);
                mu_layout_row(ctx, 1, (int[]) {-1}, 0);
                if(mu_button(ctx, "+ Add macro")) {
                        struct config_macro new_macro = {0};
                        list_add(&config_macros, &new_macro);
                        macro_edit_index = list_size(&config_macros) - 1;
                        config_save();
                }
                mu_layout_row(ctx, 1, (int[]) {-1}, -1);
                mu_begin_panel(ctx, "MacrosList");
                /* The scrollbar-adjusted body still includes both padding gutters. */
                int width = mu_get_current_container(ctx)->body.w - 2 * ctx->style->padding;
                int spacing = ctx->style->spacing;
                int columns_w = max(3, width - 2 * spacing);
                int trailing_w = max(2, (int)(columns_w * 0.35F));
                int del_w = min(trailing_w - 1, max(1, ctx->text_width(ctx->style->font, "x", 0) * 2));
                int key_w = min(trailing_w - del_w,
                                max(1, ctx->text_width(ctx->style->font, "Unbound", 0) + ctx->style->padding * 2));
                int col1_w = columns_w - key_w - del_w;
                mu_layout_row(ctx, 2, (int[]) {col1_w, key_w + spacing + del_w}, 0);
                mu_button_ex(ctx, "String", 0, MU_OPT_ALIGNCENTER);
                mu_button_ex(ctx, "Keybind", 0, MU_OPT_ALIGNCENTER);
                for(int k = 0; k < list_size(&config_macros); k++) {
                        struct config_macro* m = list_get(&config_macros, k);
                        mu_push_id(ctx, &k, sizeof(k));
                        char key_label[64];
                        if(m->key > 0) {
                                window_keyname(m->key, key_label, sizeof(key_label));
                        } else {
                                strcpy(key_label, "Unbound");
                        }
                        mu_layout_row(ctx, 3, (int[]) {col1_w, key_w, del_w}, 0);
                        int text_res = hud_textbox(ctx, m->text, sizeof(m->text), 0);
                        /* The typed text belongs to the config file: it is
                           written when the menu is left. */
                        if(text_res & MU_RES_CHANGE)
                                hud_macros_dirty = true;
                        if(macro_edit_index == k) {
                                mu_text_color(ctx, 255, 0, 0);
                                mu_button_ex(ctx, "...", 0, MU_OPT_NOINTERACT);
                                mu_text_color_default(ctx);
                        } else {
                                if(mu_button(ctx, key_label))
                                        macro_edit_index = k;
                        }
                        mu_text_color(ctx, 255, 60, 60);
                        if(mu_button(ctx, "x")) {
                                list_remove(&config_macros, k);
                                macro_edit_index = -1;
                                config_save();
                        }
                        mu_text_color_default(ctx);
                        mu_pop_id(ctx);
                }
                mu_end_panel(ctx);
                mu_end_panel(ctx);
                mu_paint_reset(ctx);
                mu_end_window(ctx);
        }
}

static bool hud_recording_waiting_for_key = false;
static bool hud_replay_waiting_for_key = false;

static void hud_recording_init(void) {
        recorder_set_fps(settings.recording_fps);
        recorder_set_bitrate(settings.recording_bitrate_kbps);
}

static void hud_recording_keyboard(int key, int action, int mods, int internal) {
        (void)mods;
        (void)internal;
        if(key == WINDOW_KEY_ESCAPE && action == WINDOW_PRESS) {
                if(hud_recording_waiting_for_key) {
                        hud_recording_waiting_for_key = false;
                        return;
                }
                hud_change(&hud_serverlist);
        }
        if(hud_recording_waiting_for_key && action == WINDOW_PRESS) {
                struct config_key_pair* pk = config_key(WINDOW_KEY_RECORDING);
                if(pk) {
                        pk->def = internal;
                        config_save();
                }
                hud_recording_waiting_for_key = false;
        }
}

static void hud_recording_render(mu_Context* ctx, float scalex, float scaley) {
        hud_common_render(ctx);
        mu_Rect frame = mu_rect(0, 0, settings.window_width, settings.window_height);
        if(mu_begin_window_ex(ctx, "Main", frame, MU_OPT_NOFRAME | MU_OPT_NOTITLE | MU_OPT_NORESIZE)) {
                mu_Container* cnt = mu_get_current_container(ctx);
                cnt->rect = frame;
                hud_common_sidebar(ctx, scalex * hud_ui_scale(), scaley);
                hud_entrance(ctx, 0.0F, 0.160F, 4.0F, 0.75F);
                mu_begin_panel(ctx, "Content");
                hud_entrance(ctx, 0.020F, 0.165F, 7.0F, 0.65F);
                mu_layout_row(ctx, 1, (int[]) {-1}, 0);

                mu_text(ctx, "Video Recording");
                mu_layout_row(ctx, 1, (int[]) {-1}, 0);

                int label_w = hud_ui_len(120.0F);
                mu_layout_row(ctx, 2, (int[]) {label_w, -1}, 0);

                mu_label(ctx, "Recording FPS:");
                char fps_label[16];
                snprintf(fps_label, sizeof(fps_label), "%d", settings.recording_fps);
                if(mu_button(ctx, fps_label)) {
                        settings.recording_fps = (settings.recording_fps == 60) ? 30 : 60;
                        recorder_set_fps(settings.recording_fps);
                        config_save();
                }

                mu_label(ctx, "Bitrate (kbps):");
                int old_bitrate = settings.recording_bitrate_kbps;
                int_slider(ctx, &settings.recording_bitrate_kbps, 500, 50000);
                if(settings.recording_bitrate_kbps != old_bitrate) {
                        recorder_set_bitrate(settings.recording_bitrate_kbps);
                        config_save();
                }

                mu_layout_row(ctx, 2, (int[]) {label_w, -1}, 0);
                mu_label(ctx, "Toggle Key:");
                char key_label_rec[32];
                struct config_key_pair* pk_rec = config_key(WINDOW_KEY_RECORDING);
                if (pk_rec) {
                        window_keyname(pk_rec->def, key_label_rec, sizeof(key_label_rec));
                } else {
                        strcpy(key_label_rec, "Unknown");
                }
                if(hud_recording_waiting_for_key)
                        mu_text_color(ctx, 255, 0, 0);
                if(mu_button(ctx, key_label_rec))
                        hud_recording_waiting_for_key = !hud_recording_waiting_for_key;
                mu_text_color_default(ctx);

                mu_layout_row(ctx, 2, (int[]) {label_w, -1}, 0);
                mu_label(ctx, "Status:");
                if(recorder_is_recording_active()) {
                        mu_text_color(ctx, 255, 60, 60);
                        mu_text(ctx, "Recording");
                        mu_text_color_default(ctx);
                } else {
                        mu_text(ctx, "Not recording");
                }

                mu_layout_row(ctx, 1, (int[]) {-1}, -1);

                mu_end_panel(ctx);
                mu_paint_reset(ctx);
                mu_end_window(ctx);
        }
}

static void hud_replay_init(void) {
}

static void hud_replay_keyboard(int key, int action, int mods, int internal) {
        if(key == WINDOW_KEY_ESCAPE && action == WINDOW_PRESS) {
                if(hud_replay_waiting_for_key) {
                        hud_replay_waiting_for_key = false;
                        return;
                }
                hud_change(&hud_serverlist);
        }
        if(hud_replay_waiting_for_key && action == WINDOW_PRESS) {
                struct config_key_pair* pk = config_key(WINDOW_KEY_REPLAY_SAVE);
                if(pk) {
                        pk->def = internal;
                        config_save();
                }
                hud_replay_waiting_for_key = false;
        }
}

static void hud_replay_render(mu_Context* ctx, float scalex, float scaley) {
        hud_common_render(ctx);
        mu_Rect frame = mu_rect(0, 0, settings.window_width, settings.window_height);
        if(mu_begin_window_ex(ctx, "Main", frame, MU_OPT_NOFRAME | MU_OPT_NOTITLE | MU_OPT_NORESIZE)) {
                mu_Container* cnt = mu_get_current_container(ctx);
                cnt->rect = frame;
                hud_common_sidebar(ctx, scalex * hud_ui_scale(), scaley);
                hud_entrance(ctx, 0.0F, 0.160F, 4.0F, 0.75F);
                mu_begin_panel(ctx, "Content");
                hud_entrance(ctx, 0.020F, 0.165F, 7.0F, 0.65F);
                mu_layout_row(ctx, 1, (int[]) {-1}, 0);

                mu_text(ctx, "Replay Settings");
                mu_layout_row(ctx, 1, (int[]) {-1}, 0);

                int label_w = hud_ui_len(120.0F);
                mu_layout_row(ctx, 2, (int[]) {label_w, -1}, 0);

                mu_label(ctx, "Replay Buffer:");
                char* replay_toggle = recorder_is_buffer_active() ? "Stop" : "Start";
                if(mu_button(ctx, replay_toggle)) {
                        settings.replay_enabled = !recorder_is_buffer_active();
                        recorder_toggle_buffer();
                        config_save();
                }

                mu_label(ctx, "Status:");
                if(recorder_is_buffer_active()) {
                        mu_text_color(ctx, 255, 60, 60);
                        mu_text(ctx, "Buffer Active");
                        mu_text_color_default(ctx);
                } else {
                        mu_text(ctx, "Buffer Off");
                }

                mu_label(ctx, "Duration (s):");
                if(!recorder_is_buffer_active()) {
                        int old_duration = settings.replay_duration;
                        int_slider(ctx, &settings.replay_duration, 10, 120);
                        /* The length belongs to the config file: without
                           this the slider would be forgotten on the next
                           launch. */
                        if(settings.replay_duration != old_duration)
                                config_save();
                } else {
                        char dur_str[16];
                        snprintf(dur_str, sizeof(dur_str), "%d", settings.replay_duration);
                        mu_text(ctx, dur_str);
                }

                mu_label(ctx, "Save Hotkey:");
                char key_label_rep[32];
                struct config_key_pair* pk_rep = config_key(WINDOW_KEY_REPLAY_SAVE);
                if (pk_rep) {
                        window_keyname(pk_rep->def, key_label_rep, sizeof(key_label_rep));
                } else {
                        strcpy(key_label_rep, "Unknown");
                }
                if(hud_replay_waiting_for_key)
                        mu_text_color(ctx, 255, 0, 0);
                if(mu_button(ctx, key_label_rep))
                        hud_replay_waiting_for_key = !hud_replay_waiting_for_key;
                mu_text_color_default(ctx);

                mu_layout_row(ctx, 1, (int[]) {-1}, -1);
                mu_end_panel(ctx);
                mu_paint_reset(ctx);
                mu_end_window(ctx);
        }
}

/* ── Singleplayer ────────────────────────────────────────────────────────────
   A match of your own: the ngspades server runs on this machine with bots, and the game
   joins it. "Friends can join" also opens it under a room code (Atyha: WebRTC, no port to
   forward); the code is in the menu while you play. */
static int hud_sp_mode = 0;       /* 0 capture the flag, 1 babel */
static int hud_sp_bots = 4;       /* bots on each team */
static int hud_sp_friends = 0;
static char hud_sp_password[32] = "";
static bool hud_sp_starting = false;
static char hud_sp_search[48] = "";
static char hud_sp_map[64] = "";      /* the chosen map's folder, "" the mode's own rotation */
static char hud_sp_map_name[64] = ""; /* and its name, for the screen */

static void hud_singleplayer_init(void) {
}

static void hud_singleplayer_stop(void) {
        localserver_stop();
        hud_sp_starting = false;
}

static void hud_singleplayer_start(void) {
        struct localserver_options o = {
                .mode = hud_sp_mode == 1 ? "babel" : "ctf",
                .bots_per_team = hud_sp_bots,
                .friends = hud_sp_friends != 0,
                .password = hud_sp_password,
                .map = hud_sp_map,
        };
        hud_sp_starting = localserver_start(&o);
}

static void hud_singleplayer_keyboard(int key, int action, int mods, int internal) {
        if(key == WINDOW_KEY_ESCAPE && action == WINDOW_PRESS) {
                hud_singleplayer_stop();
                hud_change(&hud_serverlist);
        }
}

static void hud_singleplayer_render(mu_Context* ctx, float scalex, float scaley) {
        hud_common_render(ctx);

        /* the server says it is up: join it */
        if(hud_sp_starting) {
                enum localserver_state state = localserver_poll();
                if(state == LOCALSERVER_READY) {
                        hud_sp_starting = false;
                        char address[64];
                        snprintf(address, sizeof address, "aos://16777343:%d", localserver_port());
                        server_c(address, "Singleplayer", 32);
                        if(!network_connected) {
                                hud_singleplayer_stop(); /* could not join: do not leave it running */
                        } else if(localserver_code()[0]) {
                                char popup[64];
                                snprintf(popup, sizeof popup, "Friends join with the code %s", localserver_code());
                                chat_showpopup(popup, 12.0F, rgb(120, 230, 120));
                        }
                } else if(state == LOCALSERVER_FAILED) {
                        hud_sp_starting = false;
                }
        }

        mu_Rect frame = mu_rect(0, 0, settings.window_width, settings.window_height);
        if(mu_begin_window_ex(ctx, "Main", frame, MU_OPT_NOFRAME | MU_OPT_NOTITLE | MU_OPT_NORESIZE)) {
                mu_Container* cnt = mu_get_current_container(ctx);
                cnt->rect = frame;
                hud_common_sidebar(ctx, scalex * hud_ui_scale(), scaley);
                hud_entrance(ctx, 0.0F, 0.160F, 4.0F, 0.75F);
                mu_begin_panel(ctx, "Content");
                hud_entrance(ctx, 0.020F, 0.165F, 7.0F, 0.65F);
                mu_layout_row(ctx, 1, (int[]) {-1}, 0);

                mu_text(ctx, "Singleplayer");
                mu_text(ctx, "A match on this computer, against bots.");

                int label_w = hud_ui_len(150.0F);
                mu_layout_row(ctx, 2, (int[]) {label_w, -1}, 0);

                mu_label(ctx, "Mode:");
                if(mu_button(ctx, hud_sp_mode == 1 ? "Babel" : "Capture the flag") && !hud_sp_starting) {
                        hud_sp_mode = !hud_sp_mode;
                        hud_sp_map[0] = hud_sp_map_name[0] = 0; /* the maps differ by mode */
                }

                mu_label(ctx, "Map:");
                mu_text(ctx, hud_sp_map[0] ? hud_sp_map_name : "Random (the mode's own maps)");
                if(!hud_sp_starting) {
                        mapsearch_request();
                        mu_label(ctx, "Search maps:");
                        hud_textbox(ctx, hud_sp_search, sizeof hud_sp_search, 0);
                        enum mapsearch_state ms = mapsearch_state();
                        if(ms == MAPSEARCH_LOADING) {
                                mu_label(ctx, "");
                                mu_text(ctx, "Loading the map list...");
                        } else if(ms == MAPSEARCH_FAILED) {
                                mu_label(ctx, "");
                                mu_text_color(ctx, 255, 60, 60);
                                mu_text(ctx, "Could not load the map list (github.com/ngspades/maps)");
                                mu_text_color_default(ctx);
                        } else if(ms == MAPSEARCH_READY) {
                                size_t found[6];
                                size_t total = mapsearch_find(hud_sp_search, hud_sp_mode == 1 ? "babel" : "ctf", found, 6);
                                if(hud_sp_map[0]) {
                                        mu_label(ctx, "");
                                        if(mu_button(ctx, "Random again"))
                                                hud_sp_map[0] = hud_sp_map_name[0] = 0;
                                }
                                for(size_t i = 0; i < total && i < 6; i++) {
                                        mu_label(ctx, i == 0 ? "Results:" : "");
                                        mu_push_id(ctx, &i, sizeof i);
                                        if(mu_button(ctx, mapsearch_name(found[i]))) {
                                                snprintf(hud_sp_map, sizeof hud_sp_map, "%s", mapsearch_folder(found[i]));
                                                snprintf(hud_sp_map_name, sizeof hud_sp_map_name, "%s", mapsearch_name(found[i]));
                                        }
                                        mu_pop_id(ctx);
                                }
                                if(total > 6) {
                                        char more[48];
                                        snprintf(more, sizeof more, "%zu more: keep typing", total - 6);
                                        mu_label(ctx, "");
                                        mu_text(ctx, more);
                                } else if(total == 0) {
                                        mu_label(ctx, "");
                                        mu_text(ctx, "No map matches");
                                }
                        }
                }

                mu_label(ctx, "Bots on each team:");
                if(!hud_sp_starting) {
                        int_slider(ctx, &hud_sp_bots, 0, 16);
                } else {
                        char bots[16];
                        snprintf(bots, sizeof bots, "%d", hud_sp_bots);
                        mu_text(ctx, bots);
                }

                mu_label(ctx, "Friends can join:");
                if(!hud_sp_starting)
                        mu_checkbox(ctx, "By a room code", &hud_sp_friends);
                else
                        mu_text(ctx, hud_sp_friends ? "By a room code" : "No");

                if(hud_sp_friends) {
                        mu_label(ctx, "Room code:");
                        mu_text_color(ctx, 120, 230, 120);
                        mu_text(ctx, localserver_next_code());
                        mu_text_color_default(ctx);
                        mu_label(ctx, "Password (optional):");
                        if(!hud_sp_starting)
                                hud_textbox(ctx, hud_sp_password, sizeof hud_sp_password, 0);
                        else
                                mu_text(ctx, hud_sp_password[0] ? "set" : "none");
                } else {
                        localserver_forget_code();
                }

                mu_layout_row(ctx, 1, (int[]) {-1}, 0);
                if(hud_sp_starting) {
                        mu_text(ctx, "Starting the server...");
                        if(mu_button(ctx, "Cancel"))
                                hud_singleplayer_stop();
                } else {
                        if(mu_button(ctx, "Start"))
                                hud_singleplayer_start();
                        if(localserver_error()[0]) {
                                mu_text_color(ctx, 255, 60, 60);
                                mu_text(ctx, localserver_error());
                                mu_text_color_default(ctx);
                        }
                }

                mu_layout_row(ctx, 1, (int[]) {-1}, -1);
                mu_end_panel(ctx);
                mu_paint_reset(ctx);
                mu_end_window(ctx);
        }
}

struct hud hud_singleplayer = {
        hud_singleplayer_init,
        NULL,
        hud_singleplayer_render,
        hud_singleplayer_keyboard,
        NULL,
        NULL,
        NULL,
        NULL,
        hud_settings_ui_images, /* the checkbox's tick */
        0,
        0,
        NULL,
        /* render_2D_overlay */ NULL,
};

struct hud hud_recording = {
        hud_recording_init,
        NULL,
        hud_recording_render,
        hud_recording_keyboard,
        NULL,
        NULL,
        NULL,
        NULL,
        NULL,
        0,
        0,
        NULL,
        /* render_2D_overlay */ NULL,
};

struct hud hud_replay = {
        hud_replay_init,
        NULL,
        hud_replay_render,
        hud_replay_keyboard,
        NULL,
        NULL,
        NULL,
        NULL,
        NULL,
        0,
        0,
        NULL,
        /* render_2D_overlay */ NULL,
};



struct hud hud_macros = {
        hud_macros_init,
        NULL,
        hud_macros_render,
        hud_macros_keyboard,
        NULL,
        NULL,
        NULL,
        hud_macros_touch,
        NULL,
        0,
        0,
        NULL,
        /* render_2D_overlay */ NULL,
};

void hud_common_render_for_chatlog(mu_Context* ctx) {
        hud_common_render(ctx);
}

void hud_common_sidebar_for_chatlog(mu_Context* ctx, float scalex, float scaley) {
        hud_common_sidebar(ctx, scalex * hud_ui_scale(), scaley);
}
