"""The update button belongs on the home screen, and only when there is one.

The sidebar is drawn by every menu (server list, settings, skins, ...), so
an update button that is not tied to the home screen shows up in the
middle of the settings menu. It also has to stay away when the background
check found nothing: a button that offers an update that does not exist is
worse than no button at all.

This compiles the real hud_common_sidebar() out of src/hud.c against
stubs and checks what it actually draws:

  * no button at all when the check found no update,
  * the "update" button on the home screen when there is one,
  * no update button on any other menu,
  * clicking it asks the updater to install the update,
  * a click on a menu where the button does not belong does nothing.

Run: python3 tests/updater_sidebar_test.py
"""
import subprocess
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source = (root / 'src' / 'hud.c').read_text()
header = (root / 'src' / 'updater.h').read_text()


def extract_function(text, signature):
    start = text.index(signature)
    line_start = text.rindex('\n', 0, start) + 1
    brace = text.index('{', start)
    depth = 0
    i = brace
    while True:
        if text[i] == '{':
            depth += 1
        elif text[i] == '}':
            depth -= 1
            if depth == 0:
                break
        i += 1
    return text[line_start:i + 1]


sidebar = extract_function(source, 'void hud_common_sidebar(')
nav_button = extract_function(source, 'static void hud_nav_button(')

# The sidebar must talk to the updater through the public API.
for call in ('updater_get_status(', 'updater_request_update(', 'updater_can_install('):
    assert call in sidebar, f'hud_common_sidebar does not use {call}'
assert 'hud_active == &hud_serverlist' in sidebar, \
    'the update button is not tied to the home screen'

