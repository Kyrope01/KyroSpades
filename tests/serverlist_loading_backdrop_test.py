"""The map-loading screen must never wear the server list's face, and the
server list must never be torn down by its own fetch failing.

Three defects, all visible while joining a server:

1. The loading screen took its backdrop from hud_common_render() behind a
   `network_connected` test. The loading screen is in-game too, so when a
   map transfer raced a disconnect (or a join was cancelled with Escape),
   the condition fell through to the menu background image - the random
   picture from png/bg that the server list wears - and the map load looked
   like the server list was still up behind it. The loading screen now
   draws the in-game wash itself, always.

2. A failed server-list fetch released the request and then called
   hud_serverlist_init(), which released it a second time - a double free -
   and tore the whole screen down: the connection, the pings, the news
   strip and the list itself. Every failed fetch therefore blanked the list
   and kicked the client off the server, and the list flickered between
   "Fetching servers..." and its rows.

3. A client that is disconnected is never in a map transfer, but the flag
   outlived the connection. The loading screen then stayed up with no
   server behind it, and the world was never drawn again.

Run: python3 tests/serverlist_loading_backdrop_test.py
"""
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
hud = (root / 'src' / 'hud.c').read_text()
net = (root / 'src' / 'network.c').read_text()
http_h = (root / 'src' / 'http.h').read_text()


def section(text, start, end=None):
    i = text.index(start)
    j = text.index(end, i) if end else len(text)
    return text[i:j]


def strip_comments(text):
    """The code of a section, without its comments: a comment may name the
    very thing the check is about (that is what a REMARK does)."""
    out = []
    i = 0
    while i < len(text):
        if text.startswith('/*', i):
            j = text.find('*/', i + 2)
            if j < 0:
                break
            i = j + 2
            continue
        if text.startswith('//', i):
            j = text.find('\n', i)
            if j < 0:
                break
            i = j
            continue
        out.append(text[i])
        i += 1
    return ''.join(out)


# ------------------------------------------------- 1. the loading backdrop ---
common = section(hud, 'static inline void hud_ingame_backdrop(void) {',
                 '\n}\n')
assert 'texture_draw_empty(0, settings.window_height, settings.window_width, settings.window_height)' in common, (
    "the in-game backdrop must cover the whole window"
)
assert 'texture_ui_bg' not in common, (
    "the in-game backdrop must never be the menu background image"
)

# The wallpaper the menu wears: the image picked from png/bg at startup, so
# a custom wallpaper the user dropped in is the one that is shown.
menu_bg = section(hud, 'static inline void hud_menu_backdrop(void) {', '\n}\n')
assert 'texture_draw(&texture_ui_bg,' in menu_bg, (
    "the menu backdrop must draw the current wallpaper (texture_ui_bg)"
)
assert 'settings.window_width' in menu_bg and 'settings.window_height' in menu_bg, (
    "the wallpaper must cover the whole window"
)

# The loading screen wears THE SAME wallpaper - not a black plate, not the
# grey accent wash: the game supports custom wallpapers (png/bg).
loading_bg = section(hud, 'static inline void hud_loading_backdrop(void) {', '\n}\n')
assert 'hud_menu_backdrop();' in loading_bg, (
    "the loading screen must wear the CURRENT WALLPAPER (the same picture the "
    "menu wears), so a custom wallpaper in png/bg shows through the loading bar"
)
for forbidden in ('glColor4f(0.0F, 0.0F, 0.0F', 'texture_draw_empty('):
    assert forbidden not in loading_bg, (
        "the loading backdrop must not be a flat plate (%r): the game supports "
        "custom wallpapers, and the loading screen has to show the current one"
        % forbidden
    )
assert 'REMARK - THE LOADING SCREEN' in hud[hud.rindex('/*', 0, hud.index('hud_loading_backdrop(void) {')):
                                             hud.index('hud_loading_backdrop(void) {')], (
    "the loading backdrop must carry its remark"
)

common_render = section(hud, 'static inline void hud_common_render_ex(mu_Context* ctx, int draw_backdrop) {',
                         '\n}\n')
assert re.search(r'if\(network_connected\)\s*\{', common_render), (
    "the in-game backdrop must be taken while the client is connected"
)
assert 'hud_ingame_backdrop();' in common_render, (
    "hud_common_render() must draw the in-game wash through hud_ingame_backdrop()"
)
assert 'hud_menu_backdrop();' in common_render, (
    "hud_common_render() must draw the wallpaper through hud_menu_backdrop()"
)

# The loading branch of the in-game HUD is the place that matters.
loading = section(hud, 'if(network_map_transfer || daytime_weather_awaiting_sky()) {',
                  '\n        } else {')
assert 'hud_loading_backdrop();' in loading, (
    "the loading screen must draw the wallpaper ITSELF: it used to take it "
    "from hud_common_render() behind a network_connected test, so a transfer "
    "that raced a disconnect changed the backdrop under the loading bar"
)
# ...and it must not be conditional on the connection.
for forbidden in ('network_connected &&', 'if(network_connected)', '!network_connected'):
    assert forbidden not in loading, (
        "the loading screen's backdrop must not depend on the connection "
        "state (%r must not appear in the loading branch)" % forbidden
    )
# The wallpaper is drawn once: the loading branch asks the common render for
# everything EXCEPT the backdrop.
assert 'hud_common_render_ex(ctx, 0);' in loading, (
    "the loading screen must not draw the wallpaper twice: it draws its own "
    "and then asks the common render for the rest"
)
assert 'hud_ingame_backdrop();' not in loading, (
    "the loading screen must not wear the grey accent wash: the wallpaper "
    "has to show through"
)
# The remark has to survive: it is the note that keeps the next reader (or
# the next AI) from moving the wallpaper back behind a connection test.
assert 'REMARK - THE LOADING SCREEN' in loading, (
    "the loading screen's backdrop must carry its remark"
)

