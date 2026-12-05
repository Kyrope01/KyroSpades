"""Compile the real smoke extension parser and check it against the wire spec.

Spec: XRSpades docs/extensions/smoke.md (version 3): extension 0x3F, packet
0x7F, subs 0 (Smoke), 1 (Clear), 2 (Path). Subs 3-9 are dropped until their
phases land.
Run: python3 tests/smoke_ext_test.py
"""
from pathlib import Path
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
# MSYS2 ships no cc executable, only gcc; take whichever the PATH offers.
cc = shutil.which('cc') or shutil.which('gcc')
assert cc, 'no C compiler found: install mingw-w64-ucrt-x86_64-gcc'

harness = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "smoke_ext.h"

/* One sub 0 packet around a smoke the test chooses. */
static size_t put_smoke(uint8_t* p, uint8_t id, uint8_t style, float x, float y,
                        float z, uint8_t radius, uint8_t r, uint8_t g, uint8_t b,
                        uint8_t opacity, uint16_t duration, uint8_t fade, uint8_t flags) {
    size_t n = 0;
    p[n++] = SMOKE_SUB_SMOKE;
    p[n++] = id;
    p[n++] = style;
    memcpy(p + n, &x, 4); n += 4;
    memcpy(p + n, &y, 4); n += 4;
    memcpy(p + n, &z, 4); n += 4;
    p[n++] = radius;
    p[n++] = r; p[n++] = g; p[n++] = b; p[n++] = opacity;
    p[n++] = (uint8_t)(duration & 0xff);
    p[n++] = (uint8_t)(duration >> 8);
    p[n++] = fade;
    p[n++] = flags;
    return n;
}