harness = r'''
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ── the microui bits the sidebar uses ────────────────────────────────── */
typedef struct { unsigned char r, g, b, a; } mu_Color;
typedef struct { mu_Color colors[32]; } mu_Style;
typedef struct { mu_Style* style; } mu_Context;

#define MU_COLOR_BUTTON 0
#define MU_COLOR_BORDER 1
#define MU_OPT_NOINTERACT 1
#define MU_OPT_ALIGNCENTER 2

static char drawn_buttons[64][64];
static int drawn_button_count = 0;

/* The test clicks the button with this label; NULL clicks nothing. */
static const char* button_to_click = NULL;

static int mu_button(mu_Context* ctx, const char* label) {
        if(drawn_button_count < 64)
                snprintf(drawn_buttons[drawn_button_count++], 64, "%s", label);
        if(button_to_click && !strcmp(button_to_click, label)) {
                button_to_click = NULL;
                return 1;
        }
        return 0;
}

static void mu_layout_row(mu_Context* ctx, int count, int* widths, int height) { }
static int mu_begin_panel(mu_Context* ctx, const char* title) { return 0; }
static void mu_end_panel(mu_Context* ctx) { }
static void mu_text_color(mu_Context* ctx, int r, int g, int b) { }
static void mu_text_color_default(mu_Context* ctx) { }
static void mu_text(mu_Context* ctx, const char* text) { }
static void mu_label(mu_Context* ctx, const char* text) { }
static int mu_button_ex(mu_Context* ctx, const char* label, int icon, int opt) { return 0; }

/* ── the game state the sidebar reads ─────────────────────────────────── */
struct hud { int unused; };

static struct hud hud_ingame, hud_serverlist, hud_singleplayer, hud_settings, hud_controls;
static struct hud hud_skins, hud_macros, hud_recording, hud_replay;
static struct hud hud_demolist, hud_chatlog;
static struct hud hud_towerdefense;
static struct hud* hud_active = &hud_serverlist;

/* window size the sidebar cap reads */
static struct { int window_width, window_height; } settings = { 1280, 720 };

static int network_connected = 0;
static int aimtrainer_active(void) { return 0; }
static int localserver_available(void) { return 0; }
static const char* localserver_code(void) { return ""; }
static int serverlist_is_outdated = 0;
static int show_exit = 0;
static int show_update_popup = 0;
static int aimtrainer_requested = 0;
static void hud_change(struct hud* new_screen) { hud_active = new_screen; }
static void window_mousemode(int mode) { }

/* ── the updater the sidebar talks to ─────────────────────────────────── */
typedef enum {
        UPDATER_IDLE,
        UPDATER_CHECKING,
        UPDATER_UP_TO_DATE,
        UPDATER_AVAILABLE,
        UPDATER_DOWNLOADING,
        UPDATER_INSTALLING,
        UPDATER_INSTALLED,
        UPDATER_FAILED
} updater_state;

typedef struct {
        updater_state state;
        int has_update;
        double progress;
        size_t downloaded;
        size_t total;
        char release[64];
        char message[256];
} updater_status;

static updater_status fake_status;
static int update_requested = 0;
static int check_requested = 0;
static int can_install = 1;
static char opened_url[512];

static void updater_get_status(updater_status* status) { *status = fake_status; }
static void updater_request_update(void) { update_requested = 1; }
static void updater_request_check(void) { check_requested = 1; }
static int updater_can_install(void) { return can_install; }
static const char* updater_release_page_url(void) { return "https://github.com/Kyrope01/KyroSpades/releases/tag/release"; }
static void window_open_url(const char* url) { snprintf(opened_url, sizeof(opened_url), "%s", url); }

NAV_BUTTON_HERE

SIDEBAR_HERE

/* ── the test ─────────────────────────────────────────────────────────── */
static int failures;

static void check_int(const char* name, int got, int want) {
        int ok = got == want;
        printf("  %-56s %-8s %s\n", name, ok ? "ok" : "FAIL", ok ? "" : "MISMATCH");
        if(!ok) {
                printf("      got %d, want %d\n", got, want);
                failures++;
        }
}

static void check_str(const char* name, const char* got, const char* want) {
        int ok = got && want && !strcmp(got, want);
        printf("  %-56s %-8s %s\n", name, ok ? "ok" : "FAIL", ok ? "" : "MISMATCH");
        if(!ok) {
                printf("      got \"%s\", want \"%s\"\n", got ? got : "(null)", want ? want : "(null)");
                failures++;
        }
}

static int button_index(const char* label) {
        for(int i = 0; i < drawn_button_count; i++)
                if(!strcmp(drawn_buttons[i], label))
                        return i;
        return -1;
}

static void reset(void) {
        drawn_button_count = 0;
        button_to_click = NULL;
        update_requested = 0;
        check_requested = 0;
        opened_url[0] = 0;
}

int main(void) {
        mu_Style style;
        mu_Context ctx;
        memset(&style, 0, sizeof(style));
        memset(&ctx, 0, sizeof(ctx));
        ctx.style = &style;

        /* 1. no update, home screen: no update button */
        reset();
        memset(&fake_status, 0, sizeof(fake_status));
        fake_status.state = UPDATER_UP_TO_DATE;
        fake_status.has_update = 0;
        hud_active = &hud_serverlist;
        hud_common_sidebar(&ctx, 1.0F, 1.0F);
        check_int("no update -> no update button", button_index("update"), -1);

        /* 2. no update, another menu: no update button either */
        reset();
        hud_active = &hud_settings;
        hud_common_sidebar(&ctx, 1.0F, 1.0F);
        check_int("no update on the settings screen -> no button", button_index("update"), -1);

        /* 3. an update is available, home screen: the button is there */
        reset();
        fake_status.state = UPDATER_AVAILABLE;
        fake_status.has_update = 1;
        hud_active = &hud_serverlist;
        hud_common_sidebar(&ctx, 1.0F, 1.0F);
        check_int("update available -> the button is drawn", button_index("update") >= 0, 1);

        /* 4. an update is available, another menu: the button is NOT there */
        reset();
        hud_active = &hud_settings;
        hud_common_sidebar(&ctx, 1.0F, 1.0F);
        check_int("update available on the settings screen -> no button", button_index("update"), -1);
        reset();
        hud_active = &hud_controls;
        hud_common_sidebar(&ctx, 1.0F, 1.0F);
        check_int("update available on the controls screen -> no button", button_index("update"), -1);
        reset();
        hud_active = &hud_skins;
        hud_common_sidebar(&ctx, 1.0F, 1.0F);
        check_int("update available on the skins screen -> no button", button_index("update"), -1);

        /* 5. clicking the button asks for the update */
        reset();
        fake_status.state = UPDATER_AVAILABLE;
        fake_status.has_update = 1;
        can_install = 1;
        hud_active = &hud_serverlist;
        button_to_click = "update";
        hud_common_sidebar(&ctx, 1.0F, 1.0F);
        check_int("clicking the button asks for the update", update_requested, 1);

        /* 6. a platform that cannot install opens the release page */
        reset();
        fake_status.state = UPDATER_AVAILABLE;
        fake_status.has_update = 1;
        can_install = 0;
        hud_active = &hud_serverlist;
        button_to_click = "update";
        hud_common_sidebar(&ctx, 1.0F, 1.0F);
        check_int("a platform that cannot install does not ask for one", update_requested, 0);
        check_str("  it opens the release page", opened_url, "https://github.com/Kyrope01/KyroSpades/releases/tag/release");

        /* 7. a failed update can be retried */
        reset();
        fake_status.state = UPDATER_FAILED;
        fake_status.has_update = 0;
        hud_active = &hud_serverlist;
        hud_common_sidebar(&ctx, 1.0F, 1.0F);
        check_int("a failed update offers a retry", button_index("update failed") >= 0, 1);
        reset();
        fake_status.state = UPDATER_FAILED;
        fake_status.has_update = 0;
        hud_active = &hud_serverlist;
        button_to_click = "update failed";
        hud_common_sidebar(&ctx, 1.0F, 1.0F);
        check_int("  the retry asks for a new check", check_requested, 1);

        /* 8. the failed button stays on the home screen as well */
        reset();
        fake_status.state = UPDATER_FAILED;
        fake_status.has_update = 0;
        hud_active = &hud_settings;
        hud_common_sidebar(&ctx, 1.0F, 1.0F);
        check_int("the retry button is not on other screens", button_index("update failed"), -1);

        return failures ? 1 : 0;
}
'''

harness = harness.replace('NAV_BUTTON_HERE', nav_button)
harness = harness.replace('SIDEBAR_HERE', sidebar)
path = root / 'tests' / '.updater_sidebar_harness.c'
path.write_text(harness)
try:
    exe = path.with_suffix('.bin')
    subprocess.run(['gcc', '-std=gnu99', '-O1', '-Wall', '-o', str(exe), str(path)], check=True)
    print('updater sidebar: the update button only shows on the home screen')
    r = subprocess.run([str(exe)], text=True, capture_output=True)
    print(r.stdout, end='')
    if r.stderr:
        print(r.stderr, end='')
    if r.returncode != 0:
        raise SystemExit('updater sidebar test failed')
finally:
    for p in (path, path.with_suffix('.bin')):
        p.unlink(missing_ok=True)