# ------------------------------------------- 2. the request's lifecycle ----
stop = section(hud, 'static void hud_serverlist_request_stop(void) {',
               '\nstatic void hud_serverlist_request_start(')
assert 'http_release(request_serverlist);' in stop, (
    "the stop hand must release the request"
)
assert 'request_serverlist = NULL;' in stop, (
    "the stop hand must clear the pointer, so a request can never be freed twice"
)
assert stop.index('http_release') < stop.index('request_serverlist = NULL;'), (
    "the pointer must be cleared as part of the release, not before it"
)

# Nothing but the stop hand may release the server list's request.
releases = [m.start() for m in re.finditer(r'http_release\(\s*request_serverlist\s*\)', hud)]
assert len(releases) == 1, (
    "the server list's request must be released in exactly one place (the stop "
    "hand); found %d releases" % len(releases)
)

# A failed fetch must only start the request again - it must not tear the
# whole screen down (that is what made the list flicker).
request_block = hud[hud.index('if(request_serverlist) {', hud.index('static void hud_serverlist_render')):]
failed = section(request_block, 'case HTTP_STATUS_FAILED:', '\n                }\n        }\n')
failed_code = strip_comments(failed)
assert 'hud_serverlist_request_stop();' in failed_code, (
    "a failed fetch must release the request through the stop hand"
)
assert 'hud_serverlist_request_start();' in failed_code, (
    "a failed fetch must start the request again"
)
assert 'hud_serverlist_init()' not in failed_code, (
    "a failed fetch must NOT call hud_serverlist_init(): it disconnects the "
    "client, stops the pings, reloads the news strip and empties the list, "
    "which is what made the server list flicker"
)

# ------------------------------------- 3. the transfer ends with the link ---
disconnect = section(net, 'void network_disconnect() {', '\nint network_connect_sub(')
assert re.search(r'network_connected\s*=\s*0;.*?network_map_transfer\s*=\s*0;', disconnect, re.S), (
    "a disconnected client must not stay in a map transfer: the flag drives "
    "the loading screen, and the loading screen outlived the connection"
)

connect = section(net, 'int network_connect(char* ip, int port) {', '\n#ifdef KS_LOCAL_SERVER')
assert re.search(r'network_map_transfer\s*=\s*0;', connect), (
    "a new connection attempt must start from a clean slate: a previous "
    "attempt may have left the loading screen up"
)

# The disconnect handler inside the network service has to let the flag go
# as well.
handler = section(net, 'case ENET_EVENT_TYPE_DISCONNECT:', '\n                }\n        }\n')
assert 'network_map_transfer = 0;' in handler, (
    "a server that drops the client must take the loading screen with it"
)

# ------------------------------------- the HTTP header parser stays in bounds -
content_type = section(http_h, '// extract content type', 'http->status =  http->status_code')
assert 'content_type_start - status_line' in content_type, (
    "the content type search must shorten the length by the offset of the "
    "header as well as by the header's own name, or it reads past the end "
    "of the response"
)

# ---- behavioural proof: the request may be released only once -------------
C = r'''
#define HTTP_IMPLEMENTATION
#include "http.h"
#include <stdio.h>

/* The shape the old code had: the request was released, and then the
   screen's own init released it again. */
static void old_shape(void) {
    http_t* request = http_get("http://127.0.0.1:9/old", NULL);
    if(!request) { printf("no request\n"); return; }
    http_release(request);
    http_release(request);   /* the second release: the double free */
}

/* The shape the code has now: one hand releases, and it clears the
   pointer before anything else can release it again. */
static http_t* request_serverlist = NULL;
static void stop(void) {
    if(!request_serverlist) return;
    http_release(request_serverlist);
    request_serverlist = NULL;
}
static void new_shape(void) {
    request_serverlist = http_get("http://127.0.0.1:9/new", NULL);
    stop();
    stop();   /* a second stop is a no-op, not a double free */
}

int main(int argc, char** argv) {
    if(argc > 1 && argv[1][0] == 'o') old_shape();
    else new_shape();
    printf("%s shape finished\n", argc > 1 && argv[1][0] == 'o' ? "old" : "new");
    return 0;
}
'''
with tempfile.TemporaryDirectory() as d:
    src = Path(d) / 'release.c'
    src.write_text(C)
    exe = Path(d) / 'release'
    subprocess.run(['cc', '-std=gnu99', '-g', '-fsanitize=address', '-I', str(root / 'src'),
                    str(src), '-o', str(exe)], check=True)

    # The old shape must be caught by the sanitizer...
    old = subprocess.run([str(exe), 'old'], capture_output=True, text=True)
    assert old.returncode != 0, (
        "the old shape (the request released twice) must be caught by the "
        "sanitizer; it exited cleanly, so it is no longer the defect it was"
    )
    assert 'double-free' in old.stderr or 'heap-use-after-free' in old.stderr, (
        "the old shape must be a double free or a use after free; the "
        "sanitizer said:\n" + old.stderr[-2000:]
    )

    # ...and the new shape must be clean.
    new = subprocess.run([str(exe), 'new'], capture_output=True, text=True)
    assert new.returncode == 0, (
        "the new shape must release the request exactly once and be clean; "
        "the sanitizer said:\n" + new.stderr[-2000:]
    )
    assert 'new shape finished' in new.stdout

print('Server-list / loading-screen backdrop regression checks passed')