int main(void) {
    assert(SMOKE_EXT_ID == 0x3F && SMOKE_PACKET_ID == 0x7F);
    assert(SMOKE_IMPLEMENTED_VERSION == 2);

    uint8_t pkt[1024];

    /* Before negotiation nothing is read. */
    size_t n = put_smoke(pkt, 0, SMOKE_STYLE_BLAST, 1.5f, -2.25f, 64.0f, 7,
                         10, 20, 30, 200, 25, 4, 1);
    assert(!smoke_ext_receive(pkt, n) && smoke_ext_count() == 0);
    smoke_ext_set_negotiated(true);
    assert(smoke_ext_negotiated());

    /* Sub 0: every field lands where the spec says. Id 0 is a valid id. */
    assert(smoke_ext_receive(pkt, n) && smoke_ext_count() == 1);
    const struct smoke* s = smoke_ext_get(0);
    assert(s && s->active && s->id == 0 && s->style == SMOKE_STYLE_BLAST);
    assert(s->x == 1.5f && s->y == -2.25f && s->z == 64.0f && s->radius == 7);
    assert(s->red == 10 && s->green == 20 && s->blue == 30 && s->opacity == 200);
    assert(s->seconds_left > 2.49f && s->seconds_left < 2.51f); /* 25 tenths */
    assert(s->fade_seconds > 0.39f && s->fade_seconds < 0.41f); /* 4 tenths */
    assert(s->hiss);                                       /* flags bit 0 */

    /* A resent id replaces the old smoke in place. */
    n = put_smoke(pkt, 0, SMOKE_STYLE_CLOUD, 8.0f, 9.0f, 10.0f, 3, 1, 2, 3, 4, 9, 0, 0);
    assert(smoke_ext_receive(pkt, n) && smoke_ext_count() == 1);
    s = smoke_ext_get(0);
    assert(s->style == SMOKE_STYLE_CLOUD && s->x == 8.0f && !s->hiss);

    /* A short sub 0 is refused and changes nothing. */
    n = put_smoke(pkt, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0);
    assert(!smoke_ext_receive(pkt, n - 1) && smoke_ext_count() == 1);
    assert(smoke_ext_get(0)->x == 8.0f);

    /* A second smoke sorts after the first, by id. */
    n = put_smoke(pkt, 200, SMOKE_STYLE_COLUMN, 0, 0, 0, 1, 0, 0, 0, 0, 2, 0, 0);
    assert(smoke_ext_receive(pkt, n) && smoke_ext_count() == 2);
    assert(smoke_ext_get(0)->id == 0 && smoke_ext_get(1)->id == 200);
    assert(!smoke_ext_get(2) && !smoke_ext_get(-1));

    /* Sub 1: one id goes, then 255 takes every smoke. */
    pkt[0] = SMOKE_SUB_CLEAR; pkt[1] = 200;
    assert(smoke_ext_receive(pkt, 2) && smoke_ext_count() == 1);
    pkt[0] = SMOKE_SUB_CLEAR; pkt[1] = 255;
    assert(smoke_ext_receive(pkt, 2) && smoke_ext_count() == 0);
    assert(!smoke_ext_get(0));

    /* Sub 2: first point absolute, the rest one byte deltas. Extra bytes
       after the last point are tolerated. */
    size_t m = 0;
    pkt[m++] = SMOKE_SUB_PATH;
    pkt[m++] = 5;                     /* id */
    pkt[m++] = 255; pkt[m++] = 128; pkt[m++] = 64;
    pkt[m++] = 3;                     /* count */
    pkt[m++] = 0xe8; pkt[m++] = 0x03; /* x = 1000 */
    pkt[m++] = 0x30; pkt[m++] = 0xf8; /* y = -2000 */
    pkt[m++] = 60;                    /* z */
    pkt[m++] = 2; pkt[m++] = (uint8_t)-1; pkt[m++] = 0;
    pkt[m++] = (uint8_t)-3; pkt[m++] = 4; pkt[m++] = 1;
    pkt[m++] = 0x77;                  /* trailing byte, tolerated */
    assert(smoke_ext_receive(pkt, m) && smoke_ext_path_count() == 1);
    const struct smoke_path* p = smoke_ext_path_get(0);
    assert(p && p->active && p->id == 5 && p->point_count == 3);
    assert(p->red == 255 && p->green == 128 && p->blue == 64);
    assert(p->x[0] == 1000 && p->y[0] == -2000 && p->z[0] == 60);
    assert(p->x[1] == 1002 && p->y[1] == -2001 && p->z[1] == 60);
    assert(p->x[2] == 999 && p->y[2] == -1997 && p->z[2] == 61);
    assert(!smoke_ext_path_get(1));

    /* A short path is refused and the old one stands. */
    assert(!smoke_ext_receive(pkt, m - 5) && smoke_ext_path_count() == 1);
    assert(smoke_ext_path_get(0)->point_count == 3);

    /* A 255-point path fills the cap exactly; one byte short is refused. */
    m = 0;
    pkt[m++] = SMOKE_SUB_PATH;
    pkt[m++] = 8; pkt[m++] = 0; pkt[m++] = 0; pkt[m++] = 0;
    pkt[m++] = 255;
    pkt[m++] = 0; pkt[m++] = 0; pkt[m++] = 0; pkt[m++] = 0; pkt[m++] = 0;
    for(int k = 1; k < 255; ++k) { pkt[m++] = 1; pkt[m++] = 1; pkt[m++] = 1; }
    assert(m == 6 + 5 + 254 * 3 && smoke_ext_receive(pkt, m));
    assert(smoke_ext_path_count() == 2 && smoke_ext_path_get(1)->id == 8);
    assert(smoke_ext_path_get(1)->point_count == 255);
    assert(smoke_ext_path_get(1)->x[254] == 254 && smoke_ext_path_get(1)->z[254] == 254);
    assert(!smoke_ext_receive(pkt, m - 1) && smoke_ext_path_count() == 2);
    assert(smoke_ext_path_get(1)->point_count == 255);
    m = 0;
    pkt[m++] = SMOKE_SUB_PATH;
    pkt[m++] = 8; pkt[m++] = 0; pkt[m++] = 0; pkt[m++] = 0; pkt[m++] = 0;
    assert(smoke_ext_receive(pkt, m) && smoke_ext_path_count() == 1);

    /* An empty point list takes the path away. */
    m = 0;
    pkt[m++] = SMOKE_SUB_PATH;
    pkt[m++] = 5; pkt[m++] = 255; pkt[m++] = 128; pkt[m++] = 64;
    pkt[m++] = 0;
    assert(smoke_ext_receive(pkt, m) && smoke_ext_path_count() == 0);
    assert(!smoke_ext_path_get(0));

    /* Unknown subs are dropped, never fatal: the server sends the boss
       subs 7/8/9 to every client that claims the extension. */
    pkt[0] = 7;
    assert(!smoke_ext_receive(pkt, 8) && smoke_ext_path_count() == 0);

    /* update() ages smokes out; a path stays until replaced. */
    n = put_smoke(pkt, 9, SMOKE_STYLE_GROUND, 0, 0, 0, 1, 0, 0, 0, 0, 5, 0, 0);
    assert(smoke_ext_receive(pkt, n) && smoke_ext_count() == 1);
    smoke_ext_update(0.6f);                     /* 5 tenths = 0.5 s */
    assert(smoke_ext_count() == 0);
    n = put_smoke(pkt, 9, SMOKE_STYLE_GROUND, 0, 0, 0, 1, 0, 0, 0, 0, 50, 0, 0);
    assert(smoke_ext_receive(pkt, n) && smoke_ext_count() == 1);
    smoke_ext_update(1.0f);
    assert(smoke_ext_count() == 1);             /* 5 s, not gone yet */

    /* The state belongs to the connection: a reset drops all of it. */
    smoke_ext_reset_connection();
    assert(!smoke_ext_negotiated() && smoke_ext_count() == 0);
    assert(smoke_ext_path_count() == 0);
    smoke_ext_set_negotiated(true);
    assert(smoke_ext_count() == 0);             /* a re-handshake starts empty */
    puts("Smoke extension packet, path and lifecycle tests passed");
    return 0;
}
'''
with tempfile.TemporaryDirectory() as d:
    c = Path(d) / 'smoke_ext_test.c'
    exe = Path(d) / 'smoke_ext_test'
    c.write_text(harness)
    subprocess.run([cc, '-std=c99', '-Wall', '-Wextra', '-Werror', '-I' + str(root / 'src'),
                    str(c), str(root / 'src/smoke_ext.c'), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

# The dispatch wiring in network.c cannot be compiled here without SDL/GL/ENet,
# so check it structurally, and compile the handler against a stub.
network = (root / 'src/network.c').read_text()
assert '#include "smoke_ext.h"' in network
assert 'smoke_ext_set_negotiated(supports_smoke);' in network
assert 'settings.smoke_extension' in network
assert 'SMOKE_EXT_ID, SMOKE_IMPLEMENTED_VERSION };' in network
assert 'packets[SMOKE_PACKET_ID] = read_PacketSmoke;' in network
assert network.count('smoke_ext_reset_connection();') == network.count('pie_menu_ext_reset_connection();')
handler = network[network.index('static void read_PacketSmoke('):
                  network.index('\n}', network.index('static void read_PacketSmoke(')) + 2]
dispatch = r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
static const uint8_t* got;
static size_t got_len;
static bool smoke_ext_receive(const uint8_t* data, size_t len) { got = data; got_len = len; return true; }
''' + handler + r'''
int main(void) {
    uint8_t payload[] = {0, 1, 2, 3, 4};
    read_PacketSmoke(payload, (int)sizeof payload);
    assert(got == payload && got_len == sizeof payload); /* the packet id is consumed upstream */
    got = NULL;
    read_PacketSmoke(NULL, 5);
    read_PacketSmoke(payload, 0);
    assert(!got);
    puts("Smoke packet dispatch tests passed");
    return 0;
}
'''
with tempfile.TemporaryDirectory() as d:
    c = Path(d) / 'dispatch.c'
    exe = Path(d) / 'dispatch'
    c.write_text(dispatch)
    subprocess.run([cc, '-std=c99', '-Wall', '-Wextra', '-Werror', str(c), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

# The claim is gated by a setting, so a player can leave the extension off
# until rendering exists. The config and build files must carry it.
config_h = (root / 'src/config.h').read_text()
assert 'int smoke_extension;' in config_h
config_c = (root / 'src/config.c').read_text()
assert 'IMPORT_SETTING(settings.smoke_extension,' in config_c
assert 'config_seti("client", "smoke_extension"' in config_c
cmake = (root / 'src/CMakeLists.txt').read_text()
assert 'smoke_ext.c' in cmake
