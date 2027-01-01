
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

#ifndef HUD_H
#define HUD_H

#include <stdbool.h>

#include "microui.h"
#include "texture.h"
#include "window.h"

struct hud {
	void (*init)();
	void (*render_3D)();
	void (*render_2D)(mu_Context* ctx, float scalex, float scaley);
	void (*input_keyboard)(int key, int action, int mods, int internal);
	void (*input_mouselocation)(double x, double y);
	void (*input_mouseclick)(double x, double y, int button, int action, int mods);
	void (*input_mousescroll)(double yoffset);
	void (*input_touch)(void* finger, int action, float x, float y, float dx, float dy);
	struct texture* (*ui_images)(int icon_id, bool* resize);
	char render_world;
	char render_localplayer;
	mu_Context* ctx;
	/* Optional pass drawn ON TOP of the finished menu.
	   render_2D only *builds* microui's command list; main.c replays that list
	   after render_2D returns. Anything issued with direct GL calls from inside
	   render_2D therefore lands UNDERNEATH the UI, hidden behind every
	   translucent panel/button tint - which is exactly why the skins-menu 3D
	   previews used to look dim (MU_COLOR_PANELBG alone is alpha 192, and it is
	   drawn twice: Content panel + Skins panel). Content that has to sit above
	   the menu belongs here; main.c calls it right after the last microui
	   command was executed.
	   Deliberately the LAST member: every hud is defined with a positional
	   initializer list, so appending keeps all of them valid and leaves this
	   NULL for the huds that don't need an overlay. */
	void (*render_2D_overlay)(float scalex, float scaley);
};

struct serverlist_entry {
	int current, max;
	char name[32];
	char map[21];
	char gamemode[8];
	int ping;
	char identifier[32];
	char country[4];
	int pinned;
};

extern int screen_current;
extern int show_exit;

void hud_process_aimtrainer_request(void);
void hud_deinit(void);

extern struct hud hud_ingame;
extern struct hud hud_mapload;
extern struct hud hud_serverlist;
extern struct hud hud_settings;
extern struct hud hud_controls;
extern struct hud hud_chatlog;
extern struct hud hud_demolist;
extern struct hud hud_skins;
extern struct hud hud_macros;
extern struct hud hud_recording;
extern struct hud hud_replay;
extern struct hud hud_towerdefense;
extern struct hud hud_singleplayer;

extern struct hud* hud_active;
extern struct window_instance* hud_window;

#define HUD_FLAG_INDEX_START 64

void hud_change(struct hud* new);
float hud_ui_scale(void);
/* Screen-space rect (y down) of the small top-right minimap, at the scale the
 * HUD draws it with (HUD Scale included). Touch handling and the aim-zone
 * exclusion share it so the map stays tappable at every HUD scale. */
void hud_minimap_rect(float* x0, float* y0, float* x1, float* y1);
/* Screen-space rect (y down) of the centred block-colour palette at the
 * current HUD scale; the touch handler and the aim-zone exclusion share it. */
void hud_palette_rect(float* x0, float* y0, float* x1, float* y1);
void hud_accent_rgb(int* r, int* g, int* b);
int hud_accent_red(void);
int hud_accent_green(void);
int hud_accent_blue(void);
void hud_init();
void hud_ime_update();
void hud_mousemode(int mode);
int hud_accent_color();
void hud_common_sidebar(mu_Context* ctx, float scalex, float scaley);

extern int player_stats_blocks_placed;
extern int player_stats_kills;
extern int player_stats_headshots;
extern int player_stats_deaths;
extern float player_stats_distance;
extern int player_stats_jumps;

void player_stats_reset(void);

/* The HUD scale setting, as the chat and the bars in a game use it. */
float hud_game_scale(void);

#endif
