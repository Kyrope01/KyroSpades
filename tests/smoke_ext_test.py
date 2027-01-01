"""Compile the real smoke extension parser and check it against the wire spec.

Spec: XRSpades docs/extensions/smoke.md (version 3): extension 0x3F, packet
0x7F, subs 0 (Smoke), 1 (Clear), 2 (Path), 3 (Turrets), 4 (TurretShot),
5 (Core), 6 (Store), 7 (BossFull), 8 (BossMove) and 9 (BossDamage,
the shooter's own number handed to the damage numbers).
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

/* The store's word grows the hand's own count of grenades: the symbol
   the parser reaches for, defined here for the link. */
unsigned char local_player_grenades = 3;

/* The wire's own number, told where it landed: the recorder the sub 9
   handler hands the shooter's damage to. */
static int damage_add_calls;
static int damage_add_victim;
static int damage_add_amount;
static float damage_add_x, damage_add_y, damage_add_z;
void damagenumbers_add(int victim_id, int damage, float x, float y, float z) {
    damage_add_calls++;
    damage_add_victim = victim_id;
    damage_add_amount = damage;
    damage_add_x = x;
    damage_add_y = y;
    damage_add_z = z;
}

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
    assert(SMOKE_IMPLEMENTED_VERSION == 3);

    uint8_t pkt[1024];

    /* Before negotiation nothing is read. */
    size_t n = put_smoke(pkt, 0, SMOKE_STYLE_COLUMN, 1.5f, -2.25f, 64.0f, 7,
                         10, 20, 30, 200, 25, 4, 1);
    assert(!smoke_ext_receive(pkt, n) && smoke_ext_count() == 0);
    smoke_ext_set_negotiated(true);
    assert(smoke_ext_negotiated());

    /* Sub 0: every field lands where the spec says. Id 0 is a valid id. */
    assert(smoke_ext_receive(pkt, n) && smoke_ext_count() == 1);
    const struct smoke* s = smoke_ext_get(0);
    assert(s && s->active && s->id == 0 && s->style == SMOKE_STYLE_COLUMN);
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

    /* Unknown subs are dropped, never fatal: the server sends the store
       and boss subs to every client that claims the extension. */
    pkt[0] = 10;
    assert(!smoke_ext_receive(pkt, 8) && smoke_ext_path_count() == 0);

    /* Sub 3: the whole set replaces everything. Ten bytes per gun; id 0
       and levels outside 1..3 name nothing. */
    m = 0;
    pkt[m++] = SMOKE_SUB_TURRETS;
    pkt[m++] = 2;
    pkt[m++] = 7; pkt[m++] = 1;        /* gun 7, level 1 */
    pkt[m++] = 0xd0; pkt[m++] = 0x07; /* x = 2000 */
    pkt[m++] = 0x18; pkt[m++] = 0xfc; /* y = -1000 */
    pkt[m++] = 40;                    /* z */
    pkt[m++] = 1;                     /* locked */
    pkt[m++] = 32;                    /* yaw_pack */
    pkt[m++] = 64;                    /* pitch_pack */
    pkt[m++] = 9; pkt[m++] = 2;       /* gun 9, level 2 */
    pkt[m++] = 0; pkt[m++] = 0; pkt[m++] = 0; pkt[m++] = 0;
    pkt[m++] = 30; pkt[m++] = 0; pkt[m++] = 0; pkt[m++] = 0;
    assert(smoke_ext_receive(pkt, m) && smoke_ext_turret_count() == 2);
    const struct smoke_turret* t = smoke_ext_turret_get(0);
    assert(t && t->active && t->id == 7 && t->level == 1);
    assert(t->x == 2000 && t->y == -1000 && t->z == 40 && t->locked);
    assert(t->yaw_pack == 32 && t->pitch_pack == 64);
    t = smoke_ext_turret_get(1);
    assert(t && t->id == 9 && t->level == 2 && !t->locked);
    assert(!smoke_ext_turret_get(2));

    /* A resent list replaces: gun 9 goes, gun 7 upgrades, and id 0 names
       nothing even at a valid level. */
    m = 0;
    pkt[m++] = SMOKE_SUB_TURRETS;
    pkt[m++] = 2;
    pkt[m++] = 7; pkt[m++] = 3; pkt[m++] = 0; pkt[m++] = 0; pkt[m++] = 0; pkt[m++] = 0;
    pkt[m++] = 40; pkt[m++] = 0; pkt[m++] = 0; pkt[m++] = 0;
    pkt[m++] = 0; pkt[m++] = 9;        /* id 0: never a turret's name */
    pkt[m++] = 0; pkt[m++] = 0; pkt[m++] = 0; pkt[m++] = 0;
    pkt[m++] = 0; pkt[m++] = 0; pkt[m++] = 0; pkt[m++] = 0;
    assert(smoke_ext_receive(pkt, m) && smoke_ext_turret_count() == 1);
    t = smoke_ext_turret_get(0);
    assert(t && t->id == 7 && t->level == 3);

    /* A list truncated inside a gun changes nothing. */
    assert(!smoke_ext_receive(pkt, m - 3) && smoke_ext_turret_count() == 1);
    assert(smoke_ext_turret_get(0)->level == 3);

    /* Count 0 is a whole truth too: none are standing. */
    m = 0;
    pkt[m++] = SMOKE_SUB_TURRETS;
    pkt[m++] = 0;
    assert(smoke_ext_receive(pkt, m) && smoke_ext_turret_count() == 0);

    /* Sub 4: the shots queue in order and drain oldest first. */
    pkt[0] = SMOKE_SUB_TURRET_SHOT; pkt[1] = 5;
    assert(smoke_ext_receive(pkt, 2));
    pkt[1] = 6;
    assert(smoke_ext_receive(pkt, 2));
    uint8_t sid = 0;
    assert(smoke_ext_shot_pop(&sid) && sid == 5);
    assert(smoke_ext_shot_pop(&sid) && sid == 6);
    assert(!smoke_ext_shot_pop(&sid));
    assert(!smoke_ext_receive(pkt, 1)); /* a short shot is refused */

    /* Sub 5: the core's cell, wire units; nothing before the first one. */
    int16_t cx = 0, cy = 0, cz = 0;
    assert(!smoke_ext_core(&cx, &cy, &cz));
    pkt[0] = SMOKE_SUB_CORE;
    pkt[1] = 0xe8; pkt[2] = 0x03; /* x = 1000 */
    pkt[3] = 0x30; pkt[4] = 0xf8; /* y = -2000 */
    pkt[5] = 33;
    assert(smoke_ext_receive(pkt, 6));
    assert(smoke_ext_core(&cx, &cy, &cz) && cx == 1000 && cy == -2000 && cz == 33);
    assert(!smoke_ext_receive(pkt, 5)); /* short: refused */
    assert(smoke_ext_core(&cx, &cy, &cz) && cx == 1000); /* the core stands */

    /* Sub 7: the boss whole. Two balls; the set replaces the list and
       a short ball is refused whole, leaving the standing set alone. */
    m = 0;
    pkt[m++] = SMOKE_SUB_BOSS_FULL;
    pkt[m++] = 2;
    pkt[m++] = 3;                 /* id 3 */
    pkt[m++] = 32; pkt[m++] = 0;  /* x: 32 eighths = 4 blocks */
    pkt[m++] = 16; pkt[m++] = 0;  /* y: 16 eighths = 2 blocks */
    pkt[m++] = 24;                /* z: 24 quarters = 6 blocks */
    pkt[m++] = 32;                /* yaw: pack 32 = -pi/2 */
    pkt[m++] = 8;                 /* roll: pack 8 = 0.25 rad/s */
    pkt[m++] = 0x02;              /* fury, no chase */
    pkt[m++] = 50; pkt[m++] = 0; /* hp */
    pkt[m++] = 50; pkt[m++] = 0; /* hp_max */
    pkt[m++] = 1;                 /* one piece */
    pkt[m++] = 0x40;              /* variant 4, part 0 (Torso), dead */
    pkt[m++] = 64;                /* theta: pack 64 = pi/2 */
    pkt[m++] = 127;               /* phi: about the equator */
    pkt[m++] = 128;               /* orient: pack 128 = pi */
    pkt[m++] = 7;                 /* id 7, all zero, no pieces */
    for(int f = 0; f < 13; ++f) pkt[m++] = 0;
    assert(smoke_ext_receive(pkt, m));
    assert(smoke_ext_boss_count() == 2);
    const struct smoke_boss* boss = smoke_ext_boss_get(0);
    assert(boss && boss->id == 3);
    assert(boss->x == 4.0f && boss->y == 2.0f && boss->z == 6.0f);
    assert(boss->omega == 0.25f && boss->fury && !boss->chase);
    assert(boss->hp == 50 && boss->hp_max == 50);
    assert(boss->piece_count == 1);
    assert(boss->pieces[0].variant == 4 && boss->pieces[0].part == 0);
    assert(!boss->pieces[0].alive);
    assert(smoke_ext_boss_get(1)->id == 7);
    assert(smoke_ext_boss_get(2) == NULL);
    pkt[0] = SMOKE_SUB_BOSS_FULL;
    assert(!smoke_ext_receive(pkt, 3)); /* short: refused whole */
    assert(smoke_ext_boss_count() == 2);

    /* Sub 8: the moves, ten bytes a ball. A move for a ball the last
       full sub did not name waits for the refresh that will. */
    m = 0;
    pkt[m++] = SMOKE_SUB_BOSS_MOVE;
    pkt[m++] = 2;
    pkt[m++] = 3;                 /* ball 3 moves to x 8, z 2, hp 40 */
    pkt[m++] = 64; pkt[m++] = 0;  /* x: 64 eighths = 8 blocks */
    pkt[m++] = 0; pkt[m++] = 0;
    pkt[m++] = 8;                 /* z: 8 quarters = 2 blocks */
    pkt[m++] = 0; pkt[m++] = 0; pkt[m++] = 0;
    pkt[m++] = 40; pkt[m++] = 0;  /* hp */
    pkt[m++] = 9;                 /* never named: shelved, not fatal */
    for(int f = 0; f < 10; ++f) pkt[m++] = 0;
    assert(smoke_ext_receive(pkt, m));
    assert(smoke_ext_boss_count() == 2);
    assert(smoke_ext_boss_get(0)->x == 8.0f && smoke_ext_boss_get(0)->z == 2.0f);
    assert(smoke_ext_boss_get(0)->hp == 40);
    pkt[0] = SMOKE_SUB_BOSS_MOVE;
    assert(!smoke_ext_receive(pkt, 5)); /* short: refused */
    assert(smoke_ext_boss_get(0)->x == 8.0f);

    /* Sub 9: the shooter's own number, eight bytes, handed whole to
       the damage numbers under the ball's own key. */
    pkt[0] = SMOKE_SUB_BOSS_DAMAGE;
    for(int f = 1; f <= 8; ++f) pkt[f] = 0;
    pkt[1] = 3;                 /* ball 3 */
    pkt[2] = 232;               /* damage 232 */
    damage_add_calls = 0;
    assert(smoke_ext_receive(pkt, 9));
    assert(damage_add_calls == 1);
    assert(damage_add_victim == 0x100 + 3 && damage_add_amount == 232);
    assert(damage_add_x == 0.0f && damage_add_y == 0.0f && damage_add_z == 0.0f);
    assert(!smoke_ext_receive(pkt, 8)); /* short: refused */
    assert(damage_add_calls == 1);       /* the short word drew nothing */
    assert(smoke_ext_boss_get(0)->x == 8.0f);

    /* A count of 0 is a valid whole wipe. */
    pkt[0] = SMOKE_SUB_BOSS_FULL; pkt[1] = 0;
    assert(smoke_ext_receive(pkt, 2));
    assert(smoke_ext_boss_count() == 0);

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
    assert(smoke_ext_turret_count() == 0);
    assert(smoke_ext_boss_count() == 0);
    assert(!smoke_ext_shot_pop(&sid));
    assert(!smoke_ext_core(&cx, &cy, &cz));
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

# The claim is gated by a setting, so a player can leave the extension off.
# The mode's whole wire rides the claim, so the default and the fresh
# config template both ship it on; only an explicit zero keeps it off.
config_h = (root / 'src/config.h').read_text()
assert 'int smoke_extension;' in config_h
config_c = (root / 'src/config.c').read_text()
assert 'IMPORT_SETTING(settings.smoke_extension,' in config_c
assert 'config_seti("client", "smoke_extension"' in config_c
assert '.smoke_extension = 1' in config_c
config_ini = (root / 'resources/config.ini').read_text()
assert 'smoke_extension' in config_ini
cmake = (root / 'src/CMakeLists.txt').read_text()
assert 'smoke_ext.c' in cmake


# P1b: rendering. smoke_ext_render.c turns the parsed state into puffs and
# trail knots; compile it with the real puffs against stub headers, then check
# that a packet does what it does in XRSpades: each style's rate, motion and
# life, ids, blasts, the hiss, Clear, Map Start, and the paths.
with tempfile.TemporaryDirectory() as d:
    stub = Path(d) / 'stub'
    stub.mkdir()
    (stub / 'particle.h').write_text(
        '#ifndef PARTICLE_H\n#define PARTICLE_H\n'
        'void particle_create_crumb(unsigned int color, float x, float y, float z, float size);\n'
        'void particle_clear_crumbs(void);\n'
        '#endif\n')
    (stub / 'common.h').write_text(
        '#ifndef COMMON_H\n#define COMMON_H\n'
        '#define rgb(r, g, b) (((unsigned)(b) << 16) | ((unsigned)(g) << 8) | (unsigned)(r))\n'
        '#endif\n')
    # its own copy, so that it finds the stub map.h and not the one beside it
    shutil.copy(root / 'src/smoke_puff.c', stub)
    (stub / 'map.h').write_text('#include <stdbool.h>\nbool map_isair(int x, int y, int z);\n')
    harness = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "smoke_ext.h"
#include "smoke_puff.h"
#include "common.h"
#include <math.h>

/* The store's word grows the hand's own count of grenades: the symbol
   the parser reaches for, defined here for the link. */
unsigned char local_player_grenades = 3;

/* The wire's own number, told where it landed: the recorder the sub 9
   handler hands the shooter's damage to. */
static int damage_add_calls;
static int damage_add_victim;
static int damage_add_amount;
static float damage_add_x, damage_add_y, damage_add_z;
void damagenumbers_add(int victim_id, int damage, float x, float y, float z) {
    damage_add_calls++;
    damage_add_victim = victim_id;
    damage_add_amount = damage;
    damage_add_x = x;
    damage_add_y = y;
    damage_add_z = z;
}

/* Solid ground under y = 0, and what the speakers and lights were asked. */
bool map_isair(int x, int y, int z) { (void)x; (void)z; return y >= 0; }
static int hisses, booms;
static float boom_x, boom_y, boom_z;
void smoke_puff_hiss(float x, float y, float z) { (void)x; (void)y; (void)z; hisses++; }
void smoke_puff_blast_effects(float x, float y, float z) {
    booms++; boom_x = x; boom_y = y; boom_z = z;
}

/* The crumb recorder: the trail's knots, their places in order. */
static int crumbs_total;
static int crumb_n;
static float crumb_x[64], crumb_y[64], crumb_z[64];
static unsigned last_crumb_color;
static float last_crumb_x, last_crumb_y, last_crumb_z, last_crumb_size;

void particle_create_crumb(unsigned int color, float x, float y, float z, float size) {
    crumbs_total++;
    if(crumb_n < 64) {
        crumb_x[crumb_n] = x; crumb_y[crumb_n] = y; crumb_z[crumb_n] = z; crumb_n++;
    }
    last_crumb_color = color; last_crumb_x = x; last_crumb_y = y;
    last_crumb_z = z; last_crumb_size = size;
}

static int clear_calls;
void particle_clear_crumbs(void) {
    clear_calls++;
    crumbs_total = 0;
    crumb_n = 0;
}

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

#define STEP (1.0F / 60.0F)
static uint8_t pkt[1024];

static void steps(int n) { while(n-- > 0) smoke_ext_render(STEP); }

static void fresh(void) {
    smoke_ext_reset_connection();
    smoke_ext_set_negotiated(true);
    smoke_ext_render(0.0F);
    hisses = booms = 0;
    assert(smoke_ext_count() == 0 && smoke_puff_count() == 0);
}

static void send(uint8_t id, uint8_t style, uint8_t radius, uint16_t tenths, uint8_t fade, uint8_t flags) {
    size_t n = put_smoke(pkt, id, style, 10.5F, 20.25F, 24.0F, radius, 255, 128, 0, 200,
                         tenths, fade, flags);
    assert(smoke_ext_receive(pkt, n));
}

static void clear(uint8_t id) {
    pkt[0] = SMOKE_SUB_CLEAR; pkt[1] = id;
    assert(smoke_ext_receive(pkt, 2));
}

static int near(float a, float b) { return fabsf(a - b) < 0.02F; }

int main(void) {
    smoke_ext_render(1.0F);
    assert(smoke_puff_count() == 0);

    /* How many puffs one second of each style has made, at the radius where
       a cloud is a grenade's: the intervals are 0.025, 0.07, 0.05, 0.03 s. */
    static const int per_second[] = {40, 14, 20};
    for(int style = 0; style < 3; ++style) {
        fresh();
        send(1, (uint8_t)style, 5, 600, 20, 0);
        steps(1);
        assert(smoke_puff_count() >= 1); /* the first one at once */
        steps(59);
        assert(abs(smoke_puff_count() - per_second[style]) <= 1);
        for(int i = 0; i < smoke_puff_count(); ++i) {
            const struct smoke_puff* p = smoke_puff_get(i);
            assert(near(p->red, 1.0F) && near(p->green, 0.502F) && p->blue == 0.0F && near(p->alpha, 0.784F));
            assert(p->look == SMOKE_PUFF_SOFT && p->life >= 8.0F && p->life <= 8.5F);
            assert(near(p->fade_in, 0.25F) && near(p->fade_out, 2.01F));
        }
    }

    /* A small cloud puffs less often, a wide one more: by its area, to a
       hundred a second at most. */
    fresh(); send(1, SMOKE_STYLE_CLOUD, 1, 600, 0, 0); steps(60);
    assert(smoke_puff_count() == 2);
    fresh(); send(1, SMOKE_STYLE_CLOUD, 20, 600, 0, 0); steps(60);
    assert(abs(smoke_puff_count() - 100) <= 1);

    /* Wire (10.5, 20.25, 24) is client (10.5, 40, 20.25). A column of radius 1
       starts on its spot and shoots up 7 to 12 blocks a second. */
    fresh(); send(1, SMOKE_STYLE_COLUMN, 1, 1, 2, 0); steps(1);
    assert(smoke_puff_count() == 1);
    const struct smoke_puff* p = smoke_puff_get(0);
    assert(fabsf(p->x - 10.5F) <= 0.15F && fabsf(p->z - 20.25F) <= 0.15F && p->y <= 40.0F && p->y >= 39.6F);
    assert(p->vy >= 7.0F && p->vy <= 12.0F && fabsf(p->vx) <= 0.3F);
    assert(p->radius >= 0.54F && p->radius <= 0.84F);
    assert(p->life >= 0.5F && p->life <= 1.0F); /* short smokes leave short puffs */
    const float from = p->y, speed = p->vy;
    steps(1);
    assert(near(smoke_puff_get(0)->y, from + speed * STEP)); /* no gravity */

    /* Ground smoke stays down; a cloud swells. */
    fresh(); send(1, SMOKE_STYLE_GROUND, 5, 600, 0, 0); steps(60);
    for(int i = 0; i < smoke_puff_count(); ++i) assert(fabsf(smoke_puff_get(i)->vy) < 0.1F);
    fresh(); send(1, SMOKE_STYLE_CLOUD, 5, 1, 50, 0); steps(1);
    const float small = smoke_puff_get(0)->radius;
    steps(60);
    assert(smoke_puff_get(0)->radius > small + 0.3F);

    /* Opacity stays the puff's own, never fewer puffs, and a smoke runs at
       full rate to its last second: the fade comes after it. */
    fresh(); send(1, SMOKE_STYLE_GROUND, 5, 20, 20, 0); steps(119);
    assert(abs(smoke_puff_count() - 40) <= 1);
    steps(300);
    assert(smoke_ext_count() == 0 && smoke_puff_count() == 0);

    /* A spray is drops that fall, bounce and are soon gone. */
    fresh(); send(1, SMOKE_STYLE_SPRAY, 5, 600, 0, 0); steps(60);
    assert(smoke_puff_count() > 15 && smoke_puff_count() < 30);
    int falling = 0;
    for(int i = 0; i < smoke_puff_count(); ++i) {
        assert(smoke_puff_get(i)->look == SMOKE_PUFF_DROP && smoke_puff_get(i)->life <= 0.85F);
        falling += smoke_puff_get(i)->vy < 0.0F;
    }
    assert(falling > 0);
    smoke_puff_clear();
    smoke_puff_add(&(struct smoke_puff) {.y = 0.1F, .vy = -12.0F, .gravity = 1.0F, .damp = 1.0F,
        .growth_damp = 1.0F, .radius = 0.4F, .life = 1.0F, .look = SMOKE_PUFF_DROP});
    smoke_puff_update(STEP);
    assert(smoke_puff_get(0)->vy > 0.0F && smoke_puff_get(0)->y >= 0.0F);

    /* A blast goes off once, whatever its duration, and even in one long step. */
    fresh(); send(3, SMOKE_STYLE_BLAST, 4, 1, 2, 0);
    smoke_ext_render(0.5F);
    assert(booms == 1 && smoke_puff_count() == 14);
    assert(boom_x == 10.5F && boom_y == 40.0F && boom_z == 20.25F);
    fresh(); send(3, SMOKE_STYLE_BLAST, 4, 80, 2, 0); steps(300);
    assert(booms == 1 && smoke_puff_count() == 0);

    /* A blast neither stops nor replaces the smoke of the same id. */
    fresh(); send(3, SMOKE_STYLE_COLUMN, 5, 600, 0, 0); send(3, SMOKE_STYLE_BLAST, 4, 1, 0, 0);
    steps(30);
    assert(booms == 1 && smoke_ext_count() == 1 && smoke_ext_get(0)->style == SMOKE_STYLE_COLUMN);

    /* Id 255 names nothing: every one of them is its own smoke. */
    fresh();
    for(int i = 0; i < 40; ++i) send(SMOKE_ID_NONE, SMOKE_STYLE_COLUMN, 1, 1, 2, 0);
    steps(1);
    assert(smoke_ext_count() == 40 && smoke_puff_count() == 40);
    fresh();
    for(int i = 0; i < 1000; ++i) send(SMOKE_ID_NONE, SMOKE_STYLE_COLUMN, 1, 600, 2, 0);
    assert(smoke_ext_count() == SMOKE_ANONYMOUS_MAX);

    /* Any other id is one smoke: sent again, it starts over in place. */
    fresh(); send(7, SMOKE_STYLE_COLUMN, 1, 600, 0, 0); steps(1);
    send(7, SMOKE_STYLE_COLUMN, 1, 600, 0, 0); steps(1);
    assert(smoke_ext_count() == 1 && smoke_puff_count() == 2);

    /* Clear ends the smoke, and what is in the air fades by itself. */
    clear(7);
    assert(smoke_ext_count() == 0);
    const int in_air = smoke_puff_count();
    steps(5);
    assert(smoke_puff_count() == in_air);

    /* Map Start takes the smokes, the puffs and the paths at once, and the
       server is still one that speaks the extension. */
    send(7, SMOKE_STYLE_COLUMN, 1, 600, 0, 0); send(SMOKE_ID_NONE, SMOKE_STYLE_CLOUD, 1, 600, 0, 0); steps(5);
    smoke_ext_reset_map();
    assert(smoke_ext_count() == 0 && smoke_ext_path_count() == 0 && smoke_ext_negotiated());
    steps(1);
    assert(smoke_puff_count() == 0);

    /* The hiss: at once, then again before the sound runs out. */
    fresh(); send(1, SMOKE_STYLE_GROUND, 5, 200, 0, 1); steps(1);
    assert(hisses == 1);
    steps(8 * 60); assert(hisses == 1);
    steps(60); assert(hisses == 2);
    fresh(); send(1, SMOKE_STYLE_GROUND, 5, 200, 0, 0); steps(60);
    assert(hisses == 0);

    /* Never past the limit, and a place that is no number is refused. */
    fresh();
    for(int i = 0; i < SMOKE_PUFF_MAX + 50; ++i)
        smoke_puff_add(&(struct smoke_puff) {.life = 5.0F});
    assert(smoke_puff_count() == SMOKE_PUFF_MAX);
    size_t bad = put_smoke(pkt, 1, 0, NAN, 0.0F, 0.0F, 5, 1, 1, 1, 255, 10, 0, 0);
    assert(!smoke_ext_receive(pkt, bad));

    fresh();
    crumbs_total = clear_calls = 0;

    /* A 3-point path stands as knots on its line: a knot every 2
       blocks walked along the way, both ends anchored - wire (x, y, z)
       is client (x, 64 - z, y), the cube standing on the face. */
    size_t m = 0;
    pkt[m++] = SMOKE_SUB_PATH;
    pkt[m++] = 5; pkt[m++] = 255; pkt[m++] = 128; pkt[m++] = 64;
    pkt[m++] = 3;
    pkt[m++] = 0xe8; pkt[m++] = 0x03; /* x = 1000 */
    pkt[m++] = 0x30; pkt[m++] = 0xf8; /* y = -2000 */
    pkt[m++] = 60;                    /* z */
    pkt[m++] = 2; pkt[m++] = (uint8_t)-1; pkt[m++] = 0;
    pkt[m++] = (uint8_t)-3; pkt[m++] = 4; pkt[m++] = 1;
    assert(smoke_ext_receive(pkt, m));
    smoke_ext_render(1.0F);
    assert(crumbs_total == 5 && smoke_puff_count() == 0); /* a knot every 2 blocks, never puffs */
    assert(clear_calls == 1);                /* the redraw clears before it draws */
    const float girth5 = 1.0F + (((5 * 7) % 13) - 6) * (1.0F / 60.0F);
    assert(crumb_x[0] == 1000.0F && crumb_y[0] == 4.0F + 0.4F * girth5 * 0.5F && crumb_z[0] == -2000.0F);
    assert(last_crumb_color == rgb(255, 128, 64) && last_crumb_size == 0.4F * girth5);
    assert(last_crumb_x == 999.0F && last_crumb_y == 3.0F + 0.4F * girth5 * 0.5F && last_crumb_z == -1997.0F);
    /* the knots between the ends: the line walked at a 2-block spacing */
    assert(fabsf(crumb_x[1] - 1001.788854F) < 0.01F);
    assert(crumb_y[1] == 4.0F + 0.4F * girth5 * 0.5F && fabsf(crumb_z[1] + 2000.894427F) < 0.01F);
    assert(fabsf(crumb_x[2] - 1000.962193F) < 0.01F);
    assert(fabsf(crumb_y[2] - 3.864064F) < 0.01F);
    assert(fabsf(crumb_z[2] + 1999.616258F) < 0.01F);
    assert(fabsf(crumb_x[3] - 999.785497F) < 0.01F);
    assert(fabsf(crumb_y[3] - 3.471832F) < 0.01F);
    assert(fabsf(crumb_z[3] + 1998.047329F) < 0.01F);
    smoke_ext_render(1.0F); /* the way walks: redrawn at the next phase */
    assert(clear_calls == 2 && crumbs_total == 5);
    /* the phase after one second of the clock: every knot slid one gap
       along, the door re-anchored, the head still marked */
    const float drum5 = 1.0F + 0.13F * sinf(2.399F * 5.0F);
    const float slide5 = fmodf(1.0F * 1.0F * drum5, 1.0F) * 2.0F;
    const float t1 = slide5 / sqrtf(5.0F);
    assert(fabsf(crumb_x[0] - (1000.0F + 2.0F * t1)) < 0.01F);
    assert(crumb_y[0] == 4.0F + 0.4F * girth5 * 0.5F);
    assert(fabsf(crumb_z[0] - (-2000.0F - t1)) < 0.01F);
    const float t2 = (slide5 + 2.0F - sqrtf(5.0F)) / sqrtf(26.0F);
    assert(fabsf(crumb_x[1] - (1002.0F - 3.0F * t2)) < 0.01F);
    assert(fabsf(crumb_y[1] - (4.0F - t2 + 0.4F * girth5 * 0.5F)) < 0.01F);
    assert(fabsf(crumb_z[1] - (-2001.0F + 4.0F * t2)) < 0.01F);
    const float t3 = (slide5 + 4.0F - sqrtf(5.0F)) / sqrtf(26.0F);
    assert(fabsf(crumb_x[2] - (1002.0F - 3.0F * t3)) < 0.01F);
    assert(fabsf(crumb_y[2] - (4.0F - t3 + 0.4F * girth5 * 0.5F)) < 0.01F);
    assert(fabsf(crumb_z[2] - (-2001.0F + 4.0F * t3)) < 0.01F);
    assert(crumb_x[3] == 1000.0F && crumb_y[3] == 4.0F + 0.4F * girth5 * 0.5F && crumb_z[3] == -2000.0F);
    assert(last_crumb_x == 999.0F && last_crumb_y == 3.0F + 0.4F * girth5 * 0.5F && last_crumb_z == -1997.0F);

    /* An empty path takes every knot with it. */
    m = 0;
    pkt[m++] = SMOKE_SUB_PATH;
    pkt[m++] = 5; pkt[m++] = 255; pkt[m++] = 128; pkt[m++] = 64;
    pkt[m++] = 0;
    assert(smoke_ext_receive(pkt, m) && smoke_ext_path_count() == 0);
    smoke_ext_render(1.0F);
    assert(clear_calls == 3 && crumbs_total == 0);

    puts("Smoke render emission tests passed");
    return 0;
}
'''
    c = Path(d) / 'render_test.c'
    exe = Path(d) / 'render_test'
    c.write_text(harness)
    subprocess.run([cc, '-std=c99', '-Wall', '-Wextra', '-Werror',
                    '-I' + str(stub), '-I' + str(root / 'src'),
                    str(c), str(root / 'src/smoke_ext.c'), str(root / 'src/smoke_ext_render.c'),
                    str(stub / 'smoke_puff.c'), '-lm', '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

# The renderer is wired into the frame the same way the parser is: the build
# file, the frame loop and the particle system must all carry their part.
cmake2 = (root / 'src/CMakeLists.txt').read_text()
assert 'smoke_ext_render.c smoke_puff.c smoke_puff_render.c' in cmake2
main_c = (root / 'src/main.c').read_text()
assert '#include "smoke_ext.h"' in main_c
assert 'smoke_ext_render(PHYSICS_STEP_TIME);' in main_c
particle_h = (root / 'src/particle.h').read_text()
particle_c = (root / 'src/particle.c').read_text()
assert particle_c.count('type == 251') == 5  # 4 sites plus the crumb remover's own test
assert particle_c.count('(p->type == 251) ? 1.0e9F') == 2
assert particle_c.count('(p->type == 250) ? 0.2F') == 2
assert 'void particle_create_flash' in particle_c
assert 'void particle_clear_crumbs' in particle_c
render_src = (root / 'src/smoke_ext_render.c').read_text()
assert 'particle_create_crumb' in render_src
assert 'particle_clear_crumbs' in render_src
assert '0.4f' in render_src
assert '64.0f - (float)p->z[j]' in render_src
assert 'const float spacing = 2.0f;' in render_src
assert 'sqrtf' in render_src
assert 'path_knot' in render_src
assert 'TRAIL_FLOW' in render_src
assert 'TRAIL_CRUMB_MAX' in render_src
assert 'fmodf(trail_clock * TRAIL_FLOW * drum, 1.0f) * spacing' in render_src
assert '0.13f * sinf(2.399f' in render_src
assert (root / 'src/smoke_ext.h').read_text().count('smoke_ext_render') == 1


# P2: the turrets. smoke_ext_turrets.c aims the heads, seats the models
# on the pillar blocks and fires the show; compile it against stub
# headers and recorders, then check the seat, the aim and the shot.
with tempfile.TemporaryDirectory() as d:
    stub = Path(d) / 'stub'
    stub.mkdir()
    (stub / 'particle.h').write_text(
        '#ifndef PARTICLE_H\n#define PARTICLE_H\n'
        'void particle_create_flash(unsigned int color, float x, float y, float z, float size, int amount);\n'
        '#endif\n')
    (stub / 'common.h').write_text(
        '#ifndef COMMON_H\n#define COMMON_H\n'
        '#define rgb(r, g, b) (((unsigned)(b) << 16) | ((unsigned)(g) << 8) | (unsigned)(r))\n'
        '#endif\n')
    (stub / 'map.h').write_text(
        '#ifndef MAP_H\n#define MAP_H\n'
        '#include <stdbool.h>\n'
        'int map_object_visible(float x, float y, float z);\n'
        'bool map_isair(int x, int y, int z);\n'
        'void map_set(int x, int y, int z, unsigned int color);\n'
        'unsigned map_generation(void);\n'
        '#endif\n')
    (stub / 'matrix.h').write_text(
        '#ifndef MATRIX_H\n#define MATRIX_H\n'
        'typedef float mat4[16];\n'
        'extern mat4 matrix_model;\n'
        'void matrix_push(mat4 m);\n'
        'void matrix_pop(mat4 m);\n'
        'void matrix_translate(mat4 m, float x, float y, float z);\n'
        'void matrix_rotate(mat4 m, float angle, float x, float y, float z);\n'
        'void matrix_pointAt(mat4 m, float dx, float dy, float dz);\n'
        'void matrix_upload(void);\n'
        'void matrix_scale3(mat4 m, float s);\n'
        '#endif\n')
    (stub / 'model.h').write_text(
        '#ifndef MODEL_H\n#define MODEL_H\n'
        'struct kv6_t { unsigned short xsiz, ysiz, zsiz; float xpiv, ypiv, zpiv; float scale; int voxel_count; };\n'
        'int kv6_reload(struct kv6_t* kv6, const char* path, float orig_scale);\n'
        'void kv6_render(struct kv6_t* kv6, unsigned char team);\n'
        'void kv6_calclight(int x, int y, int z);\n'
        '#endif\n')
    (stub / 'tracer.h').write_text(
        '#ifndef TRACER_H\n#define TRACER_H\n'
        'void tracer_add(int type, float x, float y, float z, float dx, float dy, float dz);\n'
        '#endif\n')
    (stub / 'chunk.h').write_text(
        '#ifndef CHUNK_H\n#define CHUNK_H\n'
        '#include <stdbool.h>\n'
        'void chunk_set_cell_hidden(int x, int y, int z, bool hidden);\n'
        'void chunk_refile_cell(int x, int y, int z);\n'
        '#endif\n')
    harness = r'''
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "smoke_ext.h"
#include "common.h"
#include "map.h"
#include "matrix.h"
#include "model.h"
#include "sound.h"
#include "tracer.h"

/* The store's word grows the hand's own count of grenades: the symbol
   the parser reaches for, defined here for the link. */
unsigned char local_player_grenades = 3;

/* The wire's own number, told where it landed: the recorder the sub 9
   handler hands the shooter's damage to. */
static int damage_add_calls;
static int damage_add_victim;
static int damage_add_amount;
static float damage_add_x, damage_add_y, damage_add_z;
void damagenumbers_add(int victim_id, int damage, float x, float y, float z) {
    damage_add_calls++;
    damage_add_victim = victim_id;
    damage_add_amount = damage;
    damage_add_x = x;
    damage_add_y = y;
    damage_add_z = z;
}

/* The recorders stand in for the engine: the transforms remember their
   arguments, kv6_render snapshots each model and the seat it drew at. */
mat4 matrix_model;
static int pushes, pops;
static float last_tx, last_ty, last_tz;
static float last_ax, last_ay, last_az;
static float last_rot;
void matrix_push(mat4 m) { (void)m; pushes++; }
void matrix_pop(mat4 m) { (void)m; pops++; }
void matrix_translate(mat4 m, float x, float y, float z) { (void)m; last_tx = x; last_ty = y; last_tz = z; }
void matrix_rotate(mat4 m, float angle, float x, float y, float z) { (void)m; (void)x; (void)y; (void)z; last_rot = angle; }
void matrix_pointAt(mat4 m, float x, float y, float z) { (void)m; last_ax = x; last_ay = y; last_az = z; }
void matrix_upload(void) {}
void matrix_scale3(mat4 m, float s) { (void)m; (void)s; }
int map_object_visible(float x, float y, float z) { (void)x; (void)y; (void)z; return 1; }
bool map_isair(int x, int y, int z) { (void)x; (void)y; (void)z; return true; }

/* The sound recorders: the loads counted with the last name, the
   plays' seats, and the tick's volume. */
static int sound_load_calls;
static char sound_load_last[64];
static int sound_create_calls;
static struct Sound_wav* sound_create_last;
static float snd_x, snd_y, snd_z;
static int tick_calls;
static float tick_vol, tick_x, tick_y, tick_z;
void sound_load(struct Sound_wav* w, char* name, float min, float max) {
    (void)w; (void)min; (void)max;
    sound_load_calls++;
    snprintf(sound_load_last, sizeof(sound_load_last), "%s", name);
}
void sound_create(enum sound_space option, struct Sound_wav* w, float x, float y, float z) {
    (void)option;
    sound_create_calls++;
    sound_create_last = w;
    snd_x = x; snd_y = y; snd_z = z;
}
void sound_create_volume(enum sound_space option, struct Sound_wav* w, float x, float y, float z, float vol) {
    (void)option; (void)w;
    tick_calls++;
    tick_vol = vol;
    tick_x = x; tick_y = y; tick_z = z;
}

static int reloads;
int kv6_reload(struct kv6_t* kv6, const char* path, float orig_scale) {
    (void)path;
    reloads++;
    kv6->xsiz = 12; kv6->ysiz = 24; kv6->zsiz = 20;
    kv6->scale = orig_scale; kv6->voxel_count = 500;
    kv6->xpiv = 6.0F; kv6->ypiv = 12.0F; kv6->zpiv = 10.0F; /* a centred pivot */
    return 0;
}
static int render_calls;
static struct kv6_t* render_model[16];
static float render_x[16], render_y[16], render_z[16];
void kv6_render(struct kv6_t* kv6, unsigned char team) {
    (void)team;
    assert(render_calls < 16);
    render_model[render_calls] = kv6;
    render_x[render_calls] = last_tx;
    render_y[render_calls] = last_ty;
    render_z[render_calls] = last_tz;
    render_calls++;
}
void kv6_calclight(int x, int y, int z) { (void)x; (void)y; (void)z; }

static int flashes;
static unsigned flash_color;
static float flash_x[8], flash_y[8], flash_z[8], flash_size[8];
void particle_create_flash(unsigned int color, float x, float y, float z, float size, int amount) {
    flash_color = color;
    for(int k = 0; k < amount && flashes < 8; ++k) {
        flash_x[flashes] = x; flash_y[flashes] = y; flash_z[flashes] = z;
        flash_size[flashes] = size; flashes++;
    }
}
static int tracers;
static int tracer_type;
static float tracer_x, tracer_y, tracer_z, tracer_dx, tracer_dy, tracer_dz;
void tracer_add(int type, float x, float y, float z, float dx, float dy, float dz) {
    tracers++; tracer_type = type;
    tracer_x = x; tracer_y = y; tracer_z = z;
    tracer_dx = dx; tracer_dy = dy; tracer_dz = dz;
}

/* The hidden-cell recorder: the pillar blocks the terrain mesh drops. */
static int hide_calls;
static int hide_x[32], hide_y[32], hide_z[32];
static bool hide_on[32];
void chunk_set_cell_hidden(int x, int y, int z, bool on) {
    assert(hide_calls < 32);
    hide_x[hide_calls] = x; hide_y[hide_calls] = y;
    hide_z[hide_calls] = z; hide_on[hide_calls] = on;
    hide_calls++;
}

static int refile_calls;
void chunk_refile_cell(int x, int y, int z) {
    (void)x;
    (void)y;
    (void)z;
    refile_calls++;
}

/* The map's own word for the pillar: the wire sets the cells solid
   itself, and a gun the list stops naming gives them back as air. */
static int map_set_calls;
static int map_x[32], map_y[32], map_z[32];
static unsigned int map_color[32];
void map_set(int x, int y, int z, unsigned int color) {
    assert(map_set_calls < 32);
    map_x[map_set_calls] = x;
    map_y[map_set_calls] = y;
    map_z[map_set_calls] = z;
    map_color[map_set_calls] = color;
    map_set_calls++;
}

/* The map's generation: a new map carries no pillar of ours. */
static unsigned map_gen = 1;
unsigned map_generation(void) { return map_gen; }

int main(void) {
    uint8_t pkt[1024];

    /* Unnegotiated: nothing draws, nothing fires. */
    smoke_ext_turrets_update(0.5F);
    smoke_ext_turrets_render();
    assert(render_calls == 0 && flashes == 0 && tracers == 0);
    /* The sounds load once, before any gun is even named: the twelve
       fire samples, the tick, then the two shell drops, whose second
       name lands last. */
    assert(sound_load_calls == 15);
    assert(strcmp(sound_load_last, "wav/misc/ShellDrop2.wav") == 0);
    smoke_ext_set_negotiated(true);

    /* One gun, level 1, wire (2000, -1000, 40): the ground face under
       the pillar sits at client y 63 - 40. The base's canvas bottom
       lands there (zpiv * scale = 1.0 up) and the head rides one base
       height above it less the manual seat (20 * 0.1 - 0.1 = 1.9). */
    size_t m = 0;
    pkt[m++] = SMOKE_SUB_TURRETS;
    pkt[m++] = 1;
    pkt[m++] = 7; pkt[m++] = 1;
    pkt[m++] = 0xd0; pkt[m++] = 0x07; /* x = 2000 */
    pkt[m++] = 0x18; pkt[m++] = 0xfc; /* y = -1000 */
    pkt[m++] = 40;
    pkt[m++] = 1;                      /* locked */
    pkt[m++] = 32;                     /* yaw_pack */
    pkt[m++] = 64;                     /* pitch_pack */
    assert(smoke_ext_receive(pkt, m));

    smoke_ext_turrets_update(1.0F);    /* the head settles on the wire's aim */
    smoke_ext_turrets_render();
    assert(render_calls == 2);         /* the base, then the head */
    assert(render_x[0] == 2000.5F && render_y[0] == 23.0F + 10.0F * 0.1F && render_z[0] == -999.5F);
    assert(render_model[0] != render_model[1]);
    assert(render_x[1] == 2000.5F && render_z[1] == -999.5F);
    assert(render_y[1] == 23.0F + (20.0F * 0.1F - 0.1F));
    assert(pushes == pops);
    assert(reloads == 6);              /* tried once, never again */

    /* The pillar's two cells drop out of the terrain mesh: wire cells
       z and z-1 are client cells 63-z and 64-z. */
    assert(hide_calls == 2 && hide_on[0] && hide_on[1]);
    assert(hide_x[0] == 2000 && hide_y[0] == 23 && hide_z[0] == -1000);
    assert(hide_x[1] == 2000 && hide_y[1] == 24 && hide_z[1] == -1000);
    /* The map's own word for the pillar: the same two cells set solid,
       in the wire's own colour, so the column collides and stops
       bullets whatever becomes of the server's block actions. */
    assert(map_set_calls == 2);
    assert(map_x[0] == 2000 && map_y[0] == 23 && map_z[0] == -1000);
    assert(map_x[1] == 2000 && map_y[1] == 24 && map_z[1] == -1000);
    assert(map_color[0] == rgb(0x00, 0xBE, 0x00) && map_color[1] == rgb(0x00, 0xBE, 0x00));

    /* The head's aim: the wire's packs decoded and turned into client
       axes (client y = 63 - wire z, so a positive pitch looks down). */
    const float TAU = 6.28318530718f;
    const float yaw1 = 32.0F * (TAU / 128.0F) - TAU * 0.5F;
    const float pitch1 = ((float)64 * (160.0F / 127.0F) - 80.0F) * (TAU / 360.0F);
    const float ex = sinf(yaw1) * cosf(pitch1);
    const float ey = -sinf(pitch1);
    const float ez = cosf(yaw1) * cosf(pitch1);
    assert(last_ax == ex && last_ay == ey && last_az == ez);
    assert(last_rot == 90.0F);          /* the player head's own model fix */

    /* The shot: a flash and a tracer from the muzzle, along the wire's
       own aim - reach 0.78 plus the 0.3 seat for level 1, range 48, the SMG tracer. */
    pkt[0] = SMOKE_SUB_TURRET_SHOT; pkt[1] = 7;
    assert(smoke_ext_receive(pkt, 2));
    smoke_ext_turrets_update(1.0F);
    assert(flashes == 1);
    assert(flash_color == rgb(255, 200, 130) && flash_size[0] == 0.5F);
    assert(flash_x[0] == 2000.5F + ex * (0.78F + 0.3F));
    assert(flash_y[0] == 23.0F + (20.0F * 0.1F - 0.1F) + ey * (0.78F + 0.3F));
    assert(flash_z[0] == -999.5F + ez * (0.78F + 0.3F));
    assert(tracers == 1 && tracer_type == 1);
    assert(tracer_x == flash_x[0] && tracer_y == flash_y[0] && tracer_z == flash_z[0]);
    assert(tracer_dx == ex * 48.0F && tracer_dy == ey * 48.0F && tracer_dz == ez * 48.0F);
    /* The shot's own sound: at the muzzle, a random one of the tier's
       four samples (the pick itself is the engine's dice). */
    assert(sound_create_calls == 1 && sound_create_last != NULL);
    assert(snd_x == flash_x[0] && snd_y == flash_y[0] && snd_z == flash_z[0]);
    /* The ejected casing: thrown left and behind off the head pivot,
       XRSpades' own recipe, waiting for the next step to fly. */
    render_calls = 0;
    smoke_ext_turrets_render();
    assert(render_calls == 3);         /* the falling shell, then the base and the head */
    assert(render_model[0] != render_model[1] && render_model[0] != render_model[2]);
    assert(render_x[0] == 2000.5F && render_y[0] == 23.0F + (20.0F * 0.1F - 0.1F)
        && render_z[0] == -999.5F);
    /* half a second of flight: the aim's own throw, gravity's first pull */
    const float cvx = (ex * -0.5F + ez) * 10.0F;
    const float cvy = (-0.5F * ey + 0.2F) * 10.0F;
    const float cvz = (-0.5F * ez - ex) * 10.0F;
    smoke_ext_turrets_update(0.5F);
    render_calls = 0;
    smoke_ext_turrets_render();
    assert(render_x[0] == 2000.5F + cvx * 0.5F);
    assert(render_y[0] == 23.0F + (20.0F * 0.1F - 0.1F) + (cvy - 16.0F) * 0.5F);
    assert(render_z[0] == -999.5F + cvz * 0.5F);

    /* The head turns at 4 rad/s: a pi/2 turn (yaw_pack 96) needs both
       half-second steps of this update to close. */
    m = 0;
    pkt[m++] = SMOKE_SUB_TURRETS;
    pkt[m++] = 1;
    pkt[m++] = 7; pkt[m++] = 1;
    pkt[m++] = 0xd0; pkt[m++] = 0x07;
    pkt[m++] = 0x18; pkt[m++] = 0xfc;
    pkt[m++] = 40; pkt[m++] = 0;
    pkt[m++] = 96;                     /* yaw_pack: pi further around */
    pkt[m++] = 64;
    assert(smoke_ext_receive(pkt, m));
    const float yaw2 = 96.0F * (TAU / 128.0F) - TAU * 0.5F;
    smoke_ext_turrets_update(0.5F);
    smoke_ext_turrets_render();
    assert(last_ax != sinf(yaw2) * cosf(pitch1)); /* still turning */
    smoke_ext_turrets_update(0.5F);
    smoke_ext_turrets_render();
    assert(last_ax == sinf(yaw2) * cosf(pitch1)); /* arrived */
    assert(last_az == cosf(yaw2) * cosf(pitch1));
    assert(hide_calls == 2); /* the same gun: nothing hides twice */
    assert(map_set_calls == 2); /* and nothing is set twice either */

    /* A level-3 gun draws three models beside the shell still falling:
       the base, the head and the spinning barrels, each in its own
       matrix push. */
    m = 0;
    pkt[m++] = SMOKE_SUB_TURRETS;
    pkt[m++] = 1;
    pkt[m++] = 8; pkt[m++] = 3;
    pkt[m++] = 0; pkt[m++] = 0; pkt[m++] = 0; pkt[m++] = 0;
    pkt[m++] = 30; pkt[m++] = 0; pkt[m++] = 0; pkt[m++] = 64;
    assert(smoke_ext_receive(pkt, m));
    smoke_ext_turrets_update(1.0F);
    render_calls = 0;
    smoke_ext_turrets_render();
    assert(render_calls == 4);         /* the shell, then base, head, barrels */
    assert(render_model[0] != render_model[1]);
    assert(render_model[1] != render_model[2]);
    assert(render_model[0] != render_model[2]);
    assert(render_model[0] != render_model[3]);

    /* The level-3 gun replaced the old one: its cells come back, the
       new pillar's hide (wire z 30 -> client 33 and 34). */
    assert(hide_calls == 6);
    assert(!hide_on[2] && hide_x[2] == 2000 && hide_y[2] == 23);
    assert(!hide_on[3] && hide_x[3] == 2000 && hide_y[3] == 24);
    assert(hide_on[4] && hide_x[4] == 0 && hide_y[4] == 33 && hide_z[4] == 0);
    assert(hide_on[5] && hide_x[5] == 0 && hide_y[5] == 34 && hide_z[5] == 0);
    /* The old pillar's cells go back to air, the new ones stand solid
       in the level-3 green. */
    assert(map_set_calls == 6);
    assert(map_color[2] == 0xFFFFFFFFu && map_color[3] == 0xFFFFFFFFu);
    assert(map_x[2] == 2000 && map_y[2] == 23 && map_z[2] == -1000);
    assert(map_x[3] == 2000 && map_y[3] == 24 && map_z[3] == -1000);
    assert(map_x[4] == 0 && map_y[4] == 33 && map_z[4] == 0);
    assert(map_x[5] == 0 && map_y[5] == 34 && map_z[5] == 0);
    assert(map_color[4] == rgb(0x00, 0x50, 0x00) && map_color[5] == rgb(0x00, 0x50, 0x00));

    /* The barrel ring is concentric with its kv6 pivot: the roll is a
       bare rotate about the model's Z, the long axis the head's 90
       degree turn maps onto the aim, so the barrels' own seat is the
       last translate the recorder sees. */
    const float yaw8 = 0.0F * (TAU / 128.0F) - TAU * 0.5F;
    assert(render_x[3] == 0.5F + sinf(yaw8) * 0.18F);
    assert(render_y[3] == 33.0F + (20.0F * 0.1F - 0.1F) + 0.05F);
    assert(render_z[3] == 0.5F + cosf(yaw8) * 0.18F);

    /* The minigun's shot: four fast winks at the muzzle, each a
       breath ahead of the last, along the wire's own aim. */
    pkt[0] = SMOKE_SUB_TURRET_SHOT; pkt[1] = 8;
    assert(smoke_ext_receive(pkt, 2));
    flashes = 0;
    smoke_ext_turrets_update(1.0F);
    assert(flashes == 4 && flash_color == rgb(255, 200, 130) && flash_size[0] == 0.2F);
    const float reach3 = 3.0F + -1.1F;
    const float ex8 = sinf(yaw8) * cosf(pitch1);
    const float ey8 = -sinf(pitch1);
    const float ez8 = cosf(yaw8) * cosf(pitch1);
    const float m3x = 0.5F + ex8 * reach3;
    const float m3y = 33.0F + (20.0F * 0.1F - 0.1F) + ey8 * reach3 + 0.38F;
    const float m3z = 0.5F + ez8 * reach3;
    for(int k = 0; k < 4; ++k) {
        assert(flash_x[k] == m3x + ex8 * 0.1F * (float)k);
        assert(flash_y[k] == m3y + ey8 * 0.1F * (float)k);
        assert(flash_z[k] == m3z + ez8 * 0.1F * (float)k);
    }

    /* The shot also kicked the barrels' spin (6 rad/s): the decay
       runs before the roll, so this frame still sits at rest, the
       next one has rolled a radian, and a dead spin freezes it. The
       recorder holds sixteen seats and two shells fly now, so the
       count starts fresh here. */
    render_calls = 0;
    smoke_ext_turrets_render();
    assert(last_rot == 0.0F);
    smoke_ext_turrets_update(0.5F); /* 6 - 4 = 2 rad/s, roll 1 rad */
    smoke_ext_turrets_render();
    assert(last_rot == 57.29578F);
    /* The spin's own tick: one click this half second, a quiet one
       (XRSpades' 0.08) at the turret's own seat. */
    assert(tick_calls == 1 && tick_vol == 0.08F);
    assert(tick_x == 0.5F && tick_y == 33.0F && tick_z == 0.5F);
    smoke_ext_turrets_update(0.5F); /* the spin is dead, the roll frozen */
    smoke_ext_turrets_render();
    assert(last_rot == 57.29578F);

    /* An empty list takes every gun down. */
    m = 0;
    pkt[m++] = SMOKE_SUB_TURRETS;
    pkt[m++] = 0;
    assert(smoke_ext_receive(pkt, m));
    render_calls = 0;
    smoke_ext_turrets_update(1.0F);
    smoke_ext_turrets_render();
    assert(render_calls == 0);
    assert(hide_calls == 8 && !hide_on[6] && !hide_on[7]);
    assert(hide_x[6] == 0 && hide_y[6] == 33 && hide_z[6] == 0);
    /* The pillar leaves the map with the mesh: its cells go back to
       air, so the ground it stood on is the ground it was. */
    assert(map_set_calls == 8);
    assert(map_color[6] == 0xFFFFFFFFu && map_color[7] == 0xFFFFFFFFu);
    assert(map_x[6] == 0 && map_y[6] == 33 && map_z[6] == 0);
    assert(map_x[7] == 0 && map_y[7] == 34 && map_z[7] == 0);

    /* A shot for a gun the state never named: the queue drains, the
       show stays dark. */
    pkt[0] = SMOKE_SUB_TURRET_SHOT; pkt[1] = 99;
    assert(smoke_ext_receive(pkt, 2));
    flashes = 0; tracers = 0;
    smoke_ext_turrets_update(1.0F);
    assert(flashes == 0 && tracers == 0);

    /* The hidden cells re-ask for their chunks on a slow beat: a
       rebuild lost in the join storm heals within the beat. */
    assert(refile_calls == 6); /* three beats with a live gun, one with none */

    puts("Smoke turret seat, aim and shot tests passed");
    return 0;
}
'''
    c = Path(d) / 'turrets_test.c'
    exe = Path(d) / 'turrets_test'
    c.write_text(harness)
    # The stubs cannot win by include order alone: a "name" include resolves
    # to the real header sitting next to the file that includes it (src/),
    # dragging libvxl, cglm and the player chain in. Preinclude the stubs so
    # their guards (matching the real headers) shadow the real files.
    subprocess.run([cc, '-std=c99', '-Wall', '-Wextra', '-Werror',
                    '-I' + str(stub), '-I' + str(root / 'src'),
                    '-include', str(stub / 'common.h'),
                    '-include', str(stub / 'particle.h'),
                    '-include', str(stub / 'map.h'),
                    '-include', str(stub / 'matrix.h'),
                    '-include', str(stub / 'model.h'),
                    '-include', str(stub / 'tracer.h'),
                    '-include', str(stub / 'chunk.h'),
                    str(c), str(root / 'src/smoke_ext.c'), str(root / 'src/smoke_ext_turrets.c'),
                    '-lm', '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

# The turret phase is wired in like the phases before it: the build file,
# the frame loop, the gamemode seat and the asset sync must all carry
# their part.
cmake3 = (root / 'src/CMakeLists.txt').read_text()
assert 'smoke_ext_turrets.c' in cmake3
main_c2 = (root / 'src/main.c').read_text()
assert 'smoke_ext_turrets_update(PHYSICS_STEP_TIME);' in main_c2
assert 'smoke_ext_turrets_render();' in main_c2
assert 'apply_smoke_core();' in main_c2
assert main_c2.index('static void apply_smoke_core(void)') < main_c2.index('static void render_objective_models(void)')
turrets_src = (root / 'src/smoke_ext_turrets.c').read_text()
assert 'TowerDefense/kv6/Turrets/TurretBaseMG.kv6' in turrets_src
assert 'TowerDefense/kv6/Turrets/TurretMG3Barrels.kv6' in turrets_src
assert 'chunk_set_cell_hidden' in turrets_src
assert 'static unsigned int turret_pillar_color(uint8_t level)' in turrets_src
assert 'map_set(cell[j][0], cell[j][1], cell[j][2], turret_pillar_color(t->level));' in turrets_src
assert 'map_set(hidden_cells[id][j][0], hidden_cells[id][j][1],' in turrets_src
assert 'the wire is\n   the one road that always lands' in turrets_src
assert 'particle_create_flash' in turrets_src
assert 'px + sy * 0.18F, hy + 0.05F, pz + cy * 0.18F' in turrets_src
assert 'chunk_refile_cell' in turrets_src
assert 'TURRET_SPIN_KICK' in turrets_src
assert 'matrix_rotate(matrix_model, a->roll * TURRET_RAD2DEG, 0.0F, 0.0F, 1.0F)' in turrets_src
assert 'TowerDefense/wav/FireTurretMG%d%d.wav' in turrets_src
assert 'TowerDefense/wav/SpinTick.wav' in turrets_src
assert 'wav/Turrets/' not in turrets_src
assert 'sound_create(SOUND_WORLD, &fire_sounds[t->level - 1][rand() % 4], mx, my, mz);' in turrets_src
assert 'sound_create_volume(SOUND_WORLD, &spin_tick' in turrets_src
assert 'TowerDefense/kv6/Turrets/Casing.kv6' in turrets_src
assert 'TURRET_CASINGS_MAX' in turrets_src
assert 'wav/misc/ShellDrop1.wav' in turrets_src
assert 'wav/misc/ShellDrop2.wav' in turrets_src
assert 'matrix_scale3' in turrets_src
sound_h = (root / 'src/sound.h').read_text()
assert 'void sound_create_volume(' in sound_h
sound_c = (root / 'src/sound.c').read_text()
assert sound_c.count('sound_createEx(') == 4
assert sound_c.count('sound_create_volume(') == 1
chunk_c = (root / 'src/chunk.c').read_text()
assert 'void chunk_set_cell_hidden' in chunk_c
assert 'if(chunk_cell_hidden(x, y, z))' in chunk_c
assert 'chunk_cell_hidden((int)(x % map_size_x), y, (int)(z % map_size_z))' in chunk_c
assert 'chunk_cell_hidden((int)X[dx], yy, (int)Z[dz])' in chunk_c
assert '!chunk_cell_hidden((int)X[dx]' not in chunk_c
assert 'void chunk_refile_cell' in chunk_c
assert 'static struct chunk_result_packet chunk_result_stash;' in chunk_c
assert chunk_c.count('chunk_result_deferred') == 7, (
    "chunk_init/deinit must also reset the deferral flag alongside the stash"
)
dev = (root / 'dev.sh').read_text()
assert 'TURRET_ASSETS' not in dev
assert (root / 'resources/TowerDefense/kv6/Turrets/TurretBaseMG.kv6').exists()

# P3: outfits. The extension's outfit ids name whole model sets: 64 Zombie
# (three grunts, rotating by player id) through 70 Boomer.
# smoke_ext_outfits.c lazy-loads each set's nine parts, stands a missing
# right leg in with the left one, and falls back to the undead model or
# the usual part.
with tempfile.TemporaryDirectory() as d:
    stub = Path(d) / 'stub'
    stub.mkdir()
    (stub / 'common.h').write_text('''#ifndef COMMON_H
#define COMMON_H
#include <stdbool.h>
#define rgb(r, g, b) (((unsigned)(b) << 16) | ((unsigned)(g) << 8) | (unsigned)(r))
#endif
''')
    (stub / 'model.h').write_text('''#ifndef MODEL_H
#define MODEL_H
struct kv6_t {
    void* voxels;
    int voxel_count;
    float scale;
};
/* The stock guns the dresses take their scale from. */
extern struct kv6_t model_semi;
extern struct kv6_t model_smg;
extern struct kv6_t model_shotgun;
extern struct kv6_t model_spade;
extern struct kv6_t model_grenade;
int kv6_reload(struct kv6_t* kv6, const char* path, float orig_scale);
#endif
''')
    (stub / 'log.h').write_text('''#ifndef LOG_H
#define LOG_H
void log_stub_info(const char* fmt, ...);
#define log_info(...) log_stub_info(__VA_ARGS__)
#define log_warn(...) log_stub_info(__VA_ARGS__)
#endif
''')
    harness = r'''
#include <assert.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "smoke_ext_outfits.h"

/* The loader stub: every call stamps its running index into voxel_count,
   so a returned model names the file it loaded from. A path carrying the
   missing hint loads nothing. */
static int reload_calls;
static float reload_scales[128];
static const char* missing_hint;
static char reload_paths[128][96];
int kv6_reload(struct kv6_t* kv6, const char* path, float orig_scale) {
    reload_scales[reload_calls < 128 ? reload_calls : 0] = orig_scale;
    snprintf(reload_paths[reload_calls < 128 ? reload_calls : 0],
             sizeof(reload_paths[0]), "%s", path);
    if(missing_hint && strstr(path, missing_hint)) {
        kv6->voxels = NULL;
        kv6->voxel_count = 0;
    } else {
        kv6->voxels = (void*)(intptr_t)1;
        kv6->voxel_count = 501 + reload_calls;
    }
    reload_calls++;
    return 0;
}

/* The log stub: the last line lands where the test can read it. */
static char log_last[160];
static int log_calls;
void log_stub_info(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(log_last, sizeof(log_last), fmt, ap);
    va_end(ap);
    log_calls++;
}

static struct kv6_t undead = { (void*)1, 9501, 0.1F };
static struct kv6_t usual = { (void*)1, 9502, 0.1F };

int main(void) {
    /* Outfit 64 rotates the grunts by player id; a set loads its nine
       parts and its two held tools once, on first use. */
    struct kv6_t* m = smoke_ext_outfits_part(64, 0, SMOKE_OUTFIT_HEAD, &undead, &usual);
    assert(m && m->voxel_count == 502 && reload_calls == 11);
    assert(strcmp(reload_paths[1], "TowerDefense/kv6/Player/ZombieGrunt1/Head.kv6") == 0);
    assert(log_calls == 1 && strcmp(log_last, "Outfit set ZombieGrunt1: 9/9 parts") == 0);
    assert(reload_scales[0] == 0.1F); /* the parts load at the player scale */
    assert(strcmp(reload_paths[9], "TowerDefense/kv6/Player/ZombieGrunt1/Spade.kv6") == 0);
    assert(reload_scales[9] == 0.05F); /* the tools at the stock tool's */
    assert(strcmp(reload_paths[10], "TowerDefense/kv6/Player/ZombieGrunt1/Pickaxe.kv6") == 0);
    m = smoke_ext_outfits_part(64, 1, SMOKE_OUTFIT_HEAD, &undead, &usual);
    assert(m && m->voxel_count == 513 && reload_calls == 22);
    assert(strcmp(reload_paths[12], "TowerDefense/kv6/Player/ZombieGrunt2/Head.kv6") == 0);
    m = smoke_ext_outfits_part(64, 2, SMOKE_OUTFIT_HEAD, &undead, &usual);
    assert(m && m->voxel_count == 524 && reload_calls == 33);
    m = smoke_ext_outfits_part(64, 3, SMOKE_OUTFIT_HEAD, &undead, &usual);
    assert(m && m->voxel_count == 502 && reload_calls == 33); /* id 3 wraps to grunt 1 */
    m = smoke_ext_outfits_part(64, 3, SMOKE_OUTFIT_LEGRIGHTC, &undead, &usual);
    assert(m && reload_calls == 33); /* the set is in, nothing reloads */

    /* The named outfits load their own sets, once. */
    m = smoke_ext_outfits_part(70, 0, SMOKE_OUTFIT_TORSO, &undead, &usual);
    assert(m && m->voxel_count == 536 && reload_calls == 44);
    assert(strcmp(reload_paths[35], "TowerDefense/kv6/Player/ZombieBoomer/Torso.kv6") == 0);
    m = smoke_ext_outfits_part(70, 0, SMOKE_OUTFIT_TORSO, &undead, &usual);
    assert(m && m->voxel_count == 536 && reload_calls == 44);
    assert(log_calls == 4 && strcmp(log_last, "Outfit set ZombieBoomer: 9/9 parts") == 0);

    /* A missing right leg borrows the set's left one. */
    missing_hint = "LegRight";
    m = smoke_ext_outfits_part(65, 0, SMOKE_OUTFIT_LEGRIGHT, &undead, &usual);
    assert(m && m->voxel_count == 550 && reload_calls == 55);
    assert(strcmp(reload_paths[49], "TowerDefense/kv6/Player/ZombieSpitter/Leg.kv6") == 0);
    m = smoke_ext_outfits_part(65, 0, SMOKE_OUTFIT_LEGRIGHTC, &undead, &usual);
    assert(m && m->voxel_count == 551);
    assert(strcmp(reload_paths[50], "TowerDefense/kv6/Player/ZombieSpitter/LegCrouch.kv6") == 0);
    assert(log_calls == 5 && strcmp(log_last, "Outfit set ZombieSpitter: 7/9 parts") == 0);

    /* A part with no stand-in falls back to the usual model. */
    missing_hint = "Head.kv6";
    m = smoke_ext_outfits_part(66, 0, SMOKE_OUTFIT_HEAD, &undead, &usual);
    assert(m == &usual);
    assert(log_calls == 6 && strcmp(log_last, "Outfit set ZombieLeaper: 8/9 parts") == 0);

    /* Unknown outfits and the undead keep the caller's models. */
    missing_hint = NULL;
    assert(smoke_ext_outfits_part(99, 0, SMOKE_OUTFIT_HEAD, &undead, &usual) == &usual);
    assert(smoke_ext_outfits_part(1, 0, SMOKE_OUTFIT_HEAD, &undead, &usual) == &undead);
    assert(smoke_ext_outfits_part(64, 0, 99, &undead, &usual) == &usual);
    undead.voxels = NULL;
    assert(smoke_ext_outfits_part(1, 0, SMOKE_OUTFIT_HEAD, &undead, &usual) == &usual);

    /* The held tool: the set's own spade, its pickaxe standing in when
       the folder gives no spade, and nothing for the usual outfits. */
    assert(smoke_ext_outfits_tool(99, 0) == NULL);
    assert(smoke_ext_outfits_tool(1, 0) == NULL);
    struct kv6_t* t = smoke_ext_outfits_tool(64, 0);
    assert(t && t->voxel_count == 510); /* grunt 1's own spade */
    t = smoke_ext_outfits_tool(64, 1);
    assert(t && t->voxel_count == 521); /* grunt 2's */
    missing_hint = "Spade.kv6";
    t = smoke_ext_outfits_tool(67, 0); /* Caller's set: no spade, the pickaxe */
    assert(t && t->voxel_count == 577);
    assert(strcmp(reload_paths[76], "TowerDefense/kv6/Player/ZombiePurple/Pickaxe.kv6") == 0);
    missing_hint = "Pickaxe.kv6";
    t = smoke_ext_outfits_tool(68, 0); /* Breaker: the pickaxe gone, its spade stands */
    assert(t && t->voxel_count == 587); /* the spade of call 86 */
    missing_hint = "e.kv6"; /* both tool files and no part file */
    t = smoke_ext_outfits_tool(69, 0); /* Tank: no tools at all */
    assert(t == NULL);
    missing_hint = NULL;
    t = smoke_ext_outfits_tool(67, 0);
    assert(t && t->voxel_count == 577); /* the tried set never reloads */

    puts("Smoke outfit set tests passed");
    return 0;
}

'''
    c = Path(d) / 'outfits_test.c'
    exe = Path(d) / 'outfits_test'
    c.write_text(harness)
    # Same shadowing rule as the turret harness: the stubs preinclude first.
    subprocess.run([cc, '-std=c99', '-Wall', '-Wextra', '-Werror',
                    '-I' + str(stub), '-I' + str(root / 'src'),
                    '-include', str(stub / 'common.h'),
                    '-include', str(stub / 'model.h'),
                    '-include', str(stub / 'log.h'),
                    str(c), str(root / 'src/smoke_ext_outfits.c'),
                    '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

    # The store: the sixth sub packet, one purse a player. The parser is
    # the real one, the wire packed the way Protocol.cpp writes it.
    harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "smoke_ext.h"

/* The store's word grows the hand's own count of grenades: the symbol
   the parser reaches for, defined here for the link. */
unsigned char local_player_grenades = 3;

/* The wire's own number, told where it landed: the recorder the sub 9
   handler hands the shooter's damage to. */
static int damage_add_calls;
static int damage_add_victim;
static int damage_add_amount;
static float damage_add_x, damage_add_y, damage_add_z;
void damagenumbers_add(int victim_id, int damage, float x, float y, float z) {
    damage_add_calls++;
    damage_add_victim = victim_id;
    damage_add_amount = damage;
    damage_add_x = x;
    damage_add_y = y;
    damage_add_z = z;
}

/* One store body: the bytes after the packet id and the sub byte,
   packed the way Protocol.cpp writes them. */
static size_t put_store(uint8_t* p, uint16_t zedcred, uint8_t wave, uint8_t phase,
                        uint16_t core_hp, uint16_t core_max_hp, uint8_t weapon,
                        uint8_t grenades, uint8_t blocks, const uint8_t* owned,
                        int owned_count, const uint16_t* prices, int price_count,
                        uint16_t core_x, uint16_t core_y, uint8_t top, uint8_t ground) {
    size_t n = 0;
    p[n++] = SMOKE_SUB_STORE;
    p[n++] = (uint8_t)(zedcred & 0xff); p[n++] = (uint8_t)(zedcred >> 8);
    p[n++] = wave; p[n++] = phase;
    p[n++] = (uint8_t)(core_hp & 0xff); p[n++] = (uint8_t)(core_hp >> 8);
    p[n++] = (uint8_t)(core_max_hp & 0xff); p[n++] = (uint8_t)(core_max_hp >> 8);
    p[n++] = weapon; p[n++] = grenades; p[n++] = blocks;
    p[n++] = (uint8_t)owned_count;
    for(int k = 0; k < owned_count; ++k) { p[n++] = owned[2 * k]; p[n++] = owned[2 * k + 1]; }
    p[n++] = (uint8_t)price_count;
    for(int k = 0; k < price_count; ++k) {
        p[n++] = (uint8_t)k;
        p[n++] = (uint8_t)(prices[k] & 0xff); p[n++] = (uint8_t)(prices[k] >> 8);
    }
    p[n++] = (uint8_t)(core_x & 0xff); p[n++] = (uint8_t)(core_x >> 8);
    p[n++] = (uint8_t)(core_y & 0xff); p[n++] = (uint8_t)(core_y >> 8);
    p[n++] = top; p[n++] = ground;
    return n;
}

int main(void) {
    uint8_t pkt[512];

    /* Nothing is read before the claim. */
    static const uint8_t owned[] = {0, 1, 9, 255, 22, 2};
    static const uint16_t prices[] = {20, 65535, 0, 150};
    size_t n = put_store(pkt, 1250, 7, 1, 380, 400, 1, 3, 50,
                         owned, 3, prices, 4, 256, 512, 62, 10);
    assert(!smoke_ext_receive(pkt, n) && smoke_ext_store() == NULL);
    smoke_ext_set_negotiated(true);

    /* A full purse, every field where the spec says. */
    assert(smoke_ext_receive(pkt, n));
    const struct smoke_store* s = smoke_ext_store();
    assert(s);
    assert(s->zedcred == 1250 && s->wave == 7 && s->phase == 1);
    assert(s->core_hp == 380 && s->core_max_hp == 400);
    assert(s->weapon == 1 && s->grenades == 3 && s->blocks == 50);
    assert(s->owned_count == 3);
    assert(s->owned[0].index == 0 && s->owned[0].level == 1);
    assert(s->owned[1].index == 9 && s->owned[1].level == 255);
    assert(s->owned[2].index == 22 && s->owned[2].level == 2);
    assert(s->price_count == 4);
    assert(s->priced[0].index == 0 && s->priced[0].price == 20);
    assert(s->priced[1].index == 1 && s->priced[1].price == 65535);
    assert(s->priced[3].index == 3 && s->priced[3].price == 150);
    assert(s->core_x == 256 && s->core_y == 512);
    assert(s->core_top_z == 62 && s->core_ground_z == 10);

    /* A fresh player who owns nothing is a Store of twenty bytes. */
    n = put_store(pkt, 0, 0, 0, 0, 0, 0, 0, 0, NULL, 0, NULL, 0, 0, 0, 0, 0);
    assert(n == 20 && smoke_ext_receive(pkt, n));
    s = smoke_ext_store();
    assert(s && s->owned_count == 0 && s->price_count == 0);
    assert(s->core_ground_z == 0);

    /* One shape only: a byte short, a byte long, a body that stops
       before the price count: all refused, and a refused packet
       changes nothing. */
    n = put_store(pkt, 999, 7, 1, 380, 400, 1, 3, 50, owned, 3, prices, 4, 1, 2, 3, 4);
    assert(smoke_ext_receive(pkt, n) && smoke_ext_store()->zedcred == 999);
    assert(!smoke_ext_receive(pkt, n - 1));
    pkt[n] = 0;
    assert(!smoke_ext_receive(pkt, n + 1));
    assert(!smoke_ext_receive(pkt, 12)); /* the body stops before the counts */
    assert(smoke_ext_store()->zedcred == 999);

    /* A count past the 64 pair shelf is refused, its bytes or not. */
    uint8_t big[256];
    size_t m = 0;
    big[m++] = SMOKE_SUB_STORE;
    for(int k = 0; k < 11; ++k) big[m++] = 0; /* the purse's eleven bytes */
    big[m++] = 65; /* owned pairs past the shelf */
    for(int k = 0; k < 130; ++k) big[m++] = 0;
    big[m++] = 0; /* price count */
    for(int k = 0; k < 6; ++k) big[m++] = 0;
    assert(!smoke_ext_receive(big, m));

    m = 0;
    big[m++] = SMOKE_SUB_STORE;
    for(int k = 0; k < 12; ++k) big[m++] = 0; /* the purse, owned count 0 */
    big[m++] = 65; /* priced pairs past the shelf */
    for(int k = 0; k < 195; ++k) big[m++] = 0;
    for(int k = 0; k < 6; ++k) big[m++] = 0;
    assert(!smoke_ext_receive(big, m));
    assert(smoke_ext_store()->zedcred == 999);

    /* A reset empties the purse with the claim. */
    smoke_ext_reset_connection();
    assert(smoke_ext_store() == NULL);
    puts("Store sub packet tests passed");
    return 0;
}
'''
    c = Path(d) / 'store_test.c'
    exe = Path(d) / 'store_test'
    c.write_text(harness)
    subprocess.run([cc, '-std=c99', '-Wall', '-Wextra', '-Werror',
                    '-I' + str(root / 'src'),
                    str(c), str(root / 'src/smoke_ext.c'), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

    # The mode's page: the pak's intro.txt parsed into blocks, and the
    # /tips command that raises it without reaching the wire. The file
    # loader is stubbed with the canned pak.
    (stub / 'file.h').write_text("#ifndef FILE_H\n#define FILE_H\n#include <stddef.h>\nunsigned char* file_load_sized(const char* name, size_t* size);\n#endif\n")
    harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "smoke_ext_intro.h"

/* The log stub: the parse line lands where the test can read it. */
#include <stdarg.h>
static char log_last[160];
static int log_calls;
void log_stub_info(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(log_last, sizeof(log_last), fmt, ap);
    va_end(ap);
    log_calls++;
}

/* The loader stub: the canned pak's own file, or no file at all. */
static const char* stub_file = NULL;
unsigned char* file_load_sized(const char* name, size_t* size) {
    (void)name;
    if(!stub_file) return NULL;
    *size = strlen(stub_file);
    unsigned char* out = (unsigned char*)malloc(*size + 1);
    memcpy(out, stub_file, *size + 1);
    return out;
}

int main(void) {
    stub_file = "# a comment the page passes over\r\n"
        "\r\n"
        "TOWER DEFENSE\r\n"
        "\r\n"
        "First words block.\r\n"
        "Second line of it.\r\n"
        "\r\n"
        "SECTION NAME\r\n"
        "\r\n"
        "Grunt (white) - Weak and dumb.\r\n"
        "An extra description line.\r\n"
        "\r\n"
        "Good luck out there.\n";
    assert(smoke_ext_intro_available());
    /* The parse speaks once, when the pak file is first read. */
    assert(log_calls == 1);
    assert(strcmp(log_last, "Mode intro: 4 blocks read from TowerDefense/store/intro.txt") == 0);
    const struct smoke_intro_piece* p = smoke_ext_intro_get(0);
    assert(p && p->kind == SMOKE_INTRO_WORDS);
    assert(strcmp(p->text, "First words block.\nSecond line of it.") == 0);
    p = smoke_ext_intro_get(1);
    assert(p && p->kind == SMOKE_INTRO_HEADING);
    assert(strcmp(p->text, "SECTION NAME") == 0);
    p = smoke_ext_intro_get(2);
    assert(p && p->kind == SMOKE_INTRO_CARD);
    assert(strcmp(p->text, "Grunt (white)\nWeak and dumb. An extra description line.") == 0);
    p = smoke_ext_intro_get(3);
    assert(p && p->kind == SMOKE_INTRO_WORDS);
    assert(strcmp(p->text, "Good luck out there.") == 0);
    assert(smoke_ext_intro_get(4) == NULL && smoke_ext_intro_get(-1) == NULL);
    /* No carriage return survived the parse. */
    for(int k = 0; k < 4; ++k)
        assert(!strchr(smoke_ext_intro_get(k)->text, '\r'));
    /* /tips raises the page; spaces around it are forgiven. */
    assert(!smoke_ext_intro_take_request());
    assert(smoke_ext_intro_intercept_chat("/tips"));
    assert(smoke_ext_intro_take_request() && !smoke_ext_intro_take_request());
    assert(smoke_ext_intro_intercept_chat("  /tips  "));
    assert(!smoke_ext_intro_intercept_chat("/tipsx"));
    assert(!smoke_ext_intro_intercept_chat("/buy"));
    assert(!smoke_ext_intro_intercept_chat(""));
    assert(!smoke_ext_intro_intercept_chat(NULL));
    puts("Mode intro tests passed");
    return 0;
}
'''
    c = Path(d) / 'intro_test.c'
    exe = Path(d) / 'intro_test'
    c.write_text(harness)
    subprocess.run([cc, '-std=c99', '-Wall', '-Wextra', '-Werror',
                    '-I' + str(stub), '-I' + str(root / 'src'),
                    '-include', str(stub / 'common.h'),
                    '-include', str(stub / 'file.h'),
                    '-include', str(stub / 'log.h'),
                    str(c), str(root / 'src/smoke_ext_intro.c'),
                    '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

    # A pak without the file raises no page, and /tips stays on the wire.
    harness = r'''
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include "smoke_ext_intro.h"

/* The log stub: the parse speaks even when the file is missing. */
#include <stdarg.h>
#include <string.h>
static char log_last[160];
static int log_calls;
void log_stub_info(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(log_last, sizeof(log_last), fmt, ap);
    va_end(ap);
    log_calls++;
}

/* The loader stub: a pak without the file. */
unsigned char* file_load_sized(const char* name, size_t* size) {
    (void)name; (void)size;
    return NULL;
}

int main(void) {
    assert(!smoke_ext_intro_available());
    assert(smoke_ext_intro_get(0) == NULL);
    /* Without a page the /tips command goes to the wire. */
    assert(!smoke_ext_intro_intercept_chat("/tips"));
    assert(!smoke_ext_intro_take_request());
    /* The missing file speaks once too. */
    assert(log_calls == 1);
    assert(strcmp(log_last, "Mode intro: no TowerDefense/store/intro.txt, the page stays down") == 0);
    puts("Mode intro without a pak tests passed");
    return 0;
}
'''
    c = Path(d) / 'intro_missing_test.c'
    exe = Path(d) / 'intro_missing_test'
    c.write_text(harness)
    subprocess.run([cc, '-std=c99', '-Wall', '-Wextra', '-Werror',
                    '-I' + str(stub), '-I' + str(root / 'src'),
                    '-include', str(stub / 'common.h'),
                    '-include', str(stub / 'file.h'),
                    '-include', str(stub / 'log.h'),
                    str(c), str(root / 'src/smoke_ext_intro.c'),
                    '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

    # The store's cards: the catalogue stands, the pak's words override,
    # a line the catalogue does not know is passed over.
    harness = r'''
#include <assert.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "log.h"
#include "file.h"
#include "smoke_ext.h"
#include "model.h"
#include "smoke_ext_store.h"

/* The store's word grows the hand's own count of grenades: the symbol
   the parser reaches for, defined here for the link. */
unsigned char local_player_grenades = 3;

/* The wire's own number, told where it landed: the recorder the sub 9
   handler hands the shooter's damage to. */
static int damage_add_calls;
static int damage_add_victim;
static int damage_add_amount;
static float damage_add_x, damage_add_y, damage_add_z;
void damagenumbers_add(int victim_id, int damage, float x, float y, float z) {
    damage_add_calls++;
    damage_add_victim = victim_id;
    damage_add_amount = damage;
    damage_add_x = x;
    damage_add_y = y;
    damage_add_z = z;
}

static char log_last[160];
static int log_calls;
void log_stub_info(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(log_last, sizeof(log_last), fmt, ap);
    va_end(ap);
    log_calls++;
}

/* The loader stub: the canned pak's own file, or no file at all. */
static const char* stub_file = NULL;
unsigned char* file_load_sized(const char* name, size_t* size) {
    (void)name;
    if(!stub_file) return NULL;
    *size = strlen(stub_file);
    unsigned char* out = (unsigned char*)malloc(*size + 1);
    memcpy(out, stub_file, *size + 1);
    return out;
}

/* The model stub: every load stamps its running index into voxel_count
   and names its path, so a dress or a square names the file it wore. */
static int reload_calls;
static char reload_paths[64][96];
int kv6_reload(struct kv6_t* kv6, const char* path, float orig_scale) {
    (void)orig_scale;
    snprintf(reload_paths[reload_calls < 64 ? reload_calls : 0],
             sizeof(reload_paths[0]), "%s", path);
    kv6->voxels = (void*)(intptr_t)1;
    kv6->voxel_count = 701 + reload_calls;
    reload_calls++;
    return 0;
}
struct kv6_t model_semi = { NULL, 0, 0.05F };
struct kv6_t model_smg = { NULL, 0, 0.05F };
struct kv6_t model_shotgun = { NULL, 0, 0.05F };
struct kv6_t model_spade = { NULL, 0, 0.05F };
struct kv6_t model_grenade = { NULL, 0, 0.05F };

/* One store body, the bytes after the packet id: the sub byte, then
   the purse and the pairs the wire carries. */
static size_t put_store(uint8_t* p, const uint8_t* owned, int owned_count) {
    size_t n = 0;
    p[n++] = SMOKE_SUB_STORE;
    p[n++] = 0; p[n++] = 0; /* zedcred */
    p[n++] = 0; p[n++] = 0; /* wave, phase */
    p[n++] = 0; p[n++] = 0; /* core hp */
    p[n++] = 0; p[n++] = 0; /* core max hp */
    p[n++] = 0; p[n++] = 0; p[n++] = 0; /* weapon, grenades, blocks */
    p[n++] = (uint8_t)owned_count;
    for(int k = 0; k < owned_count; ++k) { p[n++] = owned[2 * k]; p[n++] = owned[2 * k + 1]; }
    p[n++] = 0; /* no prices */
    p[n++] = 0; p[n++] = 0; p[n++] = 0; p[n++] = 0; /* the core's x and y */
    p[n++] = 0; p[n++] = 0; /* the core's top and ground */
    return n;
}

int main(void) {
    stub_file = "# a comment the shelf passes over\r\n"
        "smg | SMG | Fast and light. | 20\r\n"
        "unknown | Nothing | The catalogue does not know it. | 1\r\n"
        "hp1 | Tough skin I | +25 max health. | 15\r\n"
        "rifle_dmg1 | Rifle: heavy round | +1 damage band, rifle.\r\n";
    assert(smoke_ext_store_count() == 38);
    const struct smoke_store_item* it = smoke_ext_store_item(0);
    assert(it && strcmp(it->sku, "rifle") == 0);
    assert(strcmp(it->name, "Rifle") == 0);
    assert(it->desc[0] == '\0');
    assert(it->category == SMOKE_STORE_GUNS);
    assert(it->price == 0);
    assert(it->shown == 0); /* the granted guns have no card */
    it = smoke_ext_store_item(1);
    assert(it && strcmp(it->sku, "smg") == 0);
    assert(strcmp(it->name, "SMG") == 0);
    assert(strcmp(it->desc, "Fast and light.") == 0);
    assert(it->price == 20);
    it = smoke_ext_store_item(11);
    assert(it && strcmp(it->sku, "hp1") == 0);
    assert(strcmp(it->desc, "+25 max health.") == 0);
    assert(it->category == SMOKE_STORE_PERKS);
    assert(it->shown == 0); /* the perks keep their wire place, no card */
    it = smoke_ext_store_item(3);
    assert(it && strcmp(it->name, "Rifle: heavy round") == 0);
    assert(it->price == 25); /* the price field left out stands */
    it = smoke_ext_store_item(18);
    assert(it && strcmp(it->sku, "repair") == 0);
    assert(it->category == SMOKE_STORE_CORE);
    it = smoke_ext_store_item(22);
    assert(it && strcmp(it->sku, "turret1") == 0);
    assert(it->category == SMOKE_STORE_CORE);
    it = smoke_ext_store_item(25);
    assert(it && strcmp(it->sku, "rifle_lvl1") == 0);
    assert(it->category == SMOKE_STORE_GUNS);
    assert(it->shown == 0); /* tier 1 is granted at spawn */
    it = smoke_ext_store_item(26);
    assert(it && strcmp(it->sku, "rifle_lvl2") == 0);
    assert(it->shown == 1 && it->price == 100);
    it = smoke_ext_store_item(35);
    assert(it && strcmp(it->sku, "rpg") == 0);
    assert(it->shown == 1 && it->price == 400);
    it = smoke_ext_store_item(33);
    assert(it && strcmp(it->sku, "spade_lvl2") == 0);
    assert(it->shown == 1 && it->price == 300);
    it = smoke_ext_store_item(37);
    assert(it && strcmp(it->sku, "smg_lvl4") == 0);
    assert(it->category == SMOKE_STORE_GUNS);
    assert(it->shown == 1 && it->price == 500);
    assert(smoke_ext_store_item(38) == NULL && smoke_ext_store_item(-1) == NULL);
    assert(log_calls == 1);
    assert(strcmp(log_last, "Mode store: 3 cards read from TowerDefense/store/items.txt") == 0);

    /* The card squares: the tiers' own models, nothing for the rest. */
    assert(smoke_ext_store_thumb(0) == NULL);
    assert(smoke_ext_store_thumb(-1) == NULL && smoke_ext_store_thumb(38) == NULL);
    struct kv6_t* thumb = smoke_ext_store_thumb(26);
    assert(thumb && strcmp(reload_paths[0],
           "TowerDefense/kv6/WeaponMods/RifleLvl2/Weapon.kv6") == 0);
    assert(smoke_ext_store_thumb(26) == thumb); /* tried once */
    thumb = smoke_ext_store_thumb(34);
    assert(thumb && strcmp(reload_paths[1],
           "TowerDefense/kv6/WeaponMods/SpadeLvl3/Spade.kv6") == 0);

    /* The dresses: nothing owned, nothing worn, and no store heard.
       The tier the weapon's numbers climb by reads the same ladder:
       -1 while no store spoke, the floor's own rung once it has. */
    assert(smoke_ext_store() == NULL);
    assert(smoke_ext_store_dress(0) == NULL);
    assert(smoke_ext_store_tier(0) == -1);
    assert(smoke_ext_store_tier(1) == -1);
    smoke_ext_set_negotiated(true);
    uint8_t pkt[64];
    uint8_t owned[4] = { 26, 1, 34, 1 }; /* rifle tier 2, spade tier 3 */
    size_t n = put_store(pkt, owned, 2);
    assert(smoke_ext_receive(pkt, n) && smoke_ext_store() != NULL);
    assert(smoke_ext_store_tier(0) == 2); /* the rung the rifle climbs */
    assert(smoke_ext_store_tier(1) == 0); /* the SMG owns nothing */
    assert(smoke_ext_store_tier(3) == 3); /* the spade's top rung */
    struct kv6_t* dress = smoke_ext_store_dress(0);
    assert(dress && strcmp(reload_paths[2],
           "TowerDefense/kv6/WeaponMods/RifleLvl2/Weapon.kv6") == 0);
    assert(smoke_ext_store_dress(1) == NULL); /* the SMG owns nothing */
    dress = smoke_ext_store_dress(3);
    assert(dress && strcmp(reload_paths[3],
           "TowerDefense/kv6/WeaponMods/SpadeLvl3/Spade.kv6") == 0);
    /* A higher rung bought later wears over the lower one. */
    uint8_t owned2[6] = { 26, 1, 36, 1, 34, 1 }; /* rifle tier 4 joins */
    n = put_store(pkt, owned2, 3);
    assert(smoke_ext_receive(pkt, n));
    assert(smoke_ext_store_tier(0) == 4);
    dress = smoke_ext_store_dress(0);
    assert(dress && strcmp(reload_paths[4],
           "TowerDefense/kv6/WeaponMods/RifleLvl4/Weapon.kv6") == 0);
    /* The tier 1 rungs are granted at spawn: the floor is worn. */
    uint8_t owned3[2] = { 25, 1 };
    n = put_store(pkt, owned3, 1);
    assert(smoke_ext_receive(pkt, n));
    assert(smoke_ext_store_tier(0) == 1);
    dress = smoke_ext_store_dress(0);
    assert(dress && strcmp(reload_paths[5],
           "TowerDefense/kv6/WeaponMods/RifleLvl1/Weapon.kv6") == 0);
    puts("Mode store cards tests passed");
    return 0;
}
'''
    c = Path(d) / 'store_cards_test.c'
    exe = Path(d) / 'store_cards_test'
    c.write_text(harness)
    subprocess.run([cc, '-std=c99', '-Wall', '-Wextra', '-Werror',
                    '-I' + str(stub), '-I' + str(root / 'src'),
                    '-include', str(stub / 'common.h'),
                    '-include', str(stub / 'file.h'),
                    '-include', str(stub / 'log.h'),
                    '-include', str(stub / 'model.h'),
                    str(c), str(root / 'src/smoke_ext_store.c'),
                    str(root / 'src/smoke_ext.c'),
                    '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

    # Without a pak the catalogue stands on its own.
    harness = r'''
#include <assert.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "log.h"
#include "file.h"
#include "model.h"
#include "smoke_ext_store.h"

/* The store's word grows the hand's own count of grenades: the symbol
   the parser reaches for, defined here for the link. */
unsigned char local_player_grenades = 3;

/* The wire's own number, told where it landed: the recorder the sub 9
   handler hands the shooter's damage to. */
static int damage_add_calls;
static int damage_add_victim;
static int damage_add_amount;
static float damage_add_x, damage_add_y, damage_add_z;
void damagenumbers_add(int victim_id, int damage, float x, float y, float z) {
    damage_add_calls++;
    damage_add_victim = victim_id;
    damage_add_amount = damage;
    damage_add_x = x;
    damage_add_y = y;
    damage_add_z = z;
}

static char log_last[160];
static int log_calls;
void log_stub_info(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(log_last, sizeof(log_last), fmt, ap);
    va_end(ap);
    log_calls++;
}

/* The loader stub: the canned pak's own file, or no file at all. */
static const char* stub_file = NULL;
unsigned char* file_load_sized(const char* name, size_t* size) {
    (void)name;
    if(!stub_file) return NULL;
    *size = strlen(stub_file);
    unsigned char* out = (unsigned char*)malloc(*size + 1);
    memcpy(out, stub_file, *size + 1);
    return out;
}

/* The model stub: no store was heard here, so nothing ever loads, but
   the links the dress asks for stand. */
int kv6_reload(struct kv6_t* kv6, const char* path, float orig_scale) {
    (void)kv6; (void)path; (void)orig_scale;
    return 0;
}
struct kv6_t model_semi = { NULL, 0, 0.05F };
struct kv6_t model_smg = { NULL, 0, 0.05F };
struct kv6_t model_shotgun = { NULL, 0, 0.05F };
struct kv6_t model_spade = { NULL, 0, 0.05F };
struct kv6_t model_grenade = { NULL, 0, 0.05F };
int main(void) {
    assert(smoke_ext_store_count() == 38);
    const struct smoke_store_item* it = smoke_ext_store_item(0);
    assert(it && strcmp(it->sku, "rifle") == 0);
    assert(strcmp(it->name, "Rifle") == 0);
    assert(it->desc[0] == '\0');
    assert(it->price == 0);
    assert(it->shown == 0);
    it = smoke_ext_store_item(35);
    assert(it && strcmp(it->sku, "rpg") == 0);
    assert(strcmp(it->name, "RPG-7") == 0);
    assert(it->price == 400);
    assert(it->shown == 1);
    assert(strcmp(it->desc, "The grenade's own tier.") == 0);
    assert(smoke_ext_store_dress(0) == NULL); /* no store heard */
    assert(smoke_ext_store_tier(0) == -1); /* the stock table stands */
    assert(smoke_ext_store_thumb(26) == NULL); /* the pak gives no file */
    assert(smoke_ext_store_item(-1) == NULL);
    assert(log_calls == 1);
    assert(strcmp(log_last, "Mode store: no TowerDefense/store/items.txt, the catalogue stands") == 0);
    puts("Mode store without a pak tests passed");
    return 0;
}
'''
    c = Path(d) / 'store_cards_missing_test.c'
    exe = Path(d) / 'store_cards_missing_test'
    c.write_text(harness)
    subprocess.run([cc, '-std=c99', '-Wall', '-Wextra', '-Werror',
                    '-I' + str(stub), '-I' + str(root / 'src'),
                    '-include', str(stub / 'common.h'),
                    '-include', str(stub / 'file.h'),
                    '-include', str(stub / 'log.h'),
                    '-include', str(stub / 'model.h'),
                    str(c), str(root / 'src/smoke_ext_store.c'),
                    str(root / 'src/smoke_ext.c'),
                    '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
# The outfit phase wires into the player chain like the phases before it:
# the picks go through the helper, the corpse keeps the outfit it died
# in, the handlers store raw ids, and the boss kick lands on the local
# velocity.
player_c = (root / 'src/player.c').read_text()
assert '#include "smoke_ext_outfits.h"' in player_c
for part_name in ('SMOKE_OUTFIT_DEAD', 'SMOKE_OUTFIT_HEAD', 'SMOKE_OUTFIT_TORSO',
                  'SMOKE_OUTFIT_TORSOC', 'SMOKE_OUTFIT_ARMS', 'SMOKE_OUTFIT_LEG',
                  'SMOKE_OUTFIT_LEGC', 'SMOKE_OUTFIT_LEGRIGHT', 'SMOKE_OUTFIT_LEGRIGHTC'):
    assert 'smoke_ext_outfits_part(p->outfit, id, ' + part_name in player_c
assert 'smoke_ext_outfits_part(c->outfit, c->player_id, SMOKE_OUTFIT_DEAD' in player_c
assert 'corpses[slot].outfit = p->outfit;' in player_c
assert 'zombie_team' not in player_c
assert 'return outfit == 1 ? 1 : 0;' not in player_c
assert 'player_outfit_overrides[player_id] = outfit;' in player_c
assert 'player_team_outfits[team] = outfit;' in player_c
player_h = (root / 'src/player.h').read_text()
corpse_entry = player_h[player_h.index('struct CorpseEntry'): ]
corpse_entry = corpse_entry[: corpse_entry.index('};')]
assert 'unsigned char outfit;' in corpse_entry
outfits_c = (root / 'src/smoke_ext_outfits.c').read_text()
assert 'TowerDefense/kv6/Player/%s/%s' in outfits_c
# The zombie outfits carry their own tools, and the store dresses the
# local player's guns with the tiers the wire says are owned.
assert 'smoke_ext_outfits_tool(unsigned char outfit, int player_id)' in outfits_c
assert 'Pickaxe.kv6' in outfits_c and 'Spade.kv6' in outfits_c
assert '#include "smoke_ext_store.h"' in player_c
assert 'smoke_ext_outfits_tool(p->outfit, id)' in player_c
assert player_c.count('smoke_ext_store_dress(') == 5
assert player_c.count('id == local_player_id') >= 4
assert 'ZombieGrunt1' in outfits_c and 'ZombieBoomer' in outfits_c
assert outfits_c.count('0.1F') == 1
assert 'log_info("Outfit set %s: %d/%d parts"' in outfits_c
network_c = (root / 'src/network.c').read_text()
assert '#define PACKET_CRUSH_KICK_ID 40' in network_c
assert 'static void read_PacketCrushKick' in network_c
assert 'packets[PACKET_CRUSH_KICK_ID] = read_PacketCrushKick;' in network_c
assert 'p->physics.velocity.x += kick[0];' in network_c
assert 'p->physics.velocity.z += kick[1];' in network_c
assert 'p->physics.velocity.y > -kick[2]' in network_c
cmake4 = (root / 'src/CMakeLists.txt').read_text()
assert 'smoke_ext_outfits.c' in cmake4
dev2 = (root / 'dev.sh').read_text()
assert 'SKIN_ASSETS' not in dev2
assert (root / 'resources/TowerDefense/kv6/Player/ZombieGrunt1/Head.kv6').exists()
assert (root / 'resources/TowerDefense/kv6/Player/ZombieGrunt1/Spade.kv6').exists()
gitignore = (root / '.gitignore').read_text()
assert 'resources/TowerDefense/' not in gitignore

# The store phase: the sixth sub lights the HUD, and the pak's own words
# ride the /tips command off the wire.
smoke_h2 = (root / 'src/smoke_ext.h').read_text()
assert '#define SMOKE_SUB_STORE 6' in smoke_h2
assert 'const struct smoke_store* smoke_ext_store(void);' in smoke_h2
smoke_c2 = (root / 'src/smoke_ext.c').read_text()
assert 'case SMOKE_SUB_STORE: return parse_store(data + 1, len - 1);' in smoke_c2
assert 'return store.received ? &store : NULL;' in smoke_c2
intro_h2 = (root / 'src/smoke_ext_intro.h').read_text()
assert 'SMOKE_INTRO_CARD' in intro_h2 and 'SMOKE_INTRO_HEADING' in intro_h2
assert 'smoke_ext_intro_intercept_chat' in intro_h2
intro_c2 = (root / 'src/smoke_ext_intro.c').read_text()
assert 'TowerDefense/store/intro.txt' in intro_c2
assert '"/tips"' in intro_c2
hud_c2 = (root / 'src/hud.c').read_text()
assert '#include "smoke_ext_intro.h"' in hud_c2
assert 'hud_td_render(scalef);' in hud_c2
assert 'td_page_piece' in hud_c2
assert 'smoke_ext_store()' in hud_c2
assert 'ZC %d' in hud_c2
network_c2 = (root / 'src/network.c').read_text()
assert '#include "smoke_ext_intro.h"' in network_c2
assert 'smoke_ext_intro_intercept_chat(text)) return;' in network_c2
cmake5 = (root / 'src/CMakeLists.txt').read_text()
assert 'smoke_ext_intro.c' in cmake5
dev3 = (root / 'dev.sh').read_text()
assert 'STORE_ASSETS' not in dev3 and 'store_src' not in dev3
assert (root / 'resources/TowerDefense/store/intro.txt').exists()
assert (root / 'resources/TowerDefense/store/items.txt').exists()
gitignore2 = (root / '.gitignore').read_text()
assert 'resources/TowerDefense/' not in gitignore2

# The page stands upright in the GL's own coordinates and the cards
# carry their heads.
outfits_c2 = (root / 'src/smoke_ext_outfits.c').read_text()
assert 'smoke_ext_outfits_intro_head' in outfits_c2
assert '{"Healer", 5},' in outfits_c2
hud_c3 = (root / 'src/hud.c').read_text()
assert 'texture_draw_empty(0.0F, page_h, page_w, page_h);' in hud_c3
assert 'static void td_head_render(' in hud_c3
assert 'smoke_ext_outfits_intro_head(name);' in hud_c3
assert 'matrix_ortho(matrix_projection, 0.0, settings.window_width' in hud_c3
assert 'matrix_translate(matrix_model, x + size * 0.5F, y - size * 0.5F, 0.0F);' in hud_c3
assert 'float page_top = page_h - 44.0F * scalef;' in hud_c3
assert 'font_centered(page_w * 0.5F, 26.0F, 16.0F,' in hud_c3
assert 'window_height - 30.0F * scalef' in hud_c3
outfits_h3 = (root / 'src/smoke_ext_outfits.h').read_text()
assert 'smoke_ext_outfits_intro_head(const char* name);' in outfits_h3
assert 'glx_use_default_shader();' in hud_c3
assert 'glx_batch2d_flush();' in hud_c3
assert 'kv6_render(head, 0);' in hud_c3


# The store's window: the pak's cards, the wire's prices, /buy to the server.
store_h2 = (root / 'src/smoke_ext_store.h').read_text()
assert '#define SMOKE_STORE_CATALOG 38' in store_h2
assert 'SMOKE_STORE_GUNS = 0' in store_h2
assert 'unsigned char shown;' in store_h2
assert 'struct kv6_t* smoke_ext_store_thumb(int index);' in store_h2
assert 'struct kv6_t* smoke_ext_store_dress(int gun);' in store_h2
assert 'int smoke_ext_store_tier(int gun);' in store_h2
store_c2 = (root / 'src/smoke_ext_store.c').read_text()
assert 'TowerDefense/store/items.txt' in store_c2
assert 'Mode store: %d cards read from TowerDefense/store/items.txt' in store_c2
assert 'Mode store: no TowerDefense/store/items.txt, the catalogue stands' in store_c2
assert 'TowerDefense/kv6/WeaponMods/%s' in store_c2
assert '{35, 4, 1, "GrenadeRPG", "Weapon.kv6"}' in store_c2
assert '{26, 0, 2, "RifleLvl2", "Weapon.kv6"}' in store_c2
assert 'int smoke_ext_store_tier(int gun) {' in store_c2
# The weapon's own numbers climb the same ladder the server fights by:
# the M14's five at the floor, the store's rungs above it, and the
# magazine re-reads the ladder when the wire re-rungs it, not only at
# the respawn.
weapon_c2 = (root / 'src/weapon.c').read_text()
assert '#include "smoke_ext_store.h"' in weapon_c2
assert 'static const int weapon_tier_clip[3][4] = {' in weapon_c2
assert '{5, 7, 10, 12},' in weapon_c2
assert '{18, 24, 32, 240},' in weapon_c2
assert '{6, 8, 12, 12},' in weapon_c2
assert 'static const int weapon_tier_stock[3][4] = {' in weapon_c2
assert 'const int tier = smoke_ext_store_tier(gun);' in weapon_c2
assert weapon_c2.count('const int tier = smoke_ext_store_tier(gun);') == 4  # clip, reserve, cadence, kick
assert 'static int weapon_tier_last = -1;' in weapon_c2
assert 'weapon_reload_inprogress = 0;' in weapon_c2
hud_c4 = (root / 'src/hud.c').read_text()
assert '#include "smoke_ext_store.h"' in hud_c4
assert 'td_store_render(scalef);' in hud_c4
assert 'static bool td_store_near_core(' in hud_c4
assert 'td_store_near_core(td_store)' in hud_c4
# The single shelf: the tiers alone, no tabs, their squares drawn.
assert 'td_store_tab' not in hud_c4
assert 'if(!it || !it->shown)' in hud_c4
# The shelf reads XRspades' own order: the class the player stands in
# first, its rungs in tier order, then the grenade's dress, then the
# spade's, and the other classes' rungs veiled and grey. A rung owned
# stays off it, and only the standing class wears a Buy.
assert 'static const int td_store_rungs[5][4]' in hud_c4
assert 'td_store->weapon <= 2' in hud_c4
assert 'if(td_store_level(td_store, i) >= 1)' in hud_c4
assert 'bool greyed = td_store_group[s][1] != 0;' in hud_c4
assert 'glColor4f(0.0F, 0.0F, 0.0F, 0.55F);' in hud_c4
assert 'float row_h = 108.0F;' in hud_c4
assert 'float thumb_h = 92.0F;' in hud_c4
assert 'if(!greyed && td_store_buy_count' in hud_c4
assert 'smoke_ext_store_thumb(i)' in hud_c4
assert 'td_head_render(thumb,' in hud_c4
assert '"/buy %s"' in hud_c4
assert 'network_send_chat(CHAT_ALL, cmd);' in hud_c4
assert 'td_store_open || chat_input_mode != CHAT_NO_INPUT' in hud_c4
assert 'td_store_click((float)x, (float)y);' in hud_c4
# The menu key stands the store up in the pie's place near the core.
assert hud_c4.count('td_store_near_core(td_store)') == 2
assert "the store stands up in the pie's place" in hud_c4
assert 'td_store_close();' in hud_c4
cmake6 = (root / 'src/CMakeLists.txt').read_text()
assert 'smoke_ext_store.c' in cmake6

# The mode's own voice - the store's verdicts, the waves' telling -
# rides the system chat the KickReason packet carries from the
# server's pseudo-player: the word stands in the chat, and only the
# last of it becomes the disconnect notice.
network_c3 = (root / 'src/network.c').read_text()
chat_sys = network_c3[network_c3.index('case CHAT_SYSTEM:'):]
chat_sys = chat_sys[:chat_sys.index('case CHAT_ALL:')]
assert '// dont add message to chat' not in network_c3
assert 'network_custom_reason[reason_len] = 0;' in chat_sys
assert 'return;' not in chat_sys

# The boss phase: the wire's balls drawn as their parts. The parse rides
# the main parser, the models sit in the TowerDefense tree, and the
# wiring is one line each in main.c. The tentacles, the blood, the death
# burst and the damage numbers wait on their own passes.
assert '#define SMOKE_SUB_BOSS_FULL 7' in smoke_h2
assert 'struct smoke_boss {' in smoke_h2
assert 'void smoke_ext_boss_update(float dt);' in smoke_h2
assert 'void smoke_ext_boss_render(void);' in smoke_h2
assert 'case SMOKE_SUB_BOSS_FULL: return parse_boss_full(data + 1, len - 1);' in smoke_c2
assert 'case SMOKE_SUB_BOSS_MOVE: return parse_boss_move(data + 1, len - 1);' in smoke_c2
assert 'case SMOKE_SUB_BOSS_DAMAGE: return parse_boss_damage(data + 1, len - 1);' in smoke_c2
boss_c = (root / 'src/smoke_ext_boss.c').read_text()
assert 'TowerDefense/kv6/Player/%s/%s' in boss_c
assert '"ZombieGrunt1", "ZombieGrunt2", "ZombieGrunt3", "ZombieBoomer",' in boss_c
assert 'matrix_pointAt(matrix_model, ox, oy, oz);' in boss_c
assert 'map_object_visible' in boss_c
assert 'BOSS_RADIUS = 2.8f' in boss_c
main_c3 = (root / 'src/main.c').read_text()
assert main_c3.count('smoke_ext_boss_update(PHYSICS_STEP_TIME);') == 1
assert main_c3.count('smoke_ext_boss_render();') == 1
cmake7 = (root / 'src/CMakeLists.txt').read_text()
assert 'smoke_ext_boss.c' in cmake7

# The boss's own passes ride the same module: the tentacles grow out
# of the wire ids the way XRSpades seeds its pulses, tinted with the
# Boomer's own reds; the two seekers aim at the near local player;
# and the blood pours while it rolls and gushes when the wire's hp
# falls. Compile the module against stub headers and recorders, then
# check the chain's seats, the fury blink, the seekers' gate and the
# blood's paces.
with tempfile.TemporaryDirectory() as d:
    stub = Path(d) / 'stub'
    stub.mkdir()
    (stub / 'common.h').write_text(
        '#ifndef COMMON_H\n#define COMMON_H\n'
        '#define min(a, b) ((a) < (b) ? (a) : (b))\n'
        '#define max(a, b) ((a) > (b) ? (a) : (b))\n'
        '#define rgba(r, g, b, a) ((((unsigned)(a) & 0xFFU) << 24) | (((unsigned)(b) & 0xFFU) << 16) \\\n'
        '                        | (((unsigned)(g) & 0xFFU) << 8) | ((unsigned)(r) & 0xFFU))\n'
        '/* The xray pass words, the way glew lends them. */\n'
        'typedef unsigned int GLenum;\n'
        'typedef unsigned char GLboolean;\n'
        'typedef int GLint;\n'
        '#define GL_FALSE 0\n#define GL_TRUE 1\n#define GL_ZERO 0\n'
        '#define GL_BLEND 0x0BE2\n#define GL_GREATER 4\n'
        '#define GL_DEPTH_FUNC 0x0B74\n#define GL_DEPTH_WRITEMASK 0x0B72\n'
        '#define GL_BLEND_SRC 0x0BE1\n#define GL_BLEND_DST 0x0BE0\n'
        'void glEnable(GLenum cap);\nvoid glDisable(GLenum cap);\n'
        'void glBlendFunc(GLenum sfactor, GLenum dfactor);\n'
        'void glDepthFunc(GLenum func);\nvoid glDepthMask(GLboolean flag);\n'
        'GLboolean glIsEnabled(GLenum cap);\n'
        'void glGetIntegerv(GLenum pname, GLint* params);\n'
        'void glGetBooleanv(GLenum pname, GLboolean* params);\n'
        '#endif\n')
    (stub / 'map.h').write_text(
        '#ifndef MAP_H\n#define MAP_H\n'
        '#include <stdbool.h>\n'
        'int map_object_visible(float x, float y, float z);\n'
        '#endif\n')
    (stub / 'matrix.h').write_text(
        '#ifndef MATRIX_H\n#define MATRIX_H\n'
        'typedef float mat4[16];\n'
        'extern mat4 matrix_model;\n'
        'void matrix_push(mat4 m);\n'
        'void matrix_pop(mat4 m);\n'
        'void matrix_translate(mat4 m, float x, float y, float z);\n'
        'void matrix_rotate(mat4 m, float angle, float x, float y, float z);\n'
        'void matrix_pointAt(mat4 m, float dx, float dy, float dz);\n'
        'void matrix_upload(void);\n'
        'void matrix_scale3(mat4 m, float s);\n'
        '#endif\n')
    (stub / 'model.h').write_text(
        '#ifndef MODEL_H\n#define MODEL_H\n'
        '#include <stdint.h>\n'
        'struct kv6_voxel { uint16_t x, y, z; uint8_t visfaces; uint32_t color; };\n'
        'struct kv6_t { uint16_t xsiz, ysiz, zsiz; float xpiv, ypiv, zpiv; float scale; '
        'int voxel_count; struct kv6_voxel* voxels; };\n'
        'int kv6_reload(struct kv6_t* kv6, const char* path, float orig_scale);\n'
        'void kv6_render(struct kv6_t* kv6, unsigned char team);\n'
        'void kv6_calclight(int x, int y, int z);\n'
        '#endif\n')
    (stub / 'particle.h').write_text(
        '#ifndef PARTICLE_H\n#define PARTICLE_H\n'
        'void particle_create(unsigned int color, float x, float y, float z, float velocity, '
        'float velocity_y, int amount, float min_size, float max_size);\n'
        '#endif\n')
    (stub / 'player.h').write_text(
        '#ifndef PLAYER_H\n#define PLAYER_H\n'
        'struct Position { float x, y, z; };\n'
        'struct Player { unsigned char alive, connected; '
        'struct { struct Position eye; } physics; };\n'
        'extern struct Player players[256];\n'
        'extern unsigned char local_player_id;\n'
        'extern unsigned char local_player_grenades;\n'
        '#endif\n')
    (stub / 'config.h').write_text(
        '#ifndef CONFIG_H\n#define CONFIG_H\n'
        'struct config_stub { int damage_numbers; int boss_xray; };\nextern struct config_stub settings, settings_tmp;\n'
        '#endif\n')
    harness = r'''
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "smoke_ext.h"
#include "common.h"
#include "map.h"
#include "matrix.h"
#include "model.h"
#include "particle.h"
#include "player.h"

/* The recorders stand in for the engine: the transforms remember
   their arguments, every load stands a small model up, and
   kv6_render snapshots each model and the seat it drew at. */
mat4 matrix_model;
static int pushes, pops;
static float last_tx, last_ty, last_tz;
void matrix_push(mat4 m) { (void)m; pushes++; }
void matrix_pop(mat4 m) { (void)m; pops++; }
void matrix_translate(mat4 m, float x, float y, float z) { (void)m; last_tx = x; last_ty = y; last_tz = z; }
void matrix_rotate(mat4 m, float angle, float x, float y, float z) { (void)m; (void)angle; (void)x; (void)y; (void)z; }
void matrix_pointAt(mat4 m, float x, float y, float z) { (void)m; (void)x; (void)y; (void)z; }
void matrix_upload(void) {}
static float scales[80];
static int scale_calls;
void matrix_scale3(mat4 m, float s) { (void)m; if(scale_calls < 80) scales[scale_calls] = s; scale_calls++; }
int map_object_visible(float x, float y, float z) { (void)x; (void)y; (void)z; return 1; }

/* Every load stands the same two-voxel model up: the boss outfits for
   the pieces, and the two tentacle copies, told apart by name. */
static int reloads;
static struct kv6_t* tent_a;
static struct kv6_t* tent_b;
int kv6_reload(struct kv6_t* kv6, const char* path, float orig_scale) {
    (void)path;
    kv6->xsiz = 12; kv6->ysiz = 24; kv6->zsiz = 20;
    kv6->scale = orig_scale;
    kv6->xpiv = 6.0F; kv6->ypiv = 12.0F; kv6->zpiv = 10.0F;
    kv6->voxel_count = 2;
    kv6->voxels = malloc(sizeof(struct kv6_voxel) * 2);
    assert(kv6->voxels);
    kv6->voxels[0].x = 0; kv6->voxels[0].y = 0; kv6->voxels[0].z = 0;
    kv6->voxels[0].visfaces = 0x3F; kv6->voxels[0].color = 0x80040404U;
    kv6->voxels[1].x = 2; kv6->voxels[1].y = 2; kv6->voxels[1].z = 9;
    kv6->voxels[1].visfaces = 0x3F; kv6->voxels[1].color = 0x80d4d4d4U;
    if(strstr(path, "Tentacle") != NULL) {
        if(!tent_a) tent_a = kv6;
        else if(!tent_b) tent_b = kv6;
    }
    reloads++;
    return 0;
}

static int render_calls;
static struct kv6_t* render_model[80];
static float render_x[80], render_y[80], render_z[80];
void kv6_render(struct kv6_t* kv6, unsigned char team) {
    (void)team;
    assert(render_calls < 80);
    render_model[render_calls] = kv6;
    render_x[render_calls] = last_tx;
    render_y[render_calls] = last_ty;
    render_z[render_calls] = last_tz;
    render_calls++;
}
void kv6_calclight(int x, int y, int z) { (void)x; (void)y; (void)z; }

/* The xray pass's own recorders: the GL state the silhouette borrows.
   The blend's zero pair and the depth's Greater word are counted, the
   blend lent and put back, and the state the pass saves is answered. */
struct config_stub settings, settings_tmp;
static int gl_blend_calls, gl_zero_pairs, gl_greater_calls, gl_depthmask_off;
static int gl_enable_blend, gl_disable_blend;
void glEnable(GLenum cap) { if(cap == GL_BLEND) gl_enable_blend++; }
void glDisable(GLenum cap) { if(cap == GL_BLEND) gl_disable_blend++; }
void glBlendFunc(GLenum sfactor, GLenum dfactor) {
    gl_blend_calls++;
    if(sfactor == GL_ZERO && dfactor == GL_ZERO) gl_zero_pairs++;
}
void glDepthFunc(GLenum func) { if(func == GL_GREATER) gl_greater_calls++; }
void glDepthMask(GLboolean flag) { if(!flag) gl_depthmask_off++; }
GLboolean glIsEnabled(GLenum cap) { (void)cap; return 0; }
void glGetIntegerv(GLenum pname, GLint* params) { (void)pname; *params = 1; }
void glGetBooleanv(GLenum pname, GLboolean* params) { (void)pname; *params = 1; }

/* The blood's recorder: every drop's colour, seat and shape. */
static int particle_calls;
static unsigned int part_color;
static float part_x, part_y, part_z, part_vel, part_vy, part_min, part_max;
void particle_create(unsigned int color, float x, float y, float z, float velocity, float velocity_y,
                     int amount, float min_size, float max_size) {
    (void)amount;
    particle_calls++;
    part_color = color;
    part_x = x; part_y = y; part_z = z;
    part_vel = velocity; part_vy = velocity_y;
    part_min = min_size; part_max = max_size;
}

struct Player players[256];
unsigned char local_player_id = 0;
unsigned char local_player_grenades = 3;

/* The wire's own number, told where it landed: the recorder the sub 9
   handler hands the shooter's damage to. */
static int damage_add_calls;
static int damage_add_victim;
static int damage_add_amount;
static float damage_add_x, damage_add_y, damage_add_z;
void damagenumbers_add(int victim_id, int damage, float x, float y, float z) {
    damage_add_calls++;
    damage_add_victim = victim_id;
    damage_add_amount = damage;
    damage_add_x = x;
    damage_add_y = y;
    damage_add_z = z;
}

/* The module's own dice, mirrored: the xorshift the pulses keep. */
static unsigned int xs(unsigned int* s) {
    *s ^= *s << 13;
    *s ^= *s >> 17;
    *s ^= *s << 5;
    return *s;
}

int main(void) {
    const float TAU = 6.28318530718f;
    uint8_t pkt[1024];

    /* Nothing on the wire: nothing draws. */
    smoke_ext_boss_update(1.0F);
    smoke_ext_boss_render();
    assert(render_calls == 0 && particle_calls == 0);
    smoke_ext_set_negotiated(true);

    /* One live arm on a still ball (roll 0): the tentacle the arm
       grows pulses on its own seeded beat out of the sunk centre. */
    size_t m = 0;
    pkt[m++] = SMOKE_SUB_BOSS_FULL;
    pkt[m++] = 1;
    pkt[m++] = 3;                 /* id 3 */
    pkt[m++] = 32; pkt[m++] = 0;  /* x: 4 blocks */
    pkt[m++] = 16; pkt[m++] = 0;  /* y: 2 blocks */
    pkt[m++] = 24;                /* z: 6 blocks -> client y 57 */
    pkt[m++] = 32;                /* yaw: pack 32 */
    pkt[m++] = 0;                 /* roll 0: no spin, no pour */
    pkt[m++] = 0;                 /* no fury, no chase */
    pkt[m++] = 50; pkt[m++] = 0;  /* hp */
    pkt[m++] = 50; pkt[m++] = 0;  /* hp_max */
    pkt[m++] = 1;                 /* one piece */
    pkt[m++] = 0x05;              /* variant 0, part 2 (Arm), alive */
    pkt[m++] = 64;                /* theta: pack 64 = pi/2 */
    pkt[m++] = 127;               /* phi: about the equator */
    pkt[m++] = 0;                 /* orient */
    assert(smoke_ext_receive(pkt, m));

    /* the pulse the arm's tentacle keeps: the same seed the module
       draws, aged onto the pulse's own swell (u = 0.05) */
    unsigned int s = 0x9E3779B9u * 3u + 0x85EBCA6Bu;
    const float period = 8.0f + (float)(xs(&s) >> 8) * (7.0f / 16777216.0f);
    const float phase = (float)(xs(&s) >> 8) * (1.0f / 16777216.0f);
    const float bow_a = (float)(xs(&s) >> 8) * (TAU / 16777216.0f);
    const float age = (1.0f + 0.05f - phase) * period;
    float aged = 0.0f;
    while(aged < age) {
        const float step = age - aged > 0.1f ? 0.1f : age - aged;
        smoke_ext_boss_update(step);
        aged += step;
    }
    smoke_ext_boss_render();

    /* The loads: fifty-four outfit parts, then the two tinted
       tentacle copies. The kv6 ships neutral greys; the copies wear
       the Boomer's own red and dim red, each voxel's alpha byte
       kept, and the pivots stand on the measured box centre - the
       two voxels at (0,0,0) and (2,2,9) box to (1, 4.5, 1) in the
       model's own axes (the file's z the model's y, its y the z). */
    assert(reloads == 56);
    assert(tent_a && tent_b && tent_a != tent_b);
    assert(tent_a->voxels[0].color == 0x80FF2020U);
    assert(tent_a->voxels[1].color == 0x80FF2020U);
    assert(tent_b->voxels[0].color == 0x808F1010U);
    assert(tent_b->voxels[1].color == 0x808F1010U);
    assert(tent_a->xpiv == 1.0f && tent_a->zpiv == 4.5f && tent_a->ypiv == 1.0f);
    assert(tent_b->xpiv == 1.0f && tent_b->zpiv == 4.5f && tent_b->ypiv == 1.0f);

    /* the chain: the harness mirrors the module's own arithmetic -
       the bearing, the seeded bow, the strand, the grown share - and
       counts and seats the segments it should draw */
    const float theta = 64.0f * (TAU / 256.0f);
    const float phi = (127.0f * (180.0f / 255.0f) - 90.0f) * (TAU / 360.0f);
    const float st = sinf(theta), ct = cosf(theta);
    const float cp = cosf(phi), sp = sinf(phi);
    const float dx = st * cp, dy = sp, dz = ct * cp;
    const float limb_len = 20.0f * 0.1f; /* the stub's zsiz at the parts' scale */
    const float strand = 2.8f + limb_len;
    float b1x = dz, b1y = 0.0f, b1z = -dx;
    float b1l2 = b1x * b1x + b1y * b1y + b1z * b1z;
    if(b1l2 < 0.001f) { b1x = 1.0f; b1l2 = 1.0f; }
    const float b1l = sqrtf(b1l2);
    b1x /= b1l; b1z /= b1l;
    const float b2x = dy * b1z - dz * b1y, b2y = dz * b1x - dx * b1z, b2z = dx * b1y - dy * b1x;
    const float b2l = sqrtf(b2x * b2x + b2y * b2y + b2z * b2z);
    const float bwd = b2l > 0.0001f ? b2l : 1.0f;
    const float bc = cosf(bow_a) * 0.35f / bwd, bs = sinf(bow_a) * 0.35f / bwd;
    const float bwx = b1x * bc + b2x * bs, bwy = b1y * bc + b2y * bs, bwz = b1z * bc + b2z * bs;
    const int n = (int)(strand / 0.25f + 0.5f) > 16 ? 16
        : ((int)(strand / 0.25f + 0.5f) < 6 ? 6 : (int)(strand / 0.25f + 0.5f));
    float u = fmodf(age / period + phase, 1.0f);
    if(u < 0.0f) u += 1.0f;
    const float g = u >= 0.22f ? 0.0f : sinf(0.5f * TAU * (u / 0.22f));
    int expect = 0;
    while(expect < n && ((float)expect / n + (float)(expect + 1) / n) * 0.5f <= g) ++expect;
    /* the piece first, then the chain, at every seat the spine names */
    assert(render_calls == 1 + expect);
    assert(render_model[0] != tent_a && render_model[0] != tent_b);
    const float base_x = 4.0f, base_y = 57.0f - 1.0f, base_z = 2.0f;
    assert(scale_calls == expect);   /* the chain alone wears the scale */
    for(int i = 0; i < expect; ++i) {
        const float s0 = (float)i / n, s1 = (float)(i + 1) / n;
        const float p0x = dx * (strand * s0) + bwx * (strand * s0 * s0);
        const float p0y = dy * (strand * s0) + bwy * (strand * s0 * s0);
        const float p0z = dz * (strand * s0) + bwz * (strand * s0 * s0);
        const float p1x = dx * (strand * s1) + bwx * (strand * s1 * s1);
        const float p1y = dy * (strand * s1) + bwy * (strand * s1 * s1);
        const float p1z = dz * (strand * s1) + bwz * (strand * s1 * s1);
        assert(fabsf(render_x[1 + i] - (base_x + (p0x + p1x) * 0.5f)) < 1e-3f);
        assert(fabsf(render_y[1 + i] - (base_y + (p0y + p1y) * 0.5f)) < 1e-3f);
        assert(fabsf(render_z[1 + i] - (base_z + (p0z + p1z) * 0.5f)) < 1e-3f);
        assert(render_model[1 + i] == tent_a);   /* at rest: the Boomer's red */
        const float size = 1.0f - 0.45f * (s0 + s1) * 0.5f;
        assert(fabsf(scales[i] - (0.25f * 1.8f * size / 10.0f)) < 1e-5f);
    }
    assert(pushes == pops);

    /* The silhouette: the same ball again, the piece drawn twice -
       once plain, once behind the world's own depth - and the zero
       pair, the Greater word and the blend lent and put back each
       counted once. The tentacles keep their own colours: the chain
       draws on neither pass. */
    settings.boss_xray = 1;
    render_calls = 0; scale_calls = 0; pushes = 0; pops = 0;
    gl_blend_calls = 0; gl_zero_pairs = 0; gl_greater_calls = 0;
    gl_depthmask_off = 0; gl_enable_blend = 0; gl_disable_blend = 0;
    smoke_ext_boss_render();
    assert(render_calls == 2 + expect);   /* the piece twice, the chain once */
    assert(gl_zero_pairs == 1 && gl_greater_calls == 1);
    assert(gl_depthmask_off == 1);
    assert(gl_enable_blend == 1 && gl_disable_blend == 1);
    assert(gl_blend_calls == 2);          /* the zero pair, then the restore */
    assert(scale_calls == expect && pushes == pops);
    settings.boss_xray = 0;
    render_calls = 0; scale_calls = 0; pushes = 0; pops = 0;
    smoke_ext_boss_render();
    assert(render_calls == 1 + expect);   /* the plain word again */

    /* Past the grown share the chain is gone: age onto u = 0.30,
       where the pulse has already drawn the tentacle back in. */
    const float age2 = (1.0f + 0.30f - phase) * period;
    while(aged < age2) {
        const float step = age2 - aged > 0.1f ? 0.1f : age2 - aged;
        smoke_ext_boss_update(step);
        aged += step;
    }
    render_calls = 0;
    scale_calls = 0;
    smoke_ext_boss_render();
    assert(render_calls == 1 && scale_calls == 0);   /* the piece alone */

    /* The fury blinks the tentacles between its reds: the move's flag
       lights it, and a sweep of the beat shows both shades drawn. */
    m = 0;
    pkt[m++] = SMOKE_SUB_BOSS_MOVE;
    pkt[m++] = 1;
    pkt[m++] = 3;
    pkt[m++] = 32; pkt[m++] = 0;
    pkt[m++] = 16; pkt[m++] = 0;
    pkt[m++] = 24;
    pkt[m++] = 32;
    pkt[m++] = 0;
    pkt[m++] = 0x02;              /* fury */
    pkt[m++] = 50; pkt[m++] = 0;
    assert(smoke_ext_receive(pkt, m));
    int saw_red = 0, saw_dark = 0;
    for(int t = 0; t < 100 && !(saw_red && saw_dark); ++t) {
        smoke_ext_boss_update(0.02f);
        aged += 0.02f;
        render_calls = 0;
        smoke_ext_boss_render();
        for(int i = 0; i < render_calls; ++i) {
            if(render_model[i] == tent_a) saw_red = 1;
            if(render_model[i] == tent_b) saw_dark = 1;
        }
    }
    assert(saw_red && saw_dark);

    /* The two seekers aim at the local player while they stand
       within the trigger range, and back out once they leave: a
       ball with no limbs draws the pair alone, both in the resting
       red, every chain of the pulse drawn. */
    m = 0;
    pkt[m++] = SMOKE_SUB_BOSS_FULL;
    pkt[m++] = 1;
    pkt[m++] = 3;
    pkt[m++] = 32; pkt[m++] = 0;
    pkt[m++] = 16; pkt[m++] = 0;
    pkt[m++] = 24;
    pkt[m++] = 32;
    pkt[m++] = 0;
    pkt[m++] = 0;                 /* fury off again */
    pkt[m++] = 50; pkt[m++] = 0;
    pkt[m++] = 50; pkt[m++] = 0;
    pkt[m++] = 0;                 /* no pieces */
    assert(smoke_ext_receive(pkt, m));
    players[0].connected = 1;
    players[0].alive = 1;
    players[0].physics.eye.x = 9.0f;   /* 5, 3, 0 off the sunk centre */
    players[0].physics.eye.y = 59.0f;
    players[0].physics.eye.z = 2.0f;
    smoke_ext_boss_update(1.0f);  /* the growth swells to full */
    int saw_pair = 0;
    for(int t = 0; t < 120 && !saw_pair; ++t) {
        smoke_ext_boss_update(0.02f);
        render_calls = 0;
        smoke_ext_boss_render();
        /* the pair's full pulse: two chains of nine segments, both
           tentacles, every one of them the resting red */
        if(render_calls == 18) {
            saw_pair = 1;
            for(int i = 0; i < 18; ++i) assert(render_model[i] == tent_a);
        }
    }
    assert(saw_pair);
    /* out of range: the growth drains, and a second of frames draws
       nothing at all */
    players[0].physics.eye.x = 200.0f;
    players[0].physics.eye.y = 200.0f;
    players[0].physics.eye.z = 200.0f;
    smoke_ext_boss_update(1.0f);
    for(int t = 0; t < 50; ++t) {
        smoke_ext_boss_update(0.02f);
        render_calls = 0;
        smoke_ext_boss_render();
        assert(render_calls == 0);
    }

    /* The blood. The pour rides the roll: eighty drops a second
       while it rolls, out of the eased centre, none at rest. The
       gush rides the wire's hp: a fall between two moves draws it,
       a rise or a first word draws none, and its size is clamped to
       its bounds. */
    m = 0;
    pkt[m++] = SMOKE_SUB_BOSS_FULL;
    pkt[m++] = 1;
    pkt[m++] = 3;
    pkt[m++] = 32; pkt[m++] = 0;
    pkt[m++] = 16; pkt[m++] = 0;
    pkt[m++] = 24;
    pkt[m++] = 32;
    pkt[m++] = 8;                 /* roll pack 8 = 0.25 rad/s: it rolls */
    pkt[m++] = 0;
    pkt[m++] = 232; pkt[m++] = 3; /* hp 1000 */
    pkt[m++] = 232; pkt[m++] = 3; /* hp_max */
    pkt[m++] = 0;
    assert(smoke_ext_receive(pkt, m));
    particle_calls = 0;
    smoke_ext_boss_update(1.0f);
    assert(particle_calls == 80);   /* the pour alone: the hp rose */
    assert(part_x == 4.0f && part_y == 57.0f && part_z == 2.0f);
    assert(part_vel == 8.0f && part_vy == 0.5f);
    assert(part_min == 0.3f && part_max == 0.4f);
    /* the wound's dark red, jittered: r alone carries, alpha opaque */
    assert((part_color & 0xFFU) >= 112 && (part_color & 0xFFU) <= 143);
    assert(((part_color >> 8) & 0xFFFFU) == 0);
    assert((part_color & 0xFF000000U) == 0xFF000000U);
    /* a fall of 200 hp: fifty drops by the per-point share, clamped to 48 */
    m = 0;
    pkt[m++] = SMOKE_SUB_BOSS_MOVE;
    pkt[m++] = 1;
    pkt[m++] = 3;
    pkt[m++] = 32; pkt[m++] = 0;
    pkt[m++] = 16; pkt[m++] = 0;
    pkt[m++] = 24;
    pkt[m++] = 32;
    pkt[m++] = 0;                 /* at rest: the pour stops */
    pkt[m++] = 0;
    pkt[m++] = 32; pkt[m++] = 3;  /* hp 800 */
    assert(smoke_ext_receive(pkt, m));
    particle_calls = 0;
    smoke_ext_boss_update(1.0f);
    assert(particle_calls == 48);
    assert(part_vel == 9.0f && part_min == 0.35f && part_max == 0.5f);
    /* a hit at all is three drops */
    m = 0;
    pkt[m++] = SMOKE_SUB_BOSS_MOVE;
    pkt[m++] = 1;
    pkt[m++] = 3;
    pkt[m++] = 32; pkt[m++] = 0;
    pkt[m++] = 16; pkt[m++] = 0;
    pkt[m++] = 24;
    pkt[m++] = 32;
    pkt[m++] = 0;
    pkt[m++] = 0;
    pkt[m++] = 22; pkt[m++] = 3;  /* hp 790 */
    assert(smoke_ext_receive(pkt, m));
    particle_calls = 0;
    smoke_ext_boss_update(1.0f);
    assert(particle_calls == 3);
    /* a rise draws nothing */
    m = 0;
    pkt[m++] = SMOKE_SUB_BOSS_MOVE;
    pkt[m++] = 1;
    pkt[m++] = 3;
    pkt[m++] = 32; pkt[m++] = 0;
    pkt[m++] = 16; pkt[m++] = 0;
    pkt[m++] = 24;
    pkt[m++] = 32;
    pkt[m++] = 0;
    pkt[m++] = 0;
    pkt[m++] = 132; pkt[m++] = 3; /* hp 900 */
    assert(smoke_ext_receive(pkt, m));
    particle_calls = 0;
    smoke_ext_boss_update(1.0f);
    assert(particle_calls == 0);

    /* The shooter's own number: sub 9 hands the wire's damage to the
       damage numbers at the hit's own seat, the ball lifted onto the
       0x100 key the marks keep the boss out of the players' way
       under, read with the moves' own arithmetic. */
    m = 0;
    pkt[m++] = SMOKE_SUB_BOSS_DAMAGE;
    pkt[m++] = 3;                 /* ball 3 */
    pkt[m++] = 232; pkt[m++] = 0; /* damage 232 */
    pkt[m++] = 32; pkt[m++] = 0;  /* x: 4 blocks */
    pkt[m++] = 16; pkt[m++] = 0;  /* y: 2 blocks */
    pkt[m++] = 24;                /* z: 6 blocks */
    damage_add_calls = 0;
    assert(smoke_ext_receive(pkt, m));
    assert(damage_add_calls == 1);
    assert(damage_add_victim == 0x100 + 3);
    assert(damage_add_amount == 232);
    assert(fabsf(damage_add_x - 4.0f) < 1e-4f);
    assert(fabsf(damage_add_y - 2.0f) < 1e-4f);
    assert(fabsf(damage_add_z - 6.0f) < 1e-4f);
    assert(!smoke_ext_receive(pkt, m - 1)); /* short: refused */
    assert(damage_add_calls == 1);

    puts("Smoke boss tentacle, seeker and blood tests passed");
    return 0;
}
'''
    c = Path(d) / 'boss_test.c'
    exe = Path(d) / 'boss_test'
    c.write_text(harness)
    # The stubs shadow the real headers by preinclude, the way the
    # phases before them do: the module's own includes resolve to the
    # stubs' guards first.
    subprocess.run([cc, '-std=c99', '-Wall', '-Wextra', '-Werror',
                     '-I' + str(stub), '-I' + str(root / 'src'),
                     '-include', str(stub / 'common.h'),
                     '-include', str(stub / 'particle.h'),
                     '-include', str(stub / 'player.h'),
                     '-include', str(stub / 'map.h'),
                     '-include', str(stub / 'matrix.h'),
                     '-include', str(stub / 'model.h'),
                     '-include', str(stub / 'config.h'),
                     str(c), str(root / 'src/smoke_ext.c'), str(root / 'src/smoke_ext_boss.c'),
                     '-lm', '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

# The boss's own numbers ride the module's words: every constant the
# tentacles, the seekers and the blood keep is XRspades' own.
assert 'TowerDefense/kv6/Boss/Tentacle.kv6' in boss_c
assert boss_c.count('kv6_reload(&boss_tent') == 2
assert '0xFF2020U' in boss_c
assert '0x8F1010U' in boss_c
assert '(i == 0 ? BOSS_TENT_RED : BOSS_TENT_DARK)' in boss_c
assert '(boss_tent[i].voxels[k].color & 0xFF000000U)' in boss_c
assert '0x9E3779B9u * ball->id' in boss_c
assert 'BOSS_TENT_SHOW = 0.22f' in boss_c
assert 'BOSS_TENT_SPACING = 0.25f' in boss_c
assert 'BOSS_TENT_OVERLAP = 1.8f' in boss_c
assert 'BOSS_SEEK_RANGE = 15.0f' in boss_c
assert 'BOSS_SEEK_RATE = 1.7f' in boss_c
assert 'BOSS_SEEK_PULSE = 1.2f' in boss_c
assert 'BOSS_BLOOD_RATE = 80.0f' in boss_c
assert 'BOSS_HURT_PER_HP = 0.25f' in boss_c
assert 'BOSS_HURT_MAX = 48' in boss_c
assert 'particle_create(rgba(r, 0, 0, 255)' in boss_c
assert 'matrix_rotate(matrix_model, -90.0F, 0.0F, 0.0F, 1.0F);' in boss_c
assert 'matrix_scale3(matrix_model, kv);' in boss_c
assert 'boss_tentacles_render(ball, a);' in boss_c
assert 'physics.eye.x - a->x' in boss_c

# The Tower Defense projectiles: the wire's grenades read their kind off
# the thrower - the boss's acid bolt and its fury's head by the ids no
# slot holds, a zombie-team thrower's breath by its team. The acid flies
# the spitter's spitball and lands a pool, never a crater; the head flies
# the boomer's head and bursts the way a grenade bursts.
grenade_h2 = (root / 'src/grenade.h').read_text()
assert '#define GRENADE_THROWER_BOSS_BOLT 254' in grenade_h2
assert '#define GRENADE_THROWER_BOSS_HEAD 255' in grenade_h2
assert 'unsigned char acid;' in grenade_h2
assert 'unsigned char head;' in grenade_h2
grenade_c2 = (root / 'src/grenade.c').read_text()
assert 'TowerDefense/kv6/Player/ZombieSpitter/Grenade.kv6' in grenade_c2
assert 'TowerDefense/kv6/Boss/Head.kv6' in grenade_c2
assert grenade_c2.count('kv6_reload(&grenade_') == 3
assert ', 0.1F);' in grenade_c2
assert 'if(g->acid)' in grenade_c2
assert 'return &model_grenade;' in grenade_c2
assert 'kv6_render(face, g->team);' in grenade_c2

assert 'TowerDefense/wav/AcidSpitImpact.wav' in grenade_c2
assert 'sound_create(SOUND_WORLD, &grenade_acid_sound' in grenade_c2
assert 'particle_create_smoke(0x0F0F0D' in grenade_c2
assert 'g->pos.y + 0.5F' in grenade_c2
network_c2 = (root / 'src/network.c').read_text()
assert 'p->player_id == GRENADE_THROWER_BOSS_BOLT' in network_c2
assert 'p->player_id == GRENADE_THROWER_BOSS_HEAD' in network_c2
assert 'grenade.acid = 1;' in network_c2
assert 'grenade.head = 1;' in network_c2
assert 'player_team_is_zombie(grenade.team)' in network_c2

# The mode's assets stand under one TowerDefense folder, and they ride
# the repo: dev.sh copies none of them from a checkout any more, it only
# sweeps the sounds home and mirrors the tree into the build.
dev4 = (root / 'dev.sh').read_text()
assert 'TURRET_ASSETS' not in dev4 and 'SKIN_ASSETS' not in dev4 and 'MODS_ASSETS' not in dev4
assert 'sounds_dir="resources/TowerDefense/wav"' in dev4 and 'FireTurretMG*.wav' in dev4
assert 'resources/TowerDefense/wav/Turrets/*.wav' in dev4
assert 'rm -rf resources/TowerDefense/wav/Turrets' in dev4
assert 'resources/TowerDefense/store' not in dev4
assert (root / 'resources/TowerDefense/store/intro.txt').exists()
assert (root / 'resources/TowerDefense/store/items.txt').exists()
assert 'cp -rf "resources/TowerDefense" "build/KyroSpades/"' in dev4
assert (root / 'resources/TowerDefense/kv6/Turrets/TurretBaseMG.kv6').exists()
assert (root / 'resources/TowerDefense/kv6/Player/ZombieGrunt1/Head.kv6').exists()
assert (root / 'resources/TowerDefense/kv6/Player/ZombieSpitter/Grenade.kv6').exists()
assert (root / 'resources/TowerDefense/kv6/WeaponMods/RifleLvl1/Weapon.kv6').exists()
gitignore3 = (root / '.gitignore').read_text()
assert 'resources/TowerDefense/' not in gitignore3
assert 'resources/kv6/TowerDefense/' not in gitignore3

# The mode's whole asset tree rides git: every folder stands as a skeleton
# so the assets have a home on every clone, web upload or not. A folder only
# needs the marker while it is empty; once dev.sh or an upload fills it, git
# keeps it on the strength of its files.
for d in (root / 'resources' / 'TowerDefense').rglob('*'):
    if d.is_dir() and not any(d.iterdir()):
        assert (d / '.gitkeep').exists(), str(d)


# The mode's own home screen and the repo's news tiles: the sidebar gains a
# Tower Defense (beta) tile between Aim Trainer and Settings; the screen it
# opens lists the course's maps with their best waves out of the server's
# own record book, holds the friend code for the coop to come and leaves the
# public games list empty until its endpoint exists. The news strip reads
# Banner/news.json out of the game folder - tiles, colours and position
# (the array's order) - instead of the defunct aos.party endpoint.
hud_c5 = (root / 'src/hud.c').read_text()
assert 'hud_nav_button(ctx, &hud_towerdefense, "Tower Defense (beta)")' in hud_c5
assert 'struct hud hud_towerdefense = {' in hud_c5
assert 'server_c("aos://16777373:32890", "Tower Defense", 0)' not in hud_c5
assert 'server_c("aos://16777343:32890", "Tower Defense", 0)' in hud_c5
assert 'towerdefense_scores.txt' in hud_c5
assert 'Termina_FieldsTD' in hud_c5
assert 'hud_textbox(ctx, towerdefense_friend_code, sizeof(towerdefense_friend_code), MU_OPT_NOINTERACT)' in hud_c5  # the beta stood the field down
assert 'towerdefense_coop_url' in hud_c5
assert 'towerdefense_scan_maps' in hud_c5
assert 'hud_serverlist_load_news' in hud_c5
assert 'file_load_sized("Banner/news.json"' in hud_c5
assert 'request_news' not in hud_c5
assert 'http://aos.party' not in hud_c5
hud_h2 = (root / 'src/hud.h').read_text()
assert 'extern struct hud hud_towerdefense;' in hud_h2
config_h2 = (root / 'src/config.h').read_text()
assert 'char towerdefense_dir[256];' in config_h2
config_c2 = (root / 'src/config.c').read_text()
assert 'towerdefense_dir' in config_c2
assert hud_c5.count('hud_towerdefense_init') >= 2
dev5 = (root / 'dev.sh').read_text()
assert 'resources/Banner' in dev5
assert 'resources/news.json' not in dev5
news_json = (root / 'resources' / 'Banner' / 'news.json').read_text()
assert '"caption"' in news_json
assert '"color"' in news_json


# The picker owns the screen: the maps panel stands close to half the
# window whatever the list holds, the public games list gets half the space
# it used to fill, and a Play button joins the picker's selection. The join
# itself runs after the frame is built - Start and Play only request it,
# the one server_c call sits at the end of the render pass.
hud_c6 = (root / 'src/hud.c').read_text()
assert 'settings.window_height * 0.42F' in hud_c6
assert 'settings.window_height * 0.14F' in hud_c6
assert 'towerdefense_join_pending' in hud_c6
assert 'if(mu_button(ctx, "Start"))' in hud_c6
assert '"Selected: %s"' in hud_c6
assert hud_c6.count('server_c("aos://16777343:32890", "Tower Defense", 0)') == 1
assert hud_c6.count('towerdefense_join_pending') == 4  # the beta took the Join's word away


# The picker's buttons render: microui expands a negative cell width from
# where the cell sits, so a filling cell only ever comes LAST in a row -
# the fixed-right convention is {-button_w, -1}, the same one the server
# list's Join/Local row uses, and the friend-code label sits at a positive
# width so the field fills the rest. The XRspades checkout now heads the
# root candidates ahead of the game folder, whose stock lowercase "maps"
# answered for "Maps" on Windows and put shot0560.vxl in the roster.
hud_c7 = (root / 'src/hud.c').read_text()
assert 'mu_layout_row(ctx, 2, (int[]) {-start_w, -1}, 0);' in hud_c7
assert 'mu_layout_row(ctx, 3, (int[]) {code_w, -join_w, -1}, 0);' in hud_c7
assert 'mu_button_ex(ctx, "Hold your ground against endless waves of zombies.", 0, MU_OPT_NOINTERACT);' in hud_c7
assert 'mu_button_ex(ctx, "Start", 0, MU_OPT_ALIGNRIGHT)' not in hud_c7
assert '(int[]) {-1, -start_w}, 0);' not in hud_c7
assert '(int[]) {-1, -play_w}, 0);' not in hud_c7
assert 'if(file_dir_exists("C:/Ace_of_Spades/ZEROSPADES/Seriuspadesx")) {' in hud_c7


# The picker reads the mode's maps where they live: the XRspades checkout
# keeps them under Resources/TowerDefense/Maps (beside their .txt blurbs),
# a runtime install keeps a plain Maps folder beside the server - the
# resolved folder answers for the roster either way, while the record
# book stays in the server folder itself.
hud_c8 = (root / 'src/hud.c').read_text()
assert 'Resources/TowerDefense/Maps' in hud_c8
assert 'towerdefense_maps_dir' in hud_c8
assert 'towerdefense_scan_dir' not in hud_c8
assert 'else if(file_dir_exists("C:/Ace_of_Spades/ZEROSPADES/Seriuspadesx")) {' in hud_c8


# The embedded server: the join the picker requests now starts an
# in-process 0.75 host on 127.0.0.1:32890 - the port the XRspades
# training host kept - hosting the picked map before the loopback join
# walks to it. The host answers the client's own parsers: the handshake
# (HandshakeInit, VersionGet), the map transfer (MapStart, the zlib
# chunks, StateData), the spawn (SetColor then CreatePlayer), and the
# echo of the player's own blocks, which the client paints only when
# the server repeats them. An external host that already owns the port
# is left to answer instead - the join still runs.
hud_c9 = (root / 'src/hud.c').read_text()
assert '#include "td_server.h"' in hud_c9
assert 'td_server_start(td_map_path)' in hud_c9
assert 'Termina_FieldsTD.vxl' in hud_c9
assert hud_c9.count('server_c("aos://16777343:32890", "Tower Defense", 0)') == 1
cmake8 = (root / 'src/CMakeLists.txt').read_text()
assert 'list(APPEND CLIENT_SOURCES td_server.c)' in cmake8
td_h = (root / 'src/td_server.h').read_text()
assert 'int td_server_start(const char* map_path);' in td_h
assert 'int td_server_running(void);' in td_h
assert 'void td_server_stop(void);' in td_h
td_c = (root / 'src/td_server.c').read_text()
# The braces balance only outside comments, strings and char literals: the
# settings parser reads the map's own {} dicts, and its '}' char literals
# unbalance a naive count. Strip the non-code first, then count.
def strip_c_text(t):
    out, i, n = [], 0, len(t)
    while i < n:
        if t.startswith('/*', i):
            j = t.find('*/', i + 2)
            i = n if j < 0 else j + 2
        elif t.startswith('//', i):
            j = t.find('\n', i)
            i = n if j < 0 else j
        elif t[i] == '"':
            j = i + 1
            while j < n:
                if t[j] == '\\':
                    j += 2
                    continue
                if t[j] == '"':
                    break
                j += 1
            i = j + 1
        elif t[i] == "'":
            j = i + 1
            while j < n:
                if t[j] == '\\':
                    j += 2
                    continue
                if t[j] == "'":
                    break
                j += 1
            i = j + 1
        else:
            out.append(t[i])
            i += 1
    return ''.join(out)
td_c_code = strip_c_text(td_c)
assert td_c_code.count('{') - td_c_code.count('}') == 0
assert td_c_code.count('(') - td_c_code.count(')') == 0
assert 'enet_host_create' in td_c
assert '127.0.0.1' in td_c
assert 'TD_SERVER_PORT 32890' in td_c
assert 'pthread_create' in td_c
assert 'pthread_join' in td_c
assert 'libdeflate_zlib_compress(' in td_c
assert 'PACKET_HANDSHAKEINIT_ID' in td_c
assert 'PACKET_VERSIONGET_ID' in td_c
assert 'PACKET_MAPSTART_ID' in td_c
assert 'PACKET_MAPCHUNK_ID' in td_c
assert 'PACKET_STATEDATA_ID' in td_c
assert 'PACKET_EXISTINGPLAYER_ID' in td_c
assert 'PACKET_CREATEPLAYER_ID' in td_c
assert 'PACKET_SETCOLOR_ID' in td_c
assert 'PACKET_BLOCKACTION_ID' in td_c
assert 'PACKET_BLOCKLINE_ID' in td_c
assert 'PACKET_CHANGETEAM_ID' in td_c
assert 'PLAYER_ID_SERVER' in td_c
assert 'request_news' not in td_c


# The news tiles' coloured frame and its caption: the caption is drawn
# INSIDE the tile's own frame now - the entry's colour paints the field
# as a wash and the border at full strength, and the caption rides
# centred over it in the same colour, through mu_draw_control_text on
# the button's own cell (ctx->last_rect). The old flow drew the words
# with mu_text below the image, where the eye never found them; an
# entry without an image no longer samples an empty texture either - it
# is a coloured card with nothing but its frame and its caption.
hud_c10 = (root / 'src/hud.c').read_text()
assert 'mu_draw_control_text(ctx, current->caption, tile, MU_COLOR_TEXT, MU_OPT_ALIGNCENTER)' in hud_c10
# the caption's own line breaks: a \n splits the word over rows,
# each row centred, the stack centred top to bottom
assert "strchr(current->caption, '\\n')" in hud_c10
assert 'row_rect.y = tile.y + (tile.h - row_rect.h * rows) / 2;' in hud_c10
assert ('mu_draw_control_text(ctx, line, row_rect, MU_COLOR_TEXT, MU_OPT_ALIGNCENTER)'
        in hud_c10)
assert "while(start[n] && start[n] != '\\n' && n < sizeof(line) - 1)" in hud_c10
assert 'mu_draw_box(ctx, tile, tile_color)' in hud_c10
assert 'mu_draw_rect(ctx, tile, mu_color(red(current->color)' in hud_c10
assert 'mu_text(ctx, current->caption)' not in hud_c10
assert 'mu_layout_height(ctx, 0);' not in hud_c10
assert '(current->image.texture_id || current->image.pixels) ? &current->image : NULL' in hud_c10
news3 = (root / 'resources' / 'Banner' / 'news.json').read_text()
# the strip's book must parse: a broken json means a silent strip
import json as _json
_book = _json.loads(news3)
assert isinstance(_book.get('source'), str)
_tiles = _book.get('tiles')
assert isinstance(_tiles, list) and 1 <= len(_tiles) <= 7
for _t in _tiles:
    assert isinstance(_t, dict)
    assert isinstance(_t.get('tilesize'), (int, float)) and _t['tilesize'] > 0
    assert ('image' in _t) ^ ('caption' in _t)
    if 'caption' in _t:
        assert isinstance(_t['caption'], str)
        assert isinstance(_t.get('color'), (int, float))
        assert 'image' not in _t
    else:
        assert isinstance(_t['image'], str)
        assert 'color' not in _t and 'caption' not in _t


# The banner moves into its own folder and grows a manual: the book is
# Banner/news.json now, an object whose "tiles" array is the strip and
# whose "_help" key is the how-to, read by people and skipped by the
# loader. A tile is a coloured card (caption + color) or a picture
# ("image" = a PNG file name, a living file in the same Banner folder,
# never base64); at most 7 tiles load, the tiles ride the panel's exact
# body height so no vertical scrollbar ever grows, and the wheel over
# the strip walks the width instead - the stride that would scroll
# nowhere vertically goes to the horizontal axis, while the panel's own
# horizontal scrollbar still drags.
hud_c11 = (root / 'src/hud.c').read_text()
assert 'SERVERLIST_NEWS_MAX 7' in hud_c11
assert 'file_load_sized("Banner/news.json"' in hud_c11
assert 'json_object_get_array(book, "tiles")' in hud_c11
assert '"Banner/%s"' in hud_c11 or "'Banner/%s'" in hud_c11
assert 'base64_decode' not in hud_c11
assert 'int tile_h = news_cnt->body.h - ctx->style->padding * 2;' in hud_c11
assert 'mu_input_scroll(ctx, ctx->scroll_delta_y, -ctx->scroll_delta_y)' in hud_c11
assert 'int has_image = current->image.texture_id || current->image.pixels;' in hud_c11
assert 'if(!has_image) {' in hud_c11
# a broken book is said out loud, not a silent strip
assert 'log_warn("Banner/news.json failed to parse; the strip keeps its tiles")' in hud_c11
banner_json = (root / 'resources' / 'Banner' / 'news.json').read_text()
assert '"_help"' in banner_json
assert '"tiles"' in banner_json
assert '\\"image\\"' in banner_json
assert 'json_object_get_string(s, "image")' in hud_c11
assert not (root / 'resources' / 'news.json').exists()


# Fresh news at every launch: the strip's book is fetched from the repo's
# main branch once a launch - over the blocking HTTPS client, on its own
# detached thread - and the strip reloads as the fresh book and its
# pictures land. The local copy shows first and stays when the machine is
# offline.
hud_c12 = (root / 'src/hud.c').read_text()
assert 'raw.githubusercontent.com/TheRealSerius/KyroSpades_TD/main/resources/Banner' in hud_c12
assert '#include "httpclient.h"' in hud_c12
assert 'httpclient_download(url, "Banner/news.json", &opts, &res, err, sizeof(err)) == 0' in hud_c12
assert 'pthread_create(&serverlist_news_thread, NULL, hud_serverlist_news_fetch, NULL)' in hud_c12
assert 'pthread_join(serverlist_news_thread, NULL)' in hud_c12
assert 'opts.user_agent = "KyroSpades";' in hud_c12
assert 'opts.connect_timeout_ms = 5000;' in hud_c12
assert 'opts.io_timeout_ms = 10000;' in hud_c12
assert '__atomic_store_n(&serverlist_news_fresh, 1, __ATOMIC_RELEASE)' in hud_c12
assert '__atomic_exchange_n(&serverlist_news_fresh, 0, __ATOMIC_ACQ_REL)' in hud_c12
assert 'hud_serverlist_news_fetch_pictures(base, &opts);' in hud_c12
assert "strchr(image, '/')" in hud_c12
assert 'if(!serverlist_news_fetch_started) {' in hud_c12
assert hud_c12.count('httpclient_response_free(&res);') >= 2
# the fetch speaks at the default level: its failures warn with the
# error text (a silent debug log hid them), its arrival says so
assert 'log_warn("news fetch: the fresh book did not arrive: %s", err)' in hud_c12
assert 'log_warn("news fetch: picture %s did not arrive: %s", image, err)' in hud_c12
assert 'log_info("news fetch: the fresh book arrived")' in hud_c12
banner_json2 = (root / 'resources' / 'Banner' / 'news.json').read_text()
assert 'fetches this file' in banner_json2
assert 'Welcome to KyroSpades !' in banner_json2


# The book names its own home, and its pictures ride along: the fetch URL
# lives in the json, in plain text ("source", the base URL of the Banner
# folder), so a fork points the strip at its own repo without rebuilding;
# the built-in default only serves a book that names none. Pictures
# download again at every launch - never a skip-if-present - and the strip
# reloads in the render pass the moment one lands, so a slow line only
# delays the swap, it never blanks the tile.
hud_c13 = (root / 'src/hud.c').read_text()
assert '#define SERVERLIST_NEWS_BASE_URL' in hud_c13
assert 'raw.githubusercontent.com/TheRealSerius/KyroSpades_TD/main/resources/Banner"' in hud_c13
assert 'static void hud_serverlist_news_base(char* out, size_t out_size) {' in hud_c13
assert 'json_object_get_string(book, "source")' in hud_c13
assert 'strncmp(source, "http://", 7)' in hud_c13
assert 'strncmp(source, "https://", 8)' in hud_c13
assert 'strpbrk(source, " \\t\\r\\n")' in hud_c13
assert 'snprintf(url, sizeof(url), "%s/news.json", base);' in hud_c13
assert 'static void hud_serverlist_news_fetch_pictures(const char* base, const httpclient_options* opts) {' in hud_c13
assert 'snprintf(url, sizeof(url), "%s/%s", base, image);' in hud_c13
assert 'httpclient_download(url, path, opts, &res, err, sizeof(err)) == 0' in hud_c13
assert 'file_load_sized(path, &probe)' not in hud_c13
assert hud_c13.count('__atomic_store_n(&serverlist_news_fresh, 1, __ATOMIC_RELEASE)') >= 2
assert hud_c13.count('__atomic_exchange_n(&serverlist_news_fresh, 0, __ATOMIC_ACQ_REL)') == 1
assert hud_c13.count('serverlist_news_fresh = 0;') == 1  # only the declaration
banner_json3 = (root / 'resources' / 'Banner' / 'news.json').read_text()
assert '"source"' in banner_json3
assert '"source": "https://raw.githubusercontent.com/TheRealSerius/KyroSpades_TD/main/resources/Banner"' in banner_json3
assert 'at every launch' in banner_json3
assert 'NEW file name' not in banner_json3
assert 'Welcome to KyroSpades !' in banner_json3


# The Tower Defense screen's two buttons find their places: START stands in
# the Selected row beside the picked map and launches the embedded server,
# while JOIN sits beside the friend code field - the coop's first stone
# spends the word: the veils are gone, the field takes the host's own
# address and the button walks there. A start that fails still says
# so on the chat instead of joining a dead port for a few silent seconds,
# and the embedded server's StateData buffer counts its own id byte.
hud_c14 = (root / 'src/hud.c').read_text()
assert 'if(mu_button(ctx, "Start"))' in hud_c14
assert 'mu_button(ctx, "Play")' not in hud_c14
assert 'hud_textbox(ctx, towerdefense_friend_code, sizeof(towerdefense_friend_code), MU_OPT_NOINTERACT)' in hud_c14  # the beta stood the field down
assert 'hud_textbox(ctx, towerdefense_friend_code, sizeof(towerdefense_friend_code), 0)' not in hud_c14
assert 'mu_button_ex(ctx, "Join", 0, MU_OPT_NOINTERACT);' in hud_c14
assert 'if(mu_button_ex(ctx, "Join", 0, 0)) {' not in hud_c14
assert 'if(!td_server_start(td_map_path)) {' in hud_c14
assert 'The embedded server could not start (see the log)' in hud_c14
assert 'The map could not be found on disk' in hud_c14
assert hud_c14.count('chat_showpopup') >= 2
td_c14 = (root / 'src/td_server.c').read_text()
assert 'unsigned char state[1 + 31 + 52];' in td_c14
assert 'unsigned char state[31 + 52];' not in td_c14
assert 'td_send_seat(seat, state, pos);' in td_c14


# The embedded server's second stone: the client's ENet host compresses
# everything it sends (network_init_host turns the range coder on and flags
# every datagram), so the host needs the decoder on the way in or it reads
# noise and never sees the connect at all - the join then dies as a silent
# "No response" while holding the port. The tower also draws the chat popup
# itself now: the popup only rendered in-game and on the server list, so
# the screen's own failure messages never reached the player.
hud_c15 = (root / 'src/hud.c').read_text()
assert hud_c15.count('window_time() - chat_popup_timer < chat_popup_duration') == 3
assert hud_c15.count('mu_begin_window_ex(ctx, "Tower Defense", mu_rect(200, 250, 300, 100),') == 1
assert 'mu_text(ctx, chat_popup);' in hud_c15
assert 'mu_bring_to_front(ctx, cnt);' in hud_c15
td_c15 = (root / 'src/td_server.c').read_text()
assert 'enet_host_compress(td_host, &inbound);' in td_c15
assert 'enet_range_coder_create()' in td_c15
assert 'inbound.decompress = enet_range_coder_decompress;' in td_c15
assert 'inbound.destroy = enet_range_coder_destroy;' in td_c15
assert 'enet_host_compress_with_range_coder(td_host);' in td_c15
net_c15 = (root / 'src/network.c').read_text()
assert 'enet_host_compress_with_range_coder(client);' in net_c15

# The embedded server's third stone: the core. The served map carries the
# column now - a libvxl copy of the file, the column's blocks set in the
# builders' green read off the real ground at the map's heart (the
# nearest land, ring by ring, when the heart is open air), written back
# out and zlib'd for the transfer - and the StateData's CTF union points
# team 1's intel and tent at it, so the client draws the objective
# itself. The smoke extension is offered alone (an extension offered is
# an obligation served, and this stone serves but the core's own wire)
# and its fifth sub - the core's own word - rides at the claim and every
# five seconds after, the trail's own rhythm. A sphere of five voxels
# around the column vetoes builds and digs in silence: no echo, no
# paint, so neither a tower walls the marker in nor a trench undermines
# the floor it stands on.
td_c16 = (root / 'src/td_server.c').read_text()
assert '#include "libvxl.h"' in td_c16
assert '#include "smoke_ext.h"' in td_c16
assert 'TD_CORE_ZONE_RADIUS 5' in td_c16
assert 'TD_ZOMBIE_MAX 250' in td_c16
assert 'TD_CORE_RESEND_SECONDS 5' in td_c16
assert 'libvxl_size(&side, &depth' in td_c16
assert 'libvxl_create(&td_world, side, side, depth' in td_c16
assert 'libvxl_write(&td_world, written, write_bound, &written_size)' in td_c16
assert 'libvxl_map_gettop(&td_world' in td_c16
assert td_c16.count('libvxl_map_set(&td_world, td_core_x, td_core_y, ground - k, 0x7F3080FFu);') == 2
assert 'libvxl_map_setair(&td_world' in td_c16
assert 'libvxl_free(&td_world)' in td_c16
assert 'td_build_core();' in td_c16
assert 'offer[1] = 4;' in td_c16
assert 'offer[2] = TD_EXT_PIEMENU_ID;' in td_c16
assert 'offer[8] = SMOKE_EXT_ID;' in td_c16
assert 'offer[9] = SMOKE_IMPLEMENTED_VERSION;' in td_c16
assert td_c16.count('case PACKET_EXTINFO_ID:') == 2  # host and guest: each seat claims its own
assert 'data[2 + k * 2u] == SMOKE_EXT_ID' in td_c16
assert 'td_ext_smoke = 1;' in td_c16
assert 'SMOKE_PACKET_ID' in td_c16 and 'SMOKE_SUB_CORE' in td_c16
assert 'td_put_u16le(core + 2, (unsigned)td_core_x);' in td_c16
assert 'core[6] = (unsigned char)td_core_top_z;' in td_c16
assert 'td_core_zone_cell' in td_c16
assert 'dx * dx + dy * dy + dz * dz <= TD_CORE_ZONE_RADIUS * TD_CORE_ZONE_RADIUS' in td_c16
assert 'state[pos++] = 10;' in td_c16
assert td_c16.count('td_put_f32le(state + pos + 20, 62.9F);') == 1
assert td_c16.count('td_put_f32le(state + pos + 44, 62.9F);') == 1
assert '(float)td_core_top_z + 1.0F' in td_c16
# the echo still stands outside the zone, and the live world keeps it
assert td_c16.count('td_send_raw(data, len);') == 4
assert 'memcpy(&x, data + 3, 4);' in td_c16
# the line tool's span is read in a wide hand: two cells a whole map apart
# would overflow an int's own subtraction
assert 'memcpy(&ix, data + 2, 4);' in td_c16
assert 'sx = ix; sy = iy; sz = iz;' in td_c16
assert 'lx = ex - sx;' in td_c16

# td_c17: the maps travel with the exe. A runtime install (the CI zips)
# flattens resources/ beside client.exe - cmake's copy_directory pours the
# contents out, so the mode's maps sit in TowerDefense/Maps at the
# install's root - and the game may be started from a working directory
# that is not that folder (shortcut, launcher, archive viewer), so
# towerdefense_find_root walks the picked root first, then the
# executable's own folder, in both case spellings, and says so in the log
# when nothing is found. The mode's own folders answer first on every
# root; the plain "Maps" waits, or the stock shot0560.vxl heads the
# roster.
hud_c_td = (root / 'src/hud.c').read_text()
assert '#include <SDL.h>' in hud_c_td
# SDL is only linked on the SDL platforms (Android/macOS); on GLFW desktops
# the same job is done by the OS, and the include must stay guarded.
assert '#if defined(USE_SDL)' in hud_c_td
assert 'GetModuleFileNameA(NULL' in hud_c_td
assert 'readlink("/proc/self/exe"' in hud_c_td
assert '_NSGetExecutablePath' in hud_c_td
assert 'char* base = SDL_GetBasePath();' in hud_c_td
assert 'SDL_free(base);' in hud_c_td
assert "base[n - 1] == '\\\\'" in hud_c_td
assert 'maps_subdirs[] = {"Resources/TowerDefense/Maps", "resources/TowerDefense/Maps",' in hud_c_td
assert '"TowerDefense/Maps", "TowerDefense/maps"};' in hud_c_td
assert 'stock_subdirs[] = {"Maps"};' in hud_c_td
assert 'list = pass ? stock_subdirs : maps_subdirs;' in hud_c_td
assert 'for(int pass = 0; pass < 2; pass++)' in hud_c_td
assert 'for(int r = 0; r < 2; r++)' in hud_c_td
assert 'snprintf(towerdefense_root, sizeof(towerdefense_root), "%s", roots[r]);' in hud_c_td
assert 'no Maps folder found' in hud_c_td

# td_c18: the mode's sounds live in TowerDefense/wav, nowhere else. CMake
# copies the whole resources tree next to the exe, so a stray copy at the
# checkout root lands in the player's install root beside client.exe and
# masks the real samples; the one common folder keeps them.
td_c18_dev = (root / 'dev.sh').read_text()
assert 'resources/FireTurretMG*.wav resources/SpinTick.wav' in td_c18_dev
assert 'build/KyroSpades/FireTurretMG*.wav build/KyroSpades/SpinTick.wav' in td_c18_dev
td_c18_turrets = (root / 'src/smoke_ext_turrets.c').read_text()
assert 'TowerDefense/wav/FireTurretMG%d%d.wav' in td_c18_turrets
assert 'TowerDefense/wav/SpinTick.wav' in td_c18_turrets
for td_c18_name in ('FireTurretMG11.wav', 'FireTurretMG14.wav', 'FireTurretMG24.wav',
                    'FireTurretMG34.wav', 'SpinTick.wav', 'Boss1.wav'):
    assert (root / 'resources/TowerDefense/wav' / td_c18_name).exists(), td_c18_name
    assert not (root / 'resources' / td_c18_name).exists(), td_c18_name


# td_c19: the horde itself, the mode's second stone. The walk's field - one
# Dijkstra over the standing surfaces, the legs' own word and the spade's
# and the veto's candidate - carries the wave's own arithmetic (five the
# first wave, one front it comes on), the spawns the host raises
# CreatePlayer for, and the veto: a block may stand anywhere, a line of
# columns that seals the last way in may not. The chats are the source's
# own words, the fronts their own colours, the walkers their own faces,
# and the physics is the port the zombies themselves will run: a body
# dropped on the plain comes to rest with its feet just under the ground's
# face, a held jump rises over a block, and a walk west over a one-block
# step and the marker's own column climbs each in its turn - which is
# what a zombie asks of every trench the players leave open.
td_c19 = (root / 'src/td_server.c').read_text()
assert 'The core is under attack! Core %d' in td_c19
assert 'Wave %d: %d zombies coming' in td_c19
assert 'Wave cleared; the core mends to %d' in td_c19
assert 'The safety net takes the wave: it stood too long.' in td_c19
assert 'Every wave is down. Victory!' in td_c19
assert 'The core has fallen. Defeat.' in td_c19
assert td_c19.count('That block would seal the last way in.') == 5
assert td_c19.count('libvxl_map_set(&td_world, td_core_x, td_core_y, ground - k, 0x7F3080FFu);') == 2
assert 'state[pos++] = 0xFF; /* fog 0x80E8FF: blue, green, red */' in td_c19
assert 'state[pos++] = 0xC4; /* team 1 "Blue": the wire\'s blue is the byte\'s first */' in td_c19
assert 'state[pos++] = 0x20; /* team 2 "Zombies": 0x1B5E20 */' in td_c19
assert 'memcpy(state + pos, "Zombies", 7);' in td_c19
assert '0xFF8000, 0xFF38B8, 0x3098FF, 0xFFE530, 0xFF2828,' in td_c19
assert 'buf[pos++] = SMOKE_SUB_PATH;' in td_c19
assert '#define TD_PACKET_SETOUTFIT_ID 117' in td_c19
assert '#define TD_EXT_OUTFIT_ID 0x35' in td_c19
assert '#define TD_OUTFIT_ZOMBIE 64' in td_c19
assert 'offer[6] = TD_EXT_OUTFIT_ID;' in td_c19
assert 'outfit[3] = TD_OUTFIT_ZOMBIE;' in td_c19
assert 'buf[pos++] = PACKET_WORLDUPDATE_ID;' in td_c19
assert 'td_horde_start(&cfg, td_column_loader, NULL)' in td_c19
assert 'td_horde_restart(td_world_time);' in td_c19
assert 'td_horde_tick(now);' in td_c19
assert 'td_horde_can_build_line(line_x, line_y, nline)' in td_c19
assert td_c19.count('td_horde_map_edit(') >= 3
assert 'td_horde_on_core_damaged(10);' in td_c19
assert 'td_horde_on_zombie_killed();' in td_c19
assert 'td_horde_clear_wave(td_world_time);' in td_c19
assert 'td_horde_stop();' in td_c19
# the horde's own dig reads go by their full names: a stale short name
# compiles nowhere and links nowhere (the CI's own four red builds)
assert 'td_dig_enabled(' not in td_c19 and 'td_dig_seconds(' not in td_c19
assert td_c19.count('td_horde_dig_seconds()') >= 5
assert 'td_horde_dig_enabled()' in td_c19
cm19 = (root / 'src/CMakeLists.txt').read_text()
assert 'list(APPEND CLIENT_SOURCES td_horde.c)' in cm19
assert 'list(APPEND CLIENT_SOURCES td_physics.c)' in cm19

# td_c20: the settings parser reads the txt the maps actually ship. The
# AoS map files quote their keys and space them away from the colon
# ('core_position' : [52, 267, 56]), and the commas inside the brackets
# are part of the value, not its end. Neither was ever read: every
# shipped txt's core stood at the map's heart instead of its named cell.
td_c20 = (root / 'src/td_server.c').read_text()
# blanks may stand between a key word and its colon
assert 'while(probe < len && td_is_blank((unsigned char)text[probe]))' in td_c20
assert "if(probe < len && text[probe] == ':')" in td_c20
# the key's quotes are skin: 'core_position' reads as core_position
assert "while(k0 < kn && (td_is_blank((unsigned char)key[k0]) || key[k0] == '\\'' || key[k0] == '\"'))" in td_c20
assert "while(kend > k0 && (td_is_blank((unsigned char)key[kend - 1]) || key[kend - 1] == '\\'' || key[kend - 1] == '\"'))" in td_c20
# a bracketed value runs to its own closing bracket, commas and all
assert "if(i < len && text[i] == '[') {" in td_c20
assert 'if(depth == 0) {' in td_c20
# the core's own brackets are skin too: [52, 267, 56] parses whole
assert "if(a <= e && text[a] == '[')" in td_c20
assert "if(a <= e && text[e] == ']')" in td_c20
# the walk always moves, even at the dict's closing brace
assert 'may be the dict' in td_c20

# td_c21: the store, the mode's third stone. The client had the window and
# the cards; the server had none of it. A purse staked at first spawn, a
# credit per kill, a bonus per wave, and the /buy word answered on the
# same chat the players' own talk rides.
td_c21 = (root / 'src/td_server.c').read_text()
assert '#define TD_STORE_ITEMS 38' in td_c21
assert '#define TD_STORE_PER_KILL 1' in td_c21
assert '#define TD_STORE_START 24' in td_c21
assert '#define TD_STORE_WAVE_BONUS 10' in td_c21
# the catalogue keeps the client's own names and prices, wire-synchronous
assert '{"rifle_lvl4", "SV99 Forest Camo", 500,' in td_c21
assert '{"spade_lvl3", "Lightsaber", 600,' in td_c21
# the purse's own words, spoken to the player
assert 'Zedcreds in hand.' in td_c21
assert 'Wave bonus: +%d Zedcreds.' in td_c21
assert 'Not enough Zedcreds: %d asked, %d in hand.' in td_c21
assert 'Spawn in before you buy.' in td_c21
assert 'No such thing: /buy %s' in td_c21
assert 'Already bought: %s' in td_c21
assert 'It needs %s first.' in td_c21
assert '%s bought for %d Zedcreds; %d in hand.' in td_c21
# the sentries wait for their own stone, politely
assert 'The sentries stand with a later stone.' in td_c21
# the /buy word rides the chat the client already sends
assert 'case PACKET_CHATMESSAGE_ID:' in td_c21
assert 'td_store_command(line, 0);' in td_c21
# the chat's message stands past the id, the player and the team: the
# byte the first read called the word's start was the team's own 0 and
# every /buy died in silence, a click with no answer
assert 'size_t off = 3; /* past the id, the player and the team */' in td_c21
assert 'if((unsigned char)data[3] == 0xFFu)' in td_c21
assert "off = 4; /* the UTF-8 chat's own prefix */" in td_c21
assert 'if(len < 4)' in td_c21
# the store's own sub rides the wire on change and every five seconds
assert 'SMOKE_SUB_STORE' in td_c21
assert 'td_store_state_send(seat, now);' in td_c21
# the core's own mending cap grows with the store's word
td_c21_h = (root / 'src/td_horde.c').read_text()
assert 'int td_horde_core_max_hp(void)' in td_c21_h
assert 'void td_horde_add_core_max_hp(int amount)' in td_c21_h
td_c21_hh = (root / 'src/td_horde.h').read_text()
assert 'int td_horde_core_max_hp(void);' in td_c21_hh
assert 'void td_horde_add_core_max_hp(int amount);' in td_c21_hh

# td_c22: the cheat's own fistful, the store's own testing purse. /dosh
# grants Zedcreds out of thin air (the reference sells its dosh at the
# price of the run's book, and this seat keeps the same book now: the
# word fouls the run all the same), /money says the purse, and a word
# the seat does not know is told the three words it does.
td_c22 = (root / 'src/td_server.c').read_text()
assert 'static void td_dosh_command(const char* line, int seat)' in td_c22
assert 'give <= 0 || give > 100000' in td_c22
assert 'The dosh reads nothing: /dosh 50' in td_c22
assert '%d more Zedcreds in hand.' in td_c22
assert 'td_dosh_command(line, 0);' in td_c22
assert 'memcmp(line, "/dosh", 5)' in td_c22
assert 'strcmp(line, "/money") == 0 || strcmp(line, "/credits") == 0' in td_c22
assert 'Commands here: /clearwave, /dosh, /boss, /money, /buy, /difficulty' in td_c22

# td_c23: the fallen rise again on the host's own clock. The first
# resurrection waited for an EXISTINGPLAYER the client never sends - a
# dead seat stayed dead forever. The reference schedules the respawn
# server-side; the coin the client counts is only a countdown beside it.
td_c23 = (root / 'src/td_server.c').read_text()
assert '#define TD_RESPAWN_SECONDS 5.0' in td_c23
assert 'static double td_respawn_at = -1.0;' in td_c23
assert 'td_respawn_at = td_world_time + TD_RESPAWN_SECONDS;' in td_c23
assert 'if(!td_player.alive && td_respawn_at >= 0.0 && now >= td_respawn_at) {' in td_c23
assert 'td_respawn_at = -1.0;\n\t\ttd_spawn_player();' in td_c23
assert 'buf[4] = (unsigned char)((int)TD_RESPAWN_SECONDS + 1);' in td_c23
# a fresh seat, a stopped world and the bench's own rise all cancel the clock
assert td_c23.count('td_respawn_at = -1.0;') == 5

# td_c24: the sentries. The store once turned a sentry card away with a
# polite word; now the pillar is the server's own play: two real map
# blocks placed, aimed and fired on the host's clock, told on the
# wire's third sub whole and its fourth sub a shot at a time.
td_c24 = (root / 'src/td_server.c').read_text()
assert '#define TD_TURRET_MAX 32' in td_c24
assert '#define TD_TURRET_RANGE 48' in td_c24
assert '#define TD_TURRET_PRICE_BASE 5' in td_c24
assert '#define TD_TURRET_PRICE_STEP 2' in td_c24
assert '#define TD_TURRET_REFUND_PCT 70' in td_c24
# the tuning tables, the reference's own numbers
assert 'td_turret_damage[3] = {2, 5, 5}' in td_c24
assert 'td_turret_interval[3] = {0.17, 0.17, 0.066}' in td_c24
assert 'td_turret_upgrade[2] = {10, 30}' in td_c24
assert 'td_turret_colour[3] = {0x00BE00u, 0x008C00u, 0x005000u}' in td_c24
# the pillar's own blocks are the game's own map
assert 'static void td_turret_block_cell(int x, int y, int z, unsigned rgb)' in td_c24
assert 'td_horde_map_edit(x, y, z, 1);' in td_c24
assert 'static void td_turret_erase(int index)' in td_c24
# the verdicts, said in the reference's own words
assert 'static void td_turret_place(int level)' in td_c24
assert 'Spawn in before placing sentries.' in td_c24
assert 'Aim at a block to place the sentry on it.' in td_c24
assert 'Sentry level %d placed for %d Zedcreds; %d in hand.' in td_c24
assert 'The pillar is raised to level %d for %d Zedcreds; %d in hand.' in td_c24
assert 'That pillar already stands at level %d.' in td_c24
assert 'A pillar is not undone: dig the blocks out instead.' in td_c24
assert 'Not enough room above that block.' in td_c24
assert "The core's column is not for sentries." in td_c24
assert 'That place would seal the last way in.' in td_c24
assert 'Not enough Zedcreds: %d asked, %d in hand.' in td_c24
# the aim: the ray's first solid cell within the placing's reach
assert 'static int td_turret_aim_hit(int* hx, int* hy, int* hz)' in td_c24
assert 'static int td_turret_sight(' in td_c24
assert 'for(int k = 6; k < steps; ++k)' in td_c24  # the pillar's own head stepped over
assert 'static int td_turret_targets(const td_turret* t, int* out)' in td_c24
# the wire's third sub: the set whole, ten bytes a gun
assert 'static void td_turret_state_send(double now)' in td_c24
assert 'SMOKE_SUB_TURRETS' in td_c24
assert 'td_put_u16le(buf + pos, (unsigned)(unsigned short)t->x);' in td_c24
# the beat: scan, lock, fire, the fourth sub a shot at a time
assert 'static void td_turret_tick(double now)' in td_c24
assert 'SMOKE_SUB_TURRET_SHOT' in td_c24
assert 'td_hurt_zombie(&td_zombies[t->aim],' in td_c24
assert 'td_turret_tick(now);' in td_c24
# the builder's words: /turret, /sentry, and the taking-down
assert 'static void td_turret_command(const char* line)' in td_c24
assert 'usage: /turret [1-3]' in td_c24
assert 'memcmp(line, "/turret", 7) == 0' in td_c24
assert 'memcmp(line, "/sentry", 7) == 0' in td_c24
assert 'strcmp(line, "/turretremove") == 0 || strcmp(line, "/sentryremove") == 0' in td_c24
assert 'You have no sentries.' in td_c24
assert '%d sentries taken down; %d Zedcreds back, %d in hand.' in td_c24
# the store hands a sentry card to the pillar's own price and verdict
assert 'if(item->effect == TD_STORE_TURRET) {' in td_c24
# the price is one however the word arrives: base and step by guns owned
assert 'price = TD_TURRET_PRICE_BASE + TD_TURRET_PRICE_STEP * owned;' in td_c24
# the seat's own words now name the builder's own gun
assert 'Commands here: /clearwave, /dosh, /boss, /turret, /money, /buy, /difficulty' in td_c24
# a stopped world stands the sentries down with it
assert 'memset(td_turrets, 0, sizeof(td_turrets));' in td_c24

# td_c25: the ground the pillar stands on. The first port checked the
# pillar's own two blocks alone, so a gun whose ground was dug out
# floated on - the third cell it leans on is checked here too, and the
# reference's own floating pillar is a divergence this port takes on
# purpose.
td_c25 = (root / 'src/td_server.c').read_text()
assert 'td_horde_solid(t->x, t->y, t->z + 1)' in td_c25
assert 'dig it out and the whole gun falls with it' in td_c25
# the tick leans on three cells at once: the ground, then the pillar
assert '!td_turret_ground_solid(t->x, t->y, t->z + 1)' in td_c25
assert ('!td_turret_ground_solid(t->x, t->y, t->z + 1)\n'
        '\t\t   || !td_turret_ground_solid(t->x, t->y, t->z)\n'
        '\t\t   || !td_turret_ground_solid(t->x, t->y, t->z - 1)) {') in td_c25

# td_c25b: the zone's silence holds its hand over the core's ground, but
# a standing sentry's own ground - its pillar's two blocks and the cell
# they stand on - is the builder's own work: a dig that takes it lands
# like any dig, so the gun falls wherever it was raised. Without the
# exemption a pillar raised inside the zone could never come down by the
# spade or the gun, and its model floated over ground the diggers only
# seemed to take.
td_c25b = (root / 'src/td_server.c').read_text()
assert 'static int td_turret_ground_at(int x, int y, int z)' in td_c25b
assert ('if(z == t->z + 1 || z == t->z || z == t->z - 1)\n'
        '\t\t\treturn k;') in td_c25b
# the exemption rides both roads, the host's own and the guest's
assert td_c25b.count('td_turret_ground_at(x, y, z) < 0') == 2
assert ('if(td_core_zone_cell(x, y, z)\n'
        '\t\t\t   && (data[2] == TD_BUILD_BLOCK\n'
        '\t\t\t       || td_core_column_cell(x, y, z)\n'
        '\t\t\t       || td_turret_ground_at(x, y, z) < 0))\n'
        '\t\t\t\tbreak;') in td_c25b
assert td_c25b.count('if(td_core_zone_cell(x, y, z)\n'
                     '\t\t\t   && (data[2] == TD_BUILD_BLOCK') == 2
# the helper stands before both seats' roads borrow it
assert td_c25b.index('static int td_turret_ground_at(int x, int y, int z)') \
    < td_c25b.index('if(td_core_zone_cell(x, y, z)\n'
                    '\t\t\t   && (data[2] == TD_BUILD_BLOCK')
# the core's own column stays held, exemption or not
assert 'static int td_core_column_cell(int x, int y, int z)' in td_c25b
print('Turret zone ground pins passed')

# td_c25c: the ground's own word. The tick once asked the walkers'
# copy alone, and a dig the copy missed left a standing gun over air;
# the live world is the truth the sentries stand by now, the field
# only where the world holds no word at all. A bench (/ground) says
# each standing sentry's cells two ways - the world's w and the
# field's f - and a watch word tells the digs that land beside a gun,
# so the copy's lie is caught in the act, cell by cell.
td_c25c = (root / 'src/td_server.c').read_text()
assert 'static int td_turret_ground_solid(int x, int y, int z)' in td_c25c
# the helper stands before the tick that leans on it
assert td_c25c.index('static int td_turret_ground_solid(int x, int y, int z)') \
    < td_c25c.index('static void td_turret_tick(double now)')
# the world is the first word: libvxl's own issolid within the bounds
assert ('if(td_world_valid && x >= 0 && x < td_world_w\n'
        '\t   && y >= 0 && y < td_world_h && z >= 0 && z < td_world_d)\n'
        '\t\treturn libvxl_map_issolid(&td_world, x, y, z);') in td_c25c
# the tick leans on the helper thrice: the ground, then the pillar
assert td_c25c.count('td_turret_ground_solid(t->x, t->y, t->z + 1)') == 2
assert td_c25c.count('td_turret_ground_solid(t->x, t->y, t->z)') == 2
assert td_c25c.count('td_turret_ground_solid(t->x, t->y, t->z - 1)') == 2
# the bench: /ground says each standing sentry's cells two ways
assert 'static void td_ground_command(const char* line)' in td_c25c
assert 'sentry #%d at %d,%d z=%d: z%d w%d f%d, z%d w%d f%d, z%d w%d f%d' in td_c25c
assert 'No sentries standing.' in td_c25c
assert td_c25c.count('memcmp(line, "/ground", 6) == 0') == 1
assert 'td_ground_command(line);' in td_c25c
# the watch word: a dig on or beside a standing sentry's ground said aloud
assert 'static void td_ground_watch_say(int x, int y, int z)' in td_c25c
assert ('if(td_ground_watch && data[2] != TD_BUILD_BLOCK)\n'
        '\t\t\t\ttd_ground_watch_say(x, y, z);') in td_c25c
assert "dig on sentry #%d's own ground: %d,%d,%d" in td_c25c
assert 'dig beside sentry #%d: dug %d,%d,%d; its ground %d,%d,%d' in td_c25c
assert 'The dig watch is %s.' in td_c25c
print('Turret world ground pins passed')

# td_c25d: the support's own word. The client tears a connected whole
# loose the moment its blocks no longer reach the map's indestructible
# floor - dig the bottom block out of a built column, or out of a
# natural spire, and everything above falls with it - while the
# server's world keeps what the dig never touched, and three solid
# cells alone held the gun standing over the wreck, whatever the
# support was made of. The beat now asks the block under the pillar
# the same question the client asks: held while its own connected
# word reaches the floor, fallen the moment the diggers cut it loose.
td_c25d = (root / 'src/td_server.c').read_text()
assert '#define TD_TURRET_CHAIN_BUDGET 4096' in td_c25d
assert 'static int td_turret_chain_held(int x, int y, int z)' in td_c25d
# the helper stands before the tick that leans on it
assert td_c25d.index('static int td_turret_chain_held(int x, int y, int z)') \
    < td_c25d.index('static void td_turret_tick(double now)')
# no world to walk holds the hand still
assert ('if(!td_world_valid || td_world_d < 3)\n'
        '\t\treturn 1; /* no world to walk: the old word holds the hand still */') in td_c25d
# the client's own anchor: the indestructible rows at the map's bottom
assert 'if(cz >= td_world_d - 2)' in td_c25d
# the six-way word the client itself walks
assert ('static const int chain_dirs[6][3] = {\n'
        '\t\t{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}\n'
        '\t};') in td_c25d
# a whole too big to hear out is held rather than hanged
assert td_c25d.count('if(tail >= TD_TURRET_CHAIN_BUDGET)') == 1
# the beat asks a quarter second apart, and falls on the island's word
assert ('if(now >= td_turret_chain_at[k]) {\n'
        '\t\t\ttd_turret_chain_at[k] = now + 0.25;\n'
        '\t\t\tif(!td_turret_chain_held(t->x, t->y, t->z + 1)) {\n'
        '\t\t\t\ttd_turret_erase(k);\n'
        '\t\t\t\tcontinue;') in td_c25d
# an island falls: the empty hand's word, not the cells' own
assert 'return 0; /* an island: the client tears it loose, the gun falls with it */' in td_c25d
# the bench says the chain's own word too
assert 'sentry #%d support chain: %s' in td_c25d
print('Turret support chain pins passed')

# td_c26: the magazine and the bench. The trigger spends no restock - the
# clip is the client's own count, its reload its own work - and the seat
# word 255 answers with the bench, never a blue rise.
td_c26 = (root / 'src/td_server.c').read_text()
assert '#define TD_TEAM_SPECTATOR 255' in td_c26
# the store keeps its three words: a new gun, the ammo card, the
# reload's answer
assert td_c26.count('td_restock_player();') == 5  # the new gun, the ammo, the reload's answer, the rung bought mid-fight, the core's own mend
assert "The store's own word, the rise's own hand, and the reload's own" in td_c26
# the trigger's block carries no restock
shot = td_c26[td_c26.index("the ball's own read, on the gun's own clock"):
             td_c26.index("the sentries' own beat, then the horde's")]
assert 'td_restock_player' not in shot
assert 'no restock behind a shot' in shot
# the bench: the join's word, the seat swap's word, the rise that stays down
assert 'td_player.team = body[1] > 1 ? TD_TEAM_SPECTATOR : body[1];' in td_c26
assert ('const unsigned char asked =\n'
        '\t\t\t\t\tdata[2] > 1 ? TD_TEAM_SPECTATOR : data[2];') in td_c26
assert 'if(asked == td_player.team)' in td_c26
assert 'const int bench = td_player.team == TD_TEAM_SPECTATOR;' in td_c26
assert ('if(!bench && td_core_valid)\n'
        '\t\ttd_defender_spawn(&x, &y, &z);') in td_c26
assert ('if(bench) {\n'
        '\t\ttd_player.alive = 0;') in td_c26
assert ('td_player.alive = 0;\n'
        '\t\t/* a rise the clock still owed is owed no more') in td_c26
# the old blue clamp is gone from both seats
assert 'data[2] > 1 ? 0 : data[2]' not in td_c26
assert 'body[1] > 1 ? 0 : body[1]' not in td_c26

# td_c27: the reload's own answer. The client leads the gesture, the
# server pays the reserve back once the hand has had its time - never
# an echo that would race the local transfer.
td_c27 = (root / 'src/td_server.c').read_text()
assert '#define TD_RELOAD_REPLY_MARGIN 0.25' in td_c27
assert '#define TD_RELOAD_TIME 2.5' not in td_c27  # the rung's own reload_time carries it
assert 'gun->reload_time * (spent > 0 ? spent : 0)' in td_c27
assert 'static double td_reload_reply_at = -1.0;' in td_c27
assert 'static unsigned char td_reload_reply_gun = 0;' in td_c27
# the seat on the wire: the pre-reload word is read, never echoed
assert 'case PACKET_WEAPONRELOAD_ID:' in td_c27
assert 'len < 1 + 3' in td_c27
assert 'const int spent = gun->clip - (int)data[2];' in td_c27
assert 'td_reload_reply_gun = td_player.weapon;' in td_c27
assert 'gun->slow' in td_c27
# the tick pays the answer, guarded on the same gun and the living hand
assert ('if(td_reload_reply_at >= 0.0 && now >= td_reload_reply_at) {') in td_c27
assert ('td_player.weapon == td_reload_reply_gun && td_player.alive'
        in td_c27)
assert td_c27.count('td_reload_reply_at = -1.0;') == 5  # the stand, the old hand's answer, the class swap's, the world's teardown and the world's rise

# http_c1: the news strip's fetch verifies against the roots it actually
# needs - raw.githubusercontent.com chains through DigiCert's 2020
# intermediates, and the bundle carries both roots beside its own three.
http_c1 = (root / 'src/httpclient.c').read_text()
assert 'The news strip fetches its book from raw.githubusercontent.com' \
    in http_c1
assert '"DigiCert Global Root CA"' in http_c1
assert '"DigiCert Global Root G2"' in http_c1
assert http_c1.count('-----BEGIN CERTIFICATE-----') == 5

# td_c28: four seats at the table - the coop's first stone. The seats
# replace the single peer: every world word broadcasts to all of them,
# the intro (handshake, map, StateData) rides to one seat and names it
# - the StateData's own player id byte is the seat's number, so a
# client's every word already carries its own name and the table
# relays rather than rewrites - and the walkers start above the seats
# (the host keeps the 0 it always was, the fellows take one to three,
# the fifth word at a full table goes home). A guest's builds walk the
# same vetoes as the host's, under the builder's own colour, and the
# gameplay itself (the purse, the horde's aim, the sentries) still
# answers the host's hand alone until the next stone.
td_c28 = (root / 'src/td_server.c').read_text()
assert '#define TD_COOP_MAX 4' in td_c28
assert 'static ENetPeer* td_seats[TD_COOP_MAX];' in td_c28
assert '#define TD_ZOMBIE_ID_FIRST 4' in td_c28
assert 'static void td_send_seat(int seat, const unsigned char* data, size_t len) {' in td_c28
assert 'static void td_relay_others(int seat, const unsigned char* data, size_t len) {' in td_c28
assert 'static void td_relay_others_unreliable(int seat, const unsigned char* data, size_t len) {' in td_c28
assert 'static int td_seat_of(const ENetPeer* peer) {' in td_c28
assert 'static int td_seat_others(void) {' in td_c28
assert 'static void td_send_map_and_state(int seat) {' in td_c28
assert "state[pos++] = (unsigned char)seat; /* the seat's own name at the table */" in td_c28
assert 'static void td_handle_packet(int seat, const unsigned char* data, size_t len) {' in td_c28
assert 'td_handle_packet(seat, event.packet->data,' in td_c28
assert 'static void td_handle_guest(int seat, const unsigned char* data, size_t len) {' in td_c28
assert 'static void td_spawn_guest(int seat, const unsigned char* data, size_t len) {' in td_c28
assert 'enet_peer_reset(event.peer);' in td_c28
assert 'if(len >= 2 && td_seat_others())' in td_c28  # the grenade relay; the raw step relays are gone, the world update says the steps
assert 'plain talk rides on to the rest of the table' in td_c28
assert 'td_relay_others_unreliable(seat, data, len);' in td_c28
assert "the rest of a fellow's word waits for its own stone" in td_c28
assert 'td_peer' not in td_c28

# td_c29: every seat its own purse, coop stone B1. The purse, the
# shelf and the store's already-sent word were one host-wide thing;
# a fellow's /buy charged the host's purse and read the host's shelf.
# Now each seat holds its own purse, its own shelf and its own sent
# word, and the store answers each holder on that seat's wire alone.
td_c29 = (root / 'src/td_server.c').read_text()
# the seat's own purse, shelf and smoke claim
assert 'static int td_seat_zc[TD_COOP_MAX];' in td_c29
assert 'static int td_seat_zc_staked[TD_COOP_MAX];' in td_c29
assert 'static unsigned char td_seat_store_level[TD_COOP_MAX][TD_STORE_ITEMS];' in td_c29
assert 'static int td_seat_ext_smoke[TD_COOP_MAX];' in td_c29
# the seat-only word, and the store said per seat
assert 'static void td_send_seat_chat(int seat, const char* message)' in td_c29
assert 'static void td_store_state_send(int seat, double now)' in td_c29
assert 'td_send_seat(seat, buf, pos);' in td_c29
# the host keeps its own calls at seat 0, the guests at their own seat
assert td_c29.count('td_store_command(line, seat);') == 1
assert td_c29.count('td_store_command(line, 0);') == 1
assert td_c29.count('td_dosh_command(line, seat);') == 1
assert td_c29.count('td_dosh_command(line, 0);') == 1
# the stake opens a seat's purse at its own first rise
assert 'td_seat_zc_staked[seat] = 1;' in td_c29
assert 'td_seat_store_level[seat][25] = 1; /* rifle_lvl1 */' in td_c29
# the store's word is owed again at stake, claim and seat close
assert td_c29.count('td_store_seat_resend[seat] = 0.0;') == 3
# the guest's claim rides its own EXTINFO case
assert 'td_seat_ext_smoke[seat] = 1;' in td_c29
assert td_c29.count('td_seat_ext_smoke[seat] = 0;') == 1
# the wave's pay lands in every holder's purse
assert 'td_seat_zc[s] += bonus;' in td_c29
# the guest's own words answered on its seat
assert '"%d Zedcreds in hand.",' in td_c29
assert "The sentries answer the host's hand only for now." in td_c29
# the host's cards drive the host's body alone, and a guest's cards drive
# that guest's own body: the buy is carried out on the buyer's own hand
assert 'td_store_apply_seat(seat, index)' in td_c29
assert ': td_store_apply(index);' in td_c29
assert 'const unsigned char* owned = seat ? td_seat_store_level[seat] : td_store_level;' in td_c29
assert 'int* purse = seat ? &td_seat_zc[seat] : &td_zc;' in td_c29
# the old host-wide sent state is gone
assert 'td_store_resend_next' not in td_c29
assert 'td_store_sent_' not in td_c29

# td_c30: the teeth know the guests, coop stone B2. A seat's own step
# reports are the server's only map of where a fellow stands, the bite
# that empties one is told to the whole table, the world update says
# every seat at its own id, and a seat that stands up leaves the field
# instead of lingering at its last step.
td_c30 = (root / 'src/td_server.c').read_text()
# the seat's own body, as far as the server ever knows it
assert 'static int td_seat_hp[TD_COOP_MAX];' in td_c30
assert 'static float td_seat_pos[TD_COOP_MAX][3];' in td_c30
assert 'static float td_seat_ori[TD_COOP_MAX][3];' in td_c30
assert 'static int td_seat_pos_known[TD_COOP_MAX];' in td_c30
# the seats hold the ids under the walkers' own first, or the build breaks
assert 'td_seat_ids_below_zombies[TD_COOP_MAX <= TD_ZOMBIE_ID_FIRST ? 1 : -1]' in td_c30
# the step and the view are read for the seat, never relayed raw:
# this fork's raw step carries no seat id, and another's client
# would take it for its own correction
assert 'memcpy(v, data + 1, sizeof(v));' in td_c30
assert td_c30.count('td_seat_pos_known[seat] = 1;') == 2  # the spawn seed and the step
assert td_c30.count('td_seat_pos_known[seat] = 0;') == 1  # the seat's close
assert "the step itself, unreliable as the walkers' own" not in td_c30
assert "the host's own step, told to the rest of the table" not in td_c30
assert 'td_relay_others_unreliable(seat, data, len);' in td_c30  # the trigger word stays
# the teeth try every seated fellow
assert 'static void td_seat_bite(int seat, td_zombie* z)' in td_c30
assert 'td_seat_hp[seat] -= 34;' in td_c30
assert 'td_seat_bite(seat, p);' in td_c30
assert 'kill[1] = (unsigned char)seat;' in td_c30
# the rise starts whole, once: the seat's own ceiling of tough skin
# stands over it, and its own pouch and blocks come with it
assert td_c30.count('td_seat_hp[seat] = 100 + td_seat_max_hp_bonus[seat];') == 1
assert 'td_seat_grenades[seat] = 3;' in td_c30
assert 'td_seat_blocks[seat] = 50;' in td_c30
# the seed sits in td_spawn_guest, not the host's own spawn: the
# guest's colour line names the seat, the host's names zero, and the
# CI broke the day the seed landed on the wrong one
assert 'if(td_seat_grenades[seat] == 0 && td_seat_blocks[seat] == 0)' in td_c30
assert td_c30.count('buf[0] = PACKET_SETHP_ID;') == 8  # the host's, the seat's, the guest's own, the crush's, the acid's, the blast's, the burst's and the boomer's
# the world update says every seat at its own id: the walkers' first
# id stays four, the seats below it, the wire's own order kept
assert 'static unsigned char buf[1 + 24 * (TD_ZOMBIE_ID_FIRST + TD_ZOMBIE_MAX)];' in td_c30
assert 'const int here = seat == 0' in td_c30
assert 'td_put_vec3(buf + pos, td_seat_pos[seat][0],' in td_c30
# the seat that stands up leaves the field
assert 'left[0] = PACKET_PLAYERLEFT_ID;' in td_c30
# the world's end clears the seats' bodies too
assert 'memset(td_seat_hp, 0, sizeof(td_seat_hp));' in td_c30
assert 'memset(td_seat_pos, 0, sizeof(td_seat_pos));' in td_c30

# td_c31: the defender's rise rerolls - the source's own defender_spawn
# ported to the letter. A random land column in a ring around the core,
# sixteen rolls a ring, a roll kept only when no standing zombie stands
# within thirty blocks, the ring widening by twenty-five out to six
# hundred, and the core's own ground the whole-map-pressed last resort.
# The host and every guest rise by it, first spawn and respawn alike.
td_c31 = (root / 'src/td_server.c').read_text()
assert td_c31.count('static void td_defender_spawn(float* ox, float* oy, float* oz) {') == 1
assert td_c31.count('static void td_random_location(int x1, int y1, int x2, int y2, int* ox, int* oy) {') == 1
# a land column is one whose layer 62 stands solid, the source's own test.
# The land of the ring is read from the world's own layer 62 through the
# index, and the roll picks its column out of that index.
assert '#define TD_LAND_Z 62' in td_c31
assert 'libvxl_map_fill_solid_columns(&td_world, TD_LAND_Z, td_land_bits,' in td_c31
assert 'libvxl_map_issolid(&td_world, i, j, TD_LAND_Z)' in td_c31
# the source's own numbers: thirty off a standing zombie, fifty out from
# the core, sixteen rolls, twenty-five a ring, six hundred the ceiling
assert 'const float keep = 30.0F;' in td_c31
assert 'for(radius = first_ring; radius < 600; radius += 25) {' in td_c31
assert 'dx * dx + dy * dy < keep * keep' in td_c31
# the fallback stands on the core's own ground
assert 'td_random_location(td_core_x - 2, td_core_y - 2, td_core_x + 3, td_core_y + 3' in td_c31
# the rise's own height: the column's top plane less the source's 2.4
assert td_c31.count('(float)top[1] - 2.4F;') == 2
# every defender rises by it, and the old core-adjacent roll is gone
assert td_c31.count('td_defender_spawn(&x, &y, &z);') == 2
assert 'td_rng() % 6' not in td_c31
assert 'td_core_top_z - 1.0F' not in td_c31
# the calls sit in their own functions, the CI's own lesson about anchors
assert 'if(!bench && td_core_valid)\n\t\ttd_defender_spawn(&x, &y, &z);' in td_c31
# a guest on the bench does not rise on the defender's ground
assert 'if(td_core_valid && td_seat_team[seat] != TD_TEAM_SPECTATOR)\n\t\ttd_defender_spawn(&x, &y, &z);' in td_c31
# the helpers stand before the spawns that call them
assert td_c31.index('static void td_defender_spawn') < td_c31.index('static void td_spawn_player(void) {')

# hud_c17: the Join spends its word. The field takes a host's own
# address - dotted, packed into the integer the aos:// link speaks, or
# already the integer itself - and the join road never starts the
# embedded server: the address is the whole word.
hud_c17 = (root / 'src/hud.c').read_text()
assert 'static bool towerdefense_join_host = false;' in hud_c17
assert 'if(towerdefense_join_host) {' in hud_c17
assert 'hud_textbox(ctx, towerdefense_friend_code, sizeof(towerdefense_friend_code), MU_OPT_NOINTERACT)' in hud_c17  # the beta stood the field down
assert 'if(mu_button_ex(ctx, "Join", 0, 0)) {' not in hud_c17
assert 'sscanf(code, "%u.%u.%u.%u:%u", &a, &b, &c, &d, &port) == 5' in hud_c17
assert '(a << 24) | (b << 16) | (c << 8) | d, port);' in hud_c17
assert 'sscanf(code, "%u:%u", &a, &b) == 2' in hud_c17
assert 'server_c(addr, "Tower Defense", 0);' in hud_c17
assert "Type the host's code first" in hud_c17
assert 'The code does not read as an address' in hud_c17

harness_c19 = r'''
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "td_horde.h"
#include "td_physics.h"

/* A world flat from a ground at 60, two blocks of marker standing at the
   heart, and a one-block step just east of it. */
static int load_column(void* ctx, int x, int y, uint64_t* out) {
    uint64_t col = 0xFULL << 60;
    (void)ctx;
    if(x == 256 && y == 256)
        col |= 0x3ULL << 58;
    if(x == 257 && y == 256)
        col |= 1ULL << 59;
    *out = col;
    return 1;
}

int main(void) {
    td_horde_config cfg;
    td_horde_spawn_at due[TD_H_MAX_ZOMBIES];
    td_horde_cell route[256];
    td_physics_body b;
    td_physics_input in;
    td_physics_step_result r;
    float carry = 0.0f;
    float min_z;
    int got = 0, i, guard = 0, climbed = 0, n = 0;
    double at;
    static int rx[48], ry[48];

    td_horde_config_default(&cfg);
    cfg.core_x = 256;
    cfg.core_y = 256;
    cfg.core_top_z = 58;
    assert(td_horde_start(&cfg, load_column, NULL) == 1);
    assert(td_horde_running() == 1);
    assert(td_horde_dig_enabled() == 1);
    assert(td_horde_dig_seconds() > 0.3 && td_horde_dig_seconds() < 0.4);
    assert(td_horde_solid(300, 300, 60) == 1);
    assert(td_horde_solid(300, 300, 59) == 0);
    assert(td_horde_solid(256, 256, 58) == 1);
    assert(td_horde_solid(256, 256, 57) == 0);
    assert(td_horde_ground(256, 256) == 58);
    assert(td_horde_ground(300, 300) == 60);
    assert(td_horde_stand_floor(300, 300) == 60);
    assert(td_horde_distance(246, 256) == 10);
    assert(td_horde_distance_at(246, 256, 60) == 10);
    assert(td_horde_dig_distance_at(246, 256, 60) == 10);
    assert(td_horde_near_core(258, 258, 2) == 1);
    assert(td_horde_near_core(259, 258, 2) == 0);
    assert(td_horde_wave_target(1) == 5);
    assert(td_horde_wave_target(6) == 35);

    /* the wave rises when the prep ends, and its five come due */
    td_horde_restart(0.0);
    td_horde_tick(cfg.prep_seconds + 0.05);
    assert(td_horde_phase() == TD_HORDE_WAVE);
    assert(td_horde_wave() == 1);
    assert(td_horde_fronts(1) == 1);
    assert(td_horde_safety_fired() == 0);
    at = cfg.prep_seconds + 0.05;
    while(got < 5 && guard < 200) {
        ++guard;
        at += 0.25;
        td_horde_tick(at);
        got += td_horde_take_due(due + got, TD_H_MAX_ZOMBIES - got, at);
    }
    assert(guard <= 200);
    assert(got == 5);
    assert(td_horde_up() == 5);
    for(i = 0; i < 5; ++i) {
        assert(due[i].x >= 0 && due[i].x < 512);
        assert(due[i].y >= 0 && due[i].y < 512);
        assert(due[i].z == 60); /* born on the plain, never on the marker */
        assert(due[i].at > cfg.prep_seconds);
    }
    for(i = 0; i < 5; ++i)
        td_horde_on_zombie_killed();
    assert(td_horde_up() == 0);
    assert(td_horde_wave_cleared() == 1);
    td_horde_tick(at + 0.1);
    assert(td_horde_phase() == TD_HORDE_INTERMISSION);
    assert(td_horde_core_hp() == cfg.core_hp);

    /* the veto: a block stands, a ring that seals the last way in does not */
    assert(td_horde_can_build(250, 256, 59) == 1);
    for(i = 250; i <= 262; ++i) {
        rx[n] = i; ry[n++] = 250;
        rx[n] = i; ry[n++] = 262;
    }
    for(i = 251; i <= 261; ++i) {
        rx[n] = 250; ry[n++] = i;
        rx[n] = 262; ry[n++] = i;
    }
    assert(n == 48);
    assert(td_horde_can_build_line(rx, ry, n) == 0);
    assert(td_horde_can_build_line(rx, ry, 22) == 1); /* half a ring stands */

    /* the walk's own trace, the far end first and the heart last */
    n = td_horde_trace_route(100, 256, route, 256);
    assert(n >= 150 && n <= 160);
    assert(route[0].x == 100 && route[0].y == 256 && route[0].z == 60);
    assert(route[n - 1].x == 256 && route[n - 1].y == 256);

    /* a body dropped on the plain comes to rest on its feet */
    memset(&b, 0, sizeof b);
    b.pos.x = 300.5f;
    b.pos.y = 300.5f;
    b.pos.z = 50.0f;
    b.ori.x = 1.0f;
    b.airborne = 1;
    td_physics_input_clear(&in);
    (void)td_physics_advance(&b, &in, 2.0f, &carry);
    assert(!b.airborne);
    assert(b.vel.z == 0.0f);
    assert(fabsf(b.pos.z - 57.75f) < 0.02f);
    assert(b.pos.x == 300.5f && b.pos.y == 300.5f);

    /* a held jump rises over a block, and no further */
    min_z = b.pos.z;
    for(i = 0; i < 60; ++i) {
        in.jump = !b.airborne;
        (void)td_physics_advance(&b, &in, TD_P_FIXED_STEP, &carry);
        if(b.pos.z < min_z)
            min_z = b.pos.z;
    }
    assert(min_z < 56.6f);
    assert(min_z > 55.5f);

    /* west over the step and the marker's own column: each climbed in
       its turn, then the plain again, resting */
    memset(&b, 0, sizeof b);
    b.pos.x = 258.5f;
    b.pos.y = 256.5f;
    b.pos.z = 50.0f;
    b.ori.x = 1.0f;
    b.airborne = 1;
    td_physics_input_clear(&in);
    carry = 0.0f;
    (void)td_physics_advance(&b, &in, 2.0f, &carry);
    assert(fabsf(b.pos.z - 57.75f) < 0.02f);
    in.mb = 1;
    min_z = b.pos.z;
    for(i = 0; i < 300; ++i) {
        r = td_physics_advance(&b, &in, TD_P_FIXED_STEP, &carry);
        climbed |= r.climbed;
        if(b.pos.z < min_z)
            min_z = b.pos.z;
    }
    assert(climbed);
    assert(min_z < 56.0f);      /* stood on the marker's own top */
    assert(b.pos.x < 254.0f);   /* and walked on well past it */
    assert(b.pos.y == 256.5f);
    assert(fabsf(b.pos.z - 57.75f) < 0.02f);

    td_horde_stop();
    assert(td_horde_running() == 0);
    puts("Horde field, wave, veto and physics tests passed");
    return 0;
}
'''
with tempfile.TemporaryDirectory() as d:
    c = Path(d) / 'horde_test.c'
    exe = Path(d) / 'horde_test'
    c.write_text(harness_c19)
    subprocess.run([cc, '-std=c99', '-Wall', '-Wextra', '-Werror',
                    '-I' + str(root / 'src'), str(c),
                    str(root / 'src/td_horde.c'), str(root / 'src/td_physics.c'),
                    '-lm', '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

# td_c32: the reading walks the fronts the wave itself opens. The source's
# ranked_corner hands the named pool's own lot out first, the drawn order
# kept between the drawn - the scout's rank alone paints the ways in from
# fronts the wave never opens, the shortest sites camped on every wave
# while the drawn take their turn.
td_c32 = (root / 'src/td_horde.c').read_text()
assert td_c32.count('int td_horde_ranked_corner(int rank) {') == 1
assert td_c32.count('if(h_cfg.spawn_named && rank < h_lot_n)') == 1
assert td_c32.count('return h_lot[rank];') == 1
assert td_c32.index('if(h_cfg.spawn_named && rank < h_lot_n)') > td_c32.index('int td_horde_ranked_corner(int rank) {')
assert td_c32.index('return h_lot[rank];') > td_c32.index('if(h_cfg.spawn_named && rank < h_lot_n)')
assert td_c32.index('return h_lot[rank];') < td_c32.index('int td_horde_spawn_pool(void) {')

# harness_c20: the trail's own chain, run headless. The server's real route
# reading - the very functions the wire speaks - is lifted verbatim out of
# td_server.c at run time and set against the real horde module on the
# harness c19 plain. The reading is driven the way the host drives it: the
# prep's ways in said whole, a reading that has not changed not said again
# until the set's refresh comes due, the wave's read from the pack's own
# head, the intermission's from the anchors, the clear owed its empty
# paths, and a named map's ways in painted on the very fronts the wave
# walks.
td_c20_server = (root / 'src/td_server.c').read_text()
assert td_c20_server.count('/* the ways in: trails as paths') == 1
assert td_c20_server.count("/* the horde's own tick: the phases said") == 1
trail_block = td_c20_server[
    td_c20_server.rindex('/*', 0, td_c20_server.index('/* the ways in: trails as paths')):
    td_c20_server.rindex('/*', 0, td_c20_server.index("/* the horde's own tick: the phases said"))]
assert 'static int td_compress_waypoints(' in trail_block
assert 'static void td_write_path(' in trail_block
assert 'static void td_route_reading(' in trail_block
assert 'static void td_clear_trails(' in trail_block

harness_c20_head = r'''
/* The trail's own chain, run headless: the server's real route reading,
   lifted verbatim out of td_server.c, against the real horde module on
   the harness c19 plain. The wire is captured whole, the phases driven
   the way the host drives them. */
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "td_horde.h"

#define SMOKE_PACKET_ID 0x7F
#define SMOKE_SUB_PATH 2
#define TD_TRAIL_MAX 255
#define TD_ZOMBIE_MAX 250

typedef struct {
    int x, y, z;
} td_trail_point;

/* the server's own state the reading reads */
static int td_core_x = 256, td_core_y = 256;
static double td_world_time = 0.1;
static double td_trail_resend_next = 0.0;
static int td_trail_sent_any[TD_H_SITES];
static td_trail_point td_trail_sent[TD_H_SITES][TD_TRAIL_MAX];
static int td_trail_sent_n[TD_H_SITES];
static const uint32_t td_front_colour[TD_H_SITES] = {
    0xFF8000, 0xFF38B8, 0x3098FF, 0xFFE530, 0xFF2828,
    0x40FF40, 0x00F0E8, 0xB050FF, 0xC8FF40, 0x20D0A0
};

/* the roster the walking reading scans */
typedef struct {
    float x, y, z;
} td_vec3;
typedef struct {
    td_vec3 pos;
    int airborne;
} td_body;
typedef struct {
    int used, alive, ahead_id, spawn_corner;
    td_body body;
} td_zombie;
static td_zombie td_zombies[TD_ZOMBIE_MAX];

/* the wire, captured whole */
#define CAP_MAX 64
#define CAP_LEN 1024
static unsigned char cap[CAP_MAX][CAP_LEN];
static size_t cap_len[CAP_MAX];
static int cap_n = 0;

static void td_send_raw(const unsigned char* data, size_t len) {
    if(!data || len < 7 || len > CAP_LEN || cap_n >= CAP_MAX)
        return;
    if(data[0] != SMOKE_PACKET_ID || data[1] != SMOKE_SUB_PATH)
        return;
    memcpy(cap[cap_n], data, len);
    cap_len[cap_n] = len;
    ++cap_n;
}

static void td_put_u16le(unsigned char* out, unsigned v) {
    out[0] = (unsigned char)(v & 0xFFu);
    out[1] = (unsigned char)((v >> 8) & 0xFFu);
}

static int cap_full(void) {
    int n = 0;
    for(int k = 0; k < cap_n; ++k)
        if(cap_len[k] >= 7 && cap[k][6] > 0)
            ++n;
    return n;
}

static int cap_empty(void) {
    int n = 0;
    for(int k = 0; k < cap_n; ++k)
        if(cap_len[k] == 7 && cap[k][6] == 0)
            ++n;
    return n;
}

static int cap_corner(int k) {
    return (k >= 0 && k < cap_n && cap_len[k] >= 7) ? cap[k][2] : -1;
}

static int cap_first_x(int k) {
    return cap[k][7] | (cap[k][8] << 8);
}

static int cap_first_y(int k) {
    return cap[k][9] | (cap[k][10] << 8);
}

/* the plain the harness c19 stands on */
static int load_column(void* ctx, int x, int y, uint64_t* out) {
    uint64_t col = 0xFULL << 60;
    (void)ctx;
    if(x == 256 && y == 256)
        col |= 0x3ULL << 58;
    if(x == 257 && y == 256)
        col |= 1ULL << 59;
    *out = col;
    return 1;
}
'''

harness_c20_main = r'''
static int checks_failed = 0;

static void check(int ok, const char* what) {
    if(!ok) {
        ++checks_failed;
        fprintf(stderr, "TRAIL CHECK FAILED: %s\n", what);
    }
}

/* the reading's own slate, wiped between stages that each stand alone */
static void slate_wipe(void) {
    memset(td_trail_sent_any, 0, sizeof td_trail_sent_any);
    memset(td_trail_sent_n, 0, sizeof td_trail_sent_n);
    memset(td_trail_sent, 0, sizeof td_trail_sent);
    td_trail_resend_next = 0.0;
}

static void cap_dump(const char* tag) {
    fprintf(stderr, "%s: cap_n=%d full=%d empty=%d\n", tag, cap_n, cap_full(), cap_empty());
    for(int k = 0; k < cap_n && k < 8; ++k)
        fprintf(stderr, "  pkt%d corner=%d count=%d len=%d first=(%d,%d)\n",
                k, cap_corner(k), cap_len[k] >= 7 ? cap[k][6] : -1, (int)cap_len[k],
                cap_len[k] >= 12 ? cap_first_x(k) : -1,
                cap_len[k] >= 12 ? cap_first_y(k) : -1);
}

int main(void) {
    td_horde_config cfg;
    td_horde_spawn_at due[TD_H_MAX_ZOMBIES];
    int got = 0, guard = 0, i;
    double at;

    /* the unnamed plain */
    td_horde_config_default(&cfg);
    cfg.core_x = 256;
    cfg.core_y = 256;
    cfg.core_top_z = 58;
    check(td_horde_start(&cfg, load_column, NULL) == 1, "start");
    td_horde_restart(0.0);
    td_horde_tick(0.1);
    check(td_horde_phase() == TD_HORDE_PREP, "prep phase");
    check(td_horde_fronts(td_horde_wave() + 1) == 1, "prep fronts");

    /* stage 1: the prep's ways in said whole */
    slate_wipe();
    cap_n = 0;
    td_route_reading(td_horde_wave() + 1, 0);
    cap_dump("prep");
    check(cap_n == 1, "prep one packet");
    check(cap_full() == 1 && cap_empty() == 0, "prep packet full");
    check(cap_n > 0 && cap_corner(0) == td_horde_ranked_corner(0), "prep corner ranked 0");
    {
        int ax = -1, ay = -1;
        int anc = td_horde_corner_anchor(td_horde_ranked_corner(0), &ax, &ay);
        fprintf(stderr, "prep: ranked0=%d anchor=%d (%d,%d)\n",
                td_horde_ranked_corner(0), anc, ax, ay);
        check(anc == 1, "prep anchor valid");
    }

    /* stage 2: a reading that has not changed is not said again until
       the set's refresh comes due */
    slate_wipe();
    cap_n = 0;
    td_route_reading(td_horde_wave() + 1, 0);
    {
        int sent = cap_n;
        td_route_reading(td_horde_wave() + 1, 0);
        check(cap_n == sent, "unchanged reading silent");
        td_world_time = 10.0;
        td_route_reading(td_horde_wave() + 1, 0);
        check(sent > 0 && cap_n == sent + 1 && cap_full() == sent + 1, "refresh resend");
        cap_dump("resend");
    }

    /* stage 3: the wave walks, read from the pack's own head */
    at = cfg.prep_seconds + 0.05;
    td_horde_tick(at);
    check(td_horde_phase() == TD_HORDE_WAVE, "wave phase");
    check(td_horde_wave() == 1, "wave number");
    while(got < 5 && guard < 200) {
        ++guard;
        at += 0.25;
        td_horde_tick(at);
        got += td_horde_take_due(due + got, TD_H_MAX_ZOMBIES - got, at);
    }
    check(got == 5, "five due");
    check(td_horde_up() == 5, "five up");
    fprintf(stderr, "wave: got=%d up=%d fronts(cur)=%d fronts(next)=%d ranked0=%d\n",
            got, td_horde_up(), td_horde_fronts(td_horde_wave()),
            td_horde_fronts(td_horde_wave() + 1), td_horde_ranked_corner(0));
    if(got > 0) {
        fprintf(stderr, "wave: due0=(%d,%d,%d) corner=%d\n",
                due[0].x, due[0].y, due[0].z, due[0].corner);
        for(i = 0; i < got; ++i)
            check(due[i].corner == td_horde_ranked_corner(0), "due corner ranked 0");
        td_zombies[0].used = 1;
        td_zombies[0].alive = 1;
        td_zombies[0].ahead_id = -1;
        td_zombies[0].spawn_corner = due[0].corner;
        td_zombies[0].body.airborne = 0;
        td_zombies[0].body.pos.x = (float)due[0].x + 0.5f;
        td_zombies[0].body.pos.y = (float)due[0].y + 0.5f;
        td_zombies[0].body.pos.z = 57.75f; /* the plain's floor: 60 less 2.25 */
        {
            int qx = (int)floorf(td_zombies[0].body.pos.x);
            int qy = (int)floorf(td_zombies[0].body.pos.y);
            int qz = (int)floorf(td_zombies[0].body.pos.z + 2.25f);
            td_horde_cell road[256];
            int tn = td_horde_trace_route(qx, qy, road, 256);
            fprintf(stderr, "wave: head=(%d,%d,%d) fd=%d manual trace n=%d",
                    qx, qy, qz, td_horde_distance_at(qx, qy, qz), tn);
            if(tn > 0)
                fprintf(stderr, " first=(%d,%d,%d) last=(%d,%d,%d)",
                        road[0].x, road[0].y, road[0].z,
                        road[tn - 1].x, road[tn - 1].y, road[tn - 1].z);
            fprintf(stderr, "\n");
        }
        slate_wipe();
        cap_n = 0;
        td_route_reading(td_horde_wave(), 1);
        cap_dump("wave");
        check(cap_n == 1 && cap_full() == 1, "wave one full packet");
        if(cap_n > 0) {
            check(cap_corner(0) == due[0].corner, "wave corner");
            check(cap_len[0] >= 12 && cap_first_x(0) == due[0].x && cap_first_y(0) == due[0].y,
                  "wave head start");
        }
    }

    /* stage 4: the intermission's ways in, read from the anchors */
    for(i = 0; i < got; ++i)
        td_horde_on_zombie_killed();
    check(td_horde_up() == 0, "wave cleared");
    check(td_horde_wave_cleared() == 1, "wave cleared flag");
    td_horde_tick(at + 0.1);
    check(td_horde_phase() == TD_HORDE_INTERMISSION, "intermission phase");
    check(td_horde_fronts(td_horde_wave() + 1) == 2, "intermission fronts");
    slate_wipe();
    cap_n = 0;
    td_route_reading(td_horde_wave() + 1, 0);
    cap_dump("intermission");
    check(cap_full() == 2 && cap_empty() == 0, "intermission two full");
    if(cap_n >= 2) {
        check(cap_corner(0) == td_horde_ranked_corner(0), "intermission corner 0");
        check(cap_corner(1) == td_horde_ranked_corner(1), "intermission corner 1");
    }

    /* stage 5: the clear owed its empty paths, the cleared way re-said */
    cap_n = 0;
    td_clear_trails();
    cap_dump("clear");
    check(cap_empty() == 2 && cap_full() == 0, "clear empties");
    cap_n = 0;
    td_route_reading(td_horde_wave() + 1, 0);
    check(cap_full() == 2, "cleared way re-said");
    td_horde_stop();

    /* stage 6: the named map, its ways in painted on the fronts the
       wave walks */
    slate_wipe();
    td_world_time = 0.1;
    td_horde_config_default(&cfg);
    cfg.core_x = 256;
    cfg.core_y = 256;
    cfg.core_top_z = 58;
    cfg.spawn_x[0] = 60;  cfg.spawn_y[0] = 60;  cfg.spawn_z[0] = 60;
    cfg.spawn_x[1] = 452; cfg.spawn_y[1] = 452; cfg.spawn_z[1] = 60;
    cfg.spawn_named = 1;
    cfg.spawn_count = 2;
    cfg.spawn_point_cap = 2;
    check(td_horde_start(&cfg, load_column, NULL) == 1, "named start");
    td_horde_restart(0.0);
    td_horde_tick(0.1);
    check(td_horde_phase() == TD_HORDE_PREP, "named prep phase");
    check(td_horde_fronts(td_horde_wave() + 1) == 1, "named prep fronts");
    for(i = 0; i < 2; ++i) {
        int ax = -1, ay = -1;
        int anc = td_horde_corner_anchor(i, &ax, &ay);
        fprintf(stderr, "named: site%d anchor=%d (%d,%d)\n", i, anc, ax, ay);
    }
    fprintf(stderr, "named: ranked0=%d\n", td_horde_ranked_corner(0));
    cap_n = 0;
    td_route_reading(td_horde_wave() + 1, 0);
    cap_dump("named prep");
    check(cap_n == 1 && cap_full() == 1 && cap_empty() == 0, "named prep one full");
    check(cap_n > 0 && cap_corner(0) == td_horde_ranked_corner(0), "named prep corner");
    at = cfg.prep_seconds + 0.05;
    td_horde_tick(at);
    check(td_horde_phase() == TD_HORDE_WAVE, "named wave phase");
    got = 0;
    guard = 0;
    while(got < 5 && guard < 200) {
        ++guard;
        at += 0.25;
        td_horde_tick(at);
        got += td_horde_take_due(due + got, TD_H_MAX_ZOMBIES - got, at);
    }
    check(got == 5, "named five due");
    fprintf(stderr, "named: got=%d due0corner=%d painted=%d\n",
            got, got > 0 ? due[0].corner : -1, cap_n > 0 ? cap_corner(0) : -1);
    for(i = 0; i < got; ++i)
        if(cap_n > 0)
            check(due[i].corner == cap_corner(0), "named wave walks the painted front");
    td_horde_stop();

    if(checks_failed == 0) {
        puts("Trail route reading tests passed");
        return 0;
    }
    fprintf(stderr, "TRAIL: %d check(s) failed\n", checks_failed);
    return 1;
}
'''

harness_c20 = harness_c20_head + trail_block + harness_c20_main

with tempfile.TemporaryDirectory() as d:
    c = Path(d) / 'trail_test.c'
    exe = Path(d) / 'trail_test'
    c.write_text(harness_c20)
    subprocess.run([cc, '-std=c99', '-Wall', '-Wextra', '-Werror',
                    '-I' + str(root / 'src'), str(c),
                    str(root / 'src/td_horde.c'), str(root / 'src/td_physics.c'),
                    '-lm', '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

# td_c33: the wheel, served whole. The pie menu (extension 0x31) rides the
# offer first - the page the wheel opens on every time it is opened - with
# the teamplay word (48) beside it, and a fellow's VersionSend is answered
# with the offer now, not silence: the guest seats are served their own.
# The nine rings are the source's own, ring for ring and word for word:
# the Tower Defense ring in every context, the pointing rings that carry
# the aimed place for the %h of the client's own, the words sent to
# no-one in particular, the warnings and the asking sent to the player
# under the crosshair alone (%p), and the taunt sent to the whole server.
# The slices land as chat lines the client sends: /pm answers to the one
# player alone, /pingmark is parsed back into a ping the colour of the
# team that said it - a second between the marks whatever said them - and
# the client's own ping word is relayed the same way. /clearwave sweeps
# the standing wave out, fouling the score book as the source's own
# cheat word does.
td_c33 = (root / 'src/td_server.c').read_text()
assert '#define TD_EXT_PIEMENU_ID 0x31' in td_c33
assert '#define TD_EXT_TEAMPLAY_ID 48' in td_c33
assert '#define TD_PACKET_PIEMENU_ID 0x71' in td_c33
assert '#define TD_PACKET_TEAMPLAY_ID 112' in td_c33
assert 'TD_PIE_WORLD (TD_PIE_BLOCK | TD_PIE_SKY)' in td_c33
assert 'TD_PIE_PLAYER (TD_PIE_TEAMMATE | TD_PIE_ENEMY)' in td_c33
assert 'static const td_pie_ring_def td_pie_rings[] = {' in td_c33
assert td_c33.count('td_pie_ring_def') == 4  # the type's opening and close, the rings themselves, the pointer walk
assert td_c33.count('td_pie_slice_def') == 3  # the slice's type, its field and its array
assert '{"/turret1", "Turret 1", "buys a tier 1 sentry", 0}' in td_c33
assert '{"/turretremove", "Take down", "takes down your sentries", 0}' in td_c33
assert '{"/clearwave", "Clear wave",' in td_c33
assert '"Deactivates score tracking for this run", 0}' in td_c33
assert '{"/tips", "Tips", "raises the mode\'s own page", 0}' in td_c33
assert td_c33.count('"/pingmark %h Enemy Here!", "Enemy Here!", "", 0}') == 2  # the ground and the player rings
assert '{"/pm %p Above You!", "Above You!", "", 0}' in td_c33
assert '{"/pm %p Help Me Build", "Help Me Build", "", 0}' in td_c33
assert td_c33.count('{"Affirmative", "", "", 0}') == 1  # the words sent to no-one: plain chat
assert '{"I See You", "", "", 1}' in td_c33  # the taunt rides the whole server
assert '{"Say Goodbye", "", "", 1}' in td_c33
# the wire: a 0xFF says UTF-8, the bytes and the NUL end them; the client
# takes the menu whole or refuses it whole
assert 'buf[(*pos)++] = 0xFF;' in td_c33
assert 'buf[pos++] = TD_PACKET_PIEMENU_ID;' in td_c33
assert 'buf[pos++] = 0; /* the Menu sub packet */' in td_c33
assert 'buf[pos++] = ring->contexts;' in td_c33
assert 'buf[pos++] = (unsigned char)(ring->slices[i].global ? 1 : 0);' in td_c33
assert 'td_send_seat(seat, buf, pos);' in td_c33
# the teamplay word's own setting: the whole of the features, the north
# toward y = 0
assert 'cfg[2] = 1 | 2 | 4; /* team ESP, pings, compass */' in td_c33
assert 'td_put_f32le(cfg + 7, -1.0F);' in td_c33
# the offer and the claims, host and guest alike
assert td_c33.count('case PACKET_VERSIONSEND_ID:') == 2  # host and guest: each seat is offered its own
assert 'offer[1] = 4;' in td_c33
assert 'offer[2] = TD_EXT_PIEMENU_ID;' in td_c33
assert 'offer[4] = TD_EXT_TEAMPLAY_ID;' in td_c33
assert td_c33.count('case TD_PACKET_TEAMPLAY_ID:') == 2  # the relay word, both roads
assert 'td_seat_ext_pie[seat] = 1;' in td_c33
assert 'td_seat_ext_teamplay[seat] = 1;' in td_c33
assert 'td_seat_ext_outfit[seat] = 1;' in td_c33
assert 'td_ext_pie = 1;' in td_c33
assert 'td_ext_teamplay = 1;' in td_c33
# the host's own claim alone speaks for the host: a guest's claim never
# sets the host's own flag
assert td_c33.count('td_ext_outfit = 1;') == 1  # the host's claim
assert 'if(td_seat_ext_outfit[seat] && !outfit_had) {' in td_c33
assert 'td_send_teamplay_config(0);' in td_c33
assert 'td_send_teamplay_config(seat);' in td_c33
assert 'td_send_pie_menu(0);' in td_c33
assert 'td_send_pie_menu(seat);' in td_c33
# the latecomer sees the true faces of the wave in progress
assert 'outfit[2] = (unsigned char)td_zombies[k].id;' in td_c33
assert 'outfit[3] = TD_OUTFIT_ZOMBIE;' in td_c33
# the team the fellow sits on, kept for the ping's colour and the relay's ear
assert 'td_seat_team[seat] = data[2] > 1 ? TD_TEAM_SPECTATOR : data[2];' in td_c33
# /pm: the words to the one player alone, the sender's own name on them
assert 'static void td_pm_command(int seat, const unsigned char* data, size_t len) {' in td_c33
assert 'td_send_seat_chat(seat, "No such player to tell.");' in td_c33
assert 'buf[pos++] = 1; /* the team read, to the one alone */' in td_c33
assert 'td_send_seat(dest, buf, pos);' in td_c33
assert 'td_pm_command(seat, data, len);' in td_c33
assert 'td_pm_command(0, data, len);' in td_c33
# /pingmark: the numbers the client filled in, the words the wheel drew
assert 'static void td_pingmark_command(int seat, const unsigned char* data, size_t len) {' in td_c33
assert 'td_send_seat_chat(seat, "usage: /pingmark x y z <what to say>");' in td_c33
assert 'buf[pos++] = 1 | 2; /* in the world and on the minimap */' in td_c33
assert td_c33.count('buf[pos++] = team == 0 ? 0x70 : 0xE0;') == 2  # the word and the relay, one colour a team
assert td_c33.count('td_seat_last_ping[seat] = td_world_time;') == 2  # the pace whatever said them
assert 'td_pingmark_command(seat, data, len);' in td_c33
assert 'td_pingmark_command(0, data, len);' in td_c33
# the client's own ping word: relayed, the sender filled in by the table
assert 'static void td_teamplay_relay(int seat, const unsigned char* data, size_t len) {' in td_c33
assert 'memcpy(v, data + 3, sizeof(v));' in td_c33
assert 'reason = data + 24;' in td_c33
# /clearwave: the cheat word, both roads
assert td_c33.count('td_clear_wave_host();') == 3  # the safety net and the two command roads
assert 'strcmp(line, "/clearwave") == 0' in td_c33
assert 'Commands here: /clearwave, /dosh, /boss, /turret, /money, /buy, /difficulty' in td_c33
assert 'Commands here: /clearwave, /dosh, /boss, /money, /buy, /difficulty' in td_c33
# the wheel's word and the ping's clock stand down with the seats they rode in on
assert 'memset(td_seat_ext_pie, 0, sizeof(td_seat_ext_pie));' in td_c33
assert 'memset(td_seat_ext_teamplay, 0, sizeof(td_seat_ext_teamplay));' in td_c33
assert 'memset(td_seat_team, 0, sizeof(td_seat_team));' in td_c33
assert 'memset(td_seat_last_ping, 0, sizeof(td_seat_last_ping));' in td_c33
assert 'td_seat_ext_pie[seat] = 0;' in td_c33
assert 'td_seat_last_ping[0] = 0.0;' in td_c33

print('Pie menu and teamplay pins passed')

# td_c34: a sentry never answers to a seat's own name. The turret subs
# are the wire's own road, but the ids one to three are a fellow's at
# the table, so the guns start above the seats, wrap above them too,
# and the build breaks the day it stops holding.
td_c34 = (root / 'src/td_server.c').read_text()
assert '#define TD_TURRET_ID_FIRST 4' in td_c34
assert 'typedef char td_turret_ids_above_seats[TD_TURRET_ID_FIRST >= TD_COOP_MAX ? 1 : -1];' in td_c34
assert 'static unsigned char td_turret_next_id = TD_TURRET_ID_FIRST;' in td_c34
assert td_c34.count('td_turret_next_id = TD_TURRET_ID_FIRST;') == 2  # the opening name and the world's close
assert 'if(++id == 0)\n\t\t\t\t\tid = TD_TURRET_ID_FIRST;' in td_c34  # the wrap never lands on a seat
assert 'td_turret_next_id = (unsigned char)(id == 255 ? TD_TURRET_ID_FIRST : id + 1);' in td_c34
assert "the wire's own name for it, above the seats" in td_c34
assert 'td_turret_next_id = 1;' not in td_c34
assert 'id == 255 ? 1 : id + 1' not in td_c34

print('Turret id pins passed')

# td_c35: the boss stone A, the ball that stands and rolls. The wire's
# seventh, eighth and ninth subs fed from the embedded server: the
# composition, the three phases the fight asks (seek, melee, ranged),
# the crush, the acid bolt as the grenade word at a face no slot holds,
# and the chats the command owes. The fury, the flee and the bite on the
# builder's works stay stones to come.
td_c35 = (root / 'src/td_server.c').read_text()
assert '#define TD_BOSS_MAX 8' in td_c35
assert '#define TD_BOSS_PIECES 54' in td_c35
assert '#define TD_BOSS_RADIUS 2.8f' in td_c35
assert '#define TD_BOSS_HP 8000' in td_c35
assert '#define TD_BOSS_BOLT_THROWER 254' in td_c35
assert 'enum { TD_BOSS_SEEK, TD_BOSS_MELEE, TD_BOSS_RANGED, TD_BOSS_FURY,' in td_c35
assert 'TD_BOSS_FLEE };' in td_c35
assert 'static td_boss td_bosses[TD_BOSS_MAX];' in td_c35
assert 'static int td_boss_ground(int x, int y, float bottom) {' in td_c35
assert 'static void td_boss_spawn(const float* at) {' in td_c35
assert 'static void td_boss_hurt(td_boss* b, int amount, const float* from, int attacker) {' in td_c35
assert 'static void td_boss_full_send(void) {' in td_c35
assert 'static void td_boss_move_send(void) {' in td_c35
assert 'static void td_boss_damage_send(int seat, const td_boss* b, int damage,' in td_c35
assert 'static void td_boss_tick(void) {' in td_c35
assert 'static void td_boss_shot_host(void) {' in td_c35
assert 'static void td_boss_command(int seat, const char* line) {' in td_c35
# the tick and the shot ride the host's own beat
assert td_c35.count('td_boss_tick();') == 1
assert td_c35.count('td_boss_shot_host();') == 1
# the wire's own words: the full set, a ball a move (the reader walks
# ten byte strides, the record is eleven), the shooter's own number
assert 'buf[1] = SMOKE_SUB_BOSS_FULL;' in td_c35
assert 'buf[1] = SMOKE_SUB_BOSS_MOVE;' in td_c35
assert 'buf[1] = SMOKE_SUB_BOSS_DAMAGE;' in td_c35
assert 'unsigned char buf[3 + 11];' in td_c35
assert '(p->variant << 4) | (p->part << 1)' in td_c35
# the composition's own dice, the source's own seed
assert 'seed = 0x5eed123u ^ (uint32_t)id * 2654435761u;' in td_c35
assert 'seed = seed * 1664525u + 1013904223u;' in td_c35
# the commands and the chats they owe, host hand and seat hand both
assert td_c35.count('td_boss_command(0, line);') == 1
assert td_c35.count('td_boss_command(seat, line);') == 1
assert '"The boss rolls in."' in td_c35
assert '"The boss falls apart."' in td_c35
assert '"The living call the boss."' in td_c35
assert '"The ball sweeps out with the wave."' in td_c35
assert '"The balls sweep out with the wave."' in td_c35
# the world's own closes: the wave sweeps the balls, the world's stop
# and start both leave none standing
assert td_c35.count('memset(td_bosses, 0, sizeof(td_bosses));') == 3
# stone B took the borders stone A drew: the fury and the flee now
# stand in the enum beside the three phases the fight first asked,
# and the boomer head rides the ball's own books - their pins live
# in the stone B section below

print('Boss stone A pins passed')

# td_c36: the base fight's own parity with the source: the chase leap
# and its breaker strokes, the stuck press and the flank it takes, the
# crush kick the client spends on its own velocity, the tell in the
# source's own numbers, and the whole a latecomer is owed at the claim.
td_c36 = (root / 'src/td_server.c').read_text()
assert '#define TD_BOSS_LEAP_SPEED 9.0f' in td_c36
assert '#define TD_BOSS_LEAP_UP 12.0f' in td_c36
assert '#define TD_BOSS_LEAP_EVERY 3.0' in td_c36
assert '#define TD_BOSS_LEAP_CHANCE 0.5' in td_c36
assert '#define TD_BOSS_STROKE_EVERY 0.6' in td_c36
assert '#define TD_BOSS_STUCK_BREAK 2.0' in td_c36
assert '#define TD_BOSS_STUCK_STROKES 2' in td_c36
assert '#define TD_BOSS_AVOID_TIME 4.0' in td_c36
assert '#define TD_BOSS_CRUSH_KNOCK 0.22f' in td_c36
assert '#define TD_BOSS_JUMP_LIFT -0.36f' in td_c36
assert '#define TD_PACKET_CRUSH_KICK_ID 40' in td_c36
# the breaker stroke: the band off the world and the wire both, the
# core's own column and zone held, a face no slot holds on the action
assert 'static void td_boss_stroke(int x, int y, int z_from, int z_to) {' in td_c36
assert 'td_core_column_cell(x, y, z) || td_core_zone_cell(x, y, z)' in td_c36
assert 'buf[1] = TD_BOSS_BOLT_THROWER; /* a face no slot holds */' in td_c36
assert 'td_horde_map_edit(x, y, z, 0);' in td_c36
# the chase leap on the source's own dice, and the arc it flies
assert '43758.5453' in td_c36
assert 'b->vel[2] = -TD_BOSS_LEAP_UP;' in td_c36
assert td_c36.count('b->leaping = 1;') == 2  # the chase leap and the flee's own
# the stuck press: two strokes a wall, then the flank
assert 'if(b->stuck_for >= TD_BOSS_STUCK_BREAK) {' in td_c36
assert 'b->avoid_x = -diry * side;' in td_c36
# the bite's kick: told to the body's own client alone, the source's
# own numbers - the shove along the bearing, the jump's lift
assert 'static void td_boss_crush_kick(int seat, const td_boss* b) {' in td_c36
assert td_c36.count('td_put_f32le(buf + 9, TD_BOSS_JUMP_LIFT);') == 1
assert td_c36.count('td_boss_crush_kick(0, b);') == 1
assert td_c36.count('td_boss_crush_kick(seat, b);') == 1
# the whole a latecomer is owed at the claim itself
assert 'static int td_boss_full_pack(unsigned char* buf) {' in td_c36
assert td_c36.count('td_boss_full_send_seat(seat);') == 1
# the tell in the source's own numbers, and not the port's first guess
assert '0x00, 0xFF, 0x00, 0xFF, 1, 1);' in td_c36
assert '0x00, 0xFF, 0x00, 0xFF, 15, 5);' not in td_c36

print('Boss leap, breaker and kick pins passed')

# td_c37: the acid the ball's bolt leaves at its landing - the pool it
# paints, the vapour the landing owes, the hurt of standing in it, and
# the melt that takes the paint cell by cell, the bedrock's own face
# owed back. All the source's own numbers, the fall alone credited.
td_c37 = (root / 'src/td_server.c').read_text()
assert '#define TD_ACID_SPITS 16' in td_c37
assert '#define TD_ACID_MELTS 256' in td_c37
assert '#define TD_ACID_RESTORES 64' in td_c37
assert '#define TD_ACID_POOL 1' in td_c37
assert '#define TD_ACID_BEAT 0.5' in td_c37
assert '#define TD_ACID_MELT 5.0' in td_c37
assert '#define TD_ACID_CRUMBLE 0.12' in td_c37
assert '#define TD_ACID_HURT 15' in td_c37
assert '#define TD_ACID_COLOUR 0x5AFF3Cu' in td_c37
assert '#define TD_ACID_PAINTER 254' in td_c37
assert '#define TD_ACID_BED_FIRST (255 - TD_ACID_BEDS)' in td_c37
# the bolt booked to burst when the client's fuse runs out
assert 'static void td_acid_spit_book(const float* at, double when) {' in td_c37
assert td_c37.count('td_acid_spit_book(at_pos, td_world_time + (double)rode);') == 1
# the paint's own words: the colour said first, then the builds that
# wear it, the melt leaving by the same hand
assert 'static void td_acid_colour_said(unsigned colour) {' in td_c37
assert td_c37.count('buf[1] = TD_ACID_PAINTER;') == 3
assert 'libvxl_map_set(&td_world, x, y, z, 0x7F000000u | colour);' in td_c37
assert 'td_acid_cell_painted(pool_x[k], pool_y[k], pool_z[k], TD_ACID_COLOUR);' in td_c37
assert 'td_acid_cell_painted(r->x, r->y, r->z, r->colour);' in td_c37
# the burst: the pool's own guards (the core's column and zone held),
# the two beds of vapour on the round-robin hand, the landing's hurt
assert 'static void td_acid_explode(const float* pos) {' in td_c37
assert 'if(td_core_column_cell(cx, cy, cz))' in td_c37
assert 'TD_ACID_BED_FIRST + td_acid_smoke_next * 2' in td_c37
assert '(td_acid_smoke_next + 1) % (TD_ACID_BEDS / 2)' in td_c37
assert td_c37.count('td_boss_smoke(bed') == 2
assert '0x5A, 0xFF, 0x3C, 0xE8, 7, 4)' in td_c37
assert '(unsigned)(TD_ACID_MELT * 10.0), 8);' in td_c37
assert 'static void td_acid_hurt(int seat, const float* at) {' in td_c37
assert 'td_set_player_hp(td_player.hp - TD_ACID_HURT, TD_KILL_FALL,' in td_c37
assert td_c37.count('fz = (int)floorf(td_player.body.pos.z + 2.25f);') == 3  # the zombie's stand, the ball's hide and the core's own mend
# the bedrock painted but never taken: its own face booked back, a
# second pool over its own paint keeping the first booking
assert 'r->colour = was;' in td_c37
assert 'was != (0x7F000000u | TD_ACID_COLOUR)' in td_c37
# the clock: the bolts burst, the melts come due a cell a pass, the
# beat burns whoever stands in the paint, all on the world's own tick
assert 'static void td_acid_tick(double now) {' in td_c37
assert td_c37.count('td_acid_tick(td_world_time);') == 1
# the resets: the wave's sweep, the world's stop and its start all
# leave no bolt owed and no pool burning
assert td_c37.count('td_acid_reset();') == 3
assert 'memset(td_acid_spits, 0, sizeof(td_acid_spits));' in td_c37

print('Boss acid pool pins passed')

# td_c38: the boss stone's second half - the fury and the flee the fight's
# own ledger asks, the boomer heads the fury spits, the sentries' hunt of
# the ball and the ball's dig of their column, the boss waves the horde
# stands, and the fellows' own rounds on the ball. All the source's own
# numbers: the burst and its window, the shares each paid once, the mend's
# own clock, the leap out along the border, the quarter-grenade burst.
td_c38 = (root / 'src/td_server.c').read_text()
assert '#define TD_BOSS_FURY_BURST 500.0f' in td_c38
assert '#define TD_BOSS_FURY_WINDOW 3.0' in td_c38
assert '#define TD_BOSS_FURY_TIME 15.0' in td_c38
assert '#define TD_BOSS_FURY_SPIT_EVERY 1.0' in td_c38
assert '#define TD_BOSS_FURY_SMOKE_EVERY 0.5' in td_c38
assert '#define TD_BOSS_FURY_DIG_EVERY 0.6' in td_c38
assert '#define TD_BOSS_FURY_KNOCK_SHARE 0.35f' in td_c38
assert '#define TD_BOSS_HEAL_SHARE 0.30f' in td_c38
assert '#define TD_BOSS_FLEE_SHARE 0.20f' in td_c38
assert '#define TD_BOSS_HEAL_PHASES_MAX 2' in td_c38
assert '#define TD_BOSS_HEAL_SECONDS 30.0' in td_c38
assert '#define TD_BOSS_HEAL_SMOKE_EVERY 0.6' in td_c38
assert '#define TD_BOSS_FLEE_LEAP_EVERY 1.8' in td_c38
assert '#define TD_BOSS_EDGE_LOOK 8.0f' in td_c38
assert '#define TD_BOSS_HEAD_THROWER 255' in td_c38
assert '#define TD_BOSS_HEAD_ARM 1.0' in td_c38
assert '#define TD_BOSS_HEAD_SPITS 16' in td_c38
assert '#define TD_BOSS_HEAD_SCALE 0.25f' in td_c38
assert '#define TD_BOSS_HEAD_BITE 2.0f' in td_c38
assert '#define TD_BOSS_BLAST_K 4096.0f' in td_c38
assert '#define TD_BOSS_BLAST_CUTOFF 16.0f' in td_c38
assert '#define TD_BOSS_TURRET_TARGET_BASE 1000' in td_c38
assert '#define TD_BOSS_TURRET_DIG_REACH 5.5f' in td_c38
assert 'TD_BOSS_RANGED, TD_BOSS_FURY,' in td_c38
assert 'TD_BOSS_FLEE };' in td_c38
assert 'double next_head, next_smoke, next_heal_smoke;' in td_c38
assert 'int fury_due, fury_said, heals_spent;' in td_c38
assert 'double heal_acc, heal_due;' in td_c38
assert 'double hurt_at[64];' in td_c38
assert 'int hurt_head, hurt_n;' in td_c38
assert 'float heat[TD_COOP_MAX + TD_TURRET_MAX];' in td_c38
assert 'hurt_at[64]' in td_c38
assert 'static const float shares[5] = { 0.80f, 0.60f, 0.50f,' in td_c38
assert '0.40f, 0.30f };' in td_c38
assert 'v0 *= TD_BOSS_FURY_KNOCK_SHARE;' in td_c38
assert td_c38.count('b->fury_due = 1;') == 2
assert '&& share <= TD_BOSS_FLEE_SHARE' in td_c38
assert '&& b->heals_spent < TD_BOSS_HEAL_PHASES_MAX' in td_c38
assert '++b->heals_spent;' in td_c38
assert 'b->heal_due = (double)(b->hp_max - b->hp);' in td_c38
assert 'static void td_head_spit_book(const float* pos, double at) {' in td_c38
assert 'static void td_boss_head(const float* from, const float* aim) {' in td_c38
assert 'td_head_spit_book(at_pos, td_world_time + (double)rode + TD_BOSS_HEAD_ARM);' in td_c38
assert 'buf[1] = TD_BOSS_HEAD_THROWER;' in td_c38
assert 'td_put_f32le(buf + 2, rode + (float)TD_BOSS_HEAD_ARM);' in td_c38
assert 'static int td_boss_can_see(const float* a, const float* b) {' in td_c38
assert 'static float td_boss_blast(const float* blast, const float* who, float scale) {' in td_c38
assert 'static void td_blast_hurt(int seat, int dmg, const float* at) {' in td_c38
assert 'static void td_boss_turret_bite(const float* at, float radius) {' in td_c38
assert 'td_boss_turret_bite(pos, TD_BOSS_HEAD_BITE);' in td_c38
assert 'static void td_head_explode(const float* pos) {' in td_c38
assert 'static void td_head_tick(double now) {' in td_c38
assert td_c38.count('td_head_tick(td_world_time);') == 1
assert 'memset(td_head_spits, 0, sizeof(td_head_spits));' in td_c38
assert '0xFF, 0x20, 0x20, 0xE8, 1, 2);' in td_c38
assert td_c38.count('0xA8, 0xC8, 0xFF, 0xE8, 1, 2);') == 2
assert 'static int b_heat_any(int turret_k) {' in td_c38
assert 'if(!b_heat_any(k))' in td_c38
assert 'static void td_turret_vs_boss(int k, td_turret* t, double now) {' in td_c38
assert td_c38.count('td_turret_vs_boss(k, t, now);') == 1
assert 'int boss_aim;' in td_c38
assert '(t->aim >= 0 || t->boss_aim ? 1 : 0)' in td_c38
assert 'sp = 6; sp < steps; ++sp' in td_c38
assert '(int)(dist / 0.25f)' in td_c38
assert 'from, TD_COOP_MAX + k);' in td_c38
assert 'const int tk = tid[at] - TD_COOP_MAX;' in td_c38
assert td_c38.count('TD_BOSS_TURRET_DIG_REACH') == 2
assert td_c38.count('td_boss_stroke(td_turrets[tk].x,') == 1
assert '|| b->phase == TD_BOSS_FLEE)' in td_c38
assert td_c38.count('&& b->phase != TD_BOSS_FURY') == 2
assert td_c38.count('!= TD_BOSS_FLEE)') == 1
assert td_c38.count('b->phase == TD_BOSS_SEEK || b->phase == TD_BOSS_FURY)') == 1
assert 'b->next_leap = now + TD_BOSS_FLEE_LEAP_EVERY;' in td_c38
assert td_c38.count('TD_BOSS_EDGE_LOOK') == 7
assert 'dirx = -ty;' in td_c38
assert 'diry = tx;' in td_c38
assert 'b->heal_due -= whole;' in td_c38
assert 'static unsigned char td_seat_tool[TD_COOP_MAX];' in td_c38
assert 'static unsigned char td_seat_primary[TD_COOP_MAX];' in td_c38
assert 'static double td_seat_next_shot[TD_COOP_MAX];' in td_c38
assert td_c38.count('td_seat_tool[seat] = TD_TOOL_WEAPON;') == 2
assert td_c38.count('td_seat_primary[seat] = 0;') == 2
assert td_c38.count('td_seat_next_shot[seat] = 0.0;') == 2
assert td_c38.count('td_seat_next_shot[seat] = td_world_time;') == 1
assert td_c38.count('td_seat_tool[seat] = data[2];') == 1
assert 'static void td_boss_shot_seat(int seat) {' in td_c38
# the eye's ray is walked once, to the nearest ball it meets: a ball
# behind a wall is never paid for
assert 'static int td_boss_ray_hit(const float* eye, const float* dir, float* out_at) {' in td_c38
assert 'int k = td_boss_ray_hit(eye, dir, at);' in td_c38
assert ('dmg = td_guns[td_seat_weapon[seat] % 3]\n'
        '\t       [td_seat_gun_tier(seat)].damage[0]\n'
        '\t      + td_seat_gun_damage_bonus[seat][td_seat_weapon[seat] % 3];') in td_c38
assert 'td_boss_hurt(&td_bosses[k], dmg, at, seat);' in td_c38
assert 'td_boss_damage_send(seat, &td_bosses[k], dmg, at);' in td_c38
assert td_c38.count('td_boss_shot_seat(seat);') == 1
assert td_c38.count('|| now < td_seat_next_shot[seat])') == 1
assert 'static int td_ball_wave_count(int wave) {' in td_c38
assert 'return wave / 10 - 1;' in td_c38
assert 'static int td_boss_standing(void) {' in td_c38
assert 'td_horde_ball_wave_next(td_ball_wave_count(td_horde_wave() + 1))' in td_c38
assert td_c38.count('td_horde_balls_standing(td_boss_standing());') == 1
assert 'td_horde_safety_fired() && !td_boss_standing()' in td_c38
assert 'td_horde_ranked_corner(k % pool)' in td_c38
assert 'td_horde_spawn_site(corner, &ax, &ay)' in td_c38
assert 'at[2] = 0.0f;' in td_c38
assert '"Wave %d: %d boss%s coming"' in td_c38
assert 'balls > 1 ? "es" : ""' in td_c38
td_c38_h = (root / 'src/td_horde.c').read_text()
assert td_c38_h.count('static int h_ball_next = 0;') == 1
assert td_c38_h.count('static int h_ball_now = 0;') == 1
assert td_c38_h.count('static int h_hold = 0;') == 1
assert td_c38_h.count('int n = h_ball_now > 0 ? 0 : td_horde_wave_zombies(h_wave);') == 1
assert td_c38_h.count('h_ball_now = h_ball_next;') == 1
assert td_c38_h.count('h_ball_next = 0;') == 4
assert td_c38_h.count('h_deadline = h_ball_now > 0 ? -1.0') == 1
assert td_c38_h.count('h_pending_n == 0 && h_up <= 0 && h_hold <= 0') == 1
assert td_c38_h.count('void td_horde_ball_wave_next(int balls) {') == 1
assert td_c38_h.count('void td_horde_balls_standing(int standing) {') == 1
assert td_c38_h.count('int td_horde_spawn_site(int corner, int* x, int* y) {') == 1
assert td_c38_h.count('*x = h_cfg.spawn_x[corner];') == 1
assert td_c38_h.count('*y = h_cfg.spawn_y[corner];') == 1
td_c38_hh = (root / 'src/td_horde.h').read_text()
assert 'void td_horde_ball_wave_next(int balls);' in td_c38_hh
assert 'void td_horde_balls_standing(int standing);' in td_c38_hh
assert 'int td_horde_spawn_site(int corner, int* x, int* y);' in td_c38_hh

print('Boss stone B pins passed')

# td_c39: the boss purse scales to the heads the field holds
td_c39 = (root / 'src/td_server.c').read_text()
assert '#define TD_BOSS_HEAD_FACTOR 2.5' in td_c39
assert td_c39.count('static int td_boss_field_heads(void) {') == 1
assert td_c39.count('if(td_player.spawned && td_player.team != TD_TEAM_SPECTATOR)') >= 1
assert td_c39.count('td_boss_field_heads();') == 1
assert td_c39.count('if(td_seats[seat] && td_seat_team[seat] != TD_TEAM_SPECTATOR)') == 1
assert td_c39.count('purse *= TD_BOSS_HEAD_FACTOR;') == 1
assert td_c39.count('b->hp = b->hp_max = (int)(purse + 0.5);') == 1
assert 'b->hp = b->hp_max = TD_BOSS_HP;' not in td_c39

print('Boss headcount purse pins passed')

# td_c40: the thrower's own burst - the flight booked, the landing paid
td_c40 = (root / 'src/td_server.c').read_text()
for td_c40_pin in ('#define TD_NADE_MAX_FUSE 3.0f', '#define TD_NADE_SPEED_CAP 2.0f',
                   '#define TD_NADE_BOUNCE 0.36f', '#define TD_NADE_THROW_NEAR 10.0f',
                   '#define TD_NADE_IN_FLIGHT 16'):
    assert td_c40_pin in td_c40
assert td_c40.count('} td_thrown_nade;') == 1
assert td_c40.count('static td_thrown_nade td_thrown_nades[TD_NADE_IN_FLIGHT];') == 1
assert td_c40.count('static int td_nade_clip(int x, int y, int z) {') == 1
assert td_c40.count('if(z == TD_H_D - 1)') == 1
assert td_c40.count('static float td_nade_ball_hit(') == 1
assert td_c40.count('static void td_nade_simulate(') == 1
assert td_c40.count('left -= TD_BOSS_NADE_TICK;') == 1
assert td_c40.count('static void td_nade_explode(const td_thrown_nade* g) {') == 1
assert td_c40.count('td_set_player_hp(td_player.hp - dmg, TD_KILL_GRENADE,') == 2  # the thrower's burst and the boomer's
# the thrower's own burst pays the walk it reaches, and the fall belongs
# to the hand that threw it
assert td_c40.count('td_hurt_zombie(z, td_zombie_hp(z) - dmg, TD_KILL_GRENADE, g->seat);') == 1
assert td_c40.count('td_boss_hurt(b, dmg, pos, g->seat);') == 1
assert td_c40.count('td_boss_damage_send(g->seat, b, dmg, pos);') == 1
assert td_c40.count('if(nz >= 62) /* the bedrock never travels on the wire */') == 1
assert td_c40.count('td_core_column_cell(nx, ny, nz)') == 1
assert td_c40.count('libvxl_map_setair(&td_world, nx, ny, nz);') == 1
assert td_c40.count('static void td_nade_book(int seat, const unsigned char* data, size_t len) {') == 1
assert td_c40.count('if(fuse < 0.0f)') == 1
assert td_c40.count('--td_player_grenades;') == 2
assert td_c40.count('fuse = TD_NADE_MAX_FUSE') == 1
assert td_c40.count('td_thrown_nades[best].at = td_world_time + (double)fuse;') == 1
assert td_c40.count('static void td_nade_tick(double now) {') == 1
assert td_c40.count('td_nade_explode(&td_thrown_nades[k]);') == 1
assert td_c40.count('td_nade_tick(td_world_time);') == 1
assert td_c40.count('td_nade_book(seat, data, len);') == 1
assert td_c40.count('td_nade_book(0, data, len);') == 1
assert 'the burst stays this' not in td_c40
assert 'stays a later stone (the craters)' not in td_c40

print('Thrower burst pins passed')


# td_c40b: the crater's own voice. The burst once dug the server's
# world twenty-seven cells deep but never said a word on the wire, so
# every client kept the blocks the blast had taken - the grenade that
# seemed to break nothing while the server's own ground stood open.
# The dig now rides the same word every dig rides: one destroy a
# cell, the thrower's own hand, the blocks the server took and only
# those.
td_c40b = (root / 'src/td_server.c').read_text()
assert td_c40b.count('unsigned char dug[1 + 1 + 1 + 12];') == 1
assert td_c40b.count('dug[2] = TD_DESTROY_BLOCK;') == 1
assert td_c40b.count('dug[1] = (unsigned char)g->seat;') == 1
# the voice stands inside the blast's own dig, and nowhere else
assert td_c40b.index('static void td_nade_explode(') \
    < td_c40b.index('unsigned char dug[1 + 1 + 1 + 12];')
assert td_c40b.index('unsigned char dug[1 + 1 + 1 + 12];') \
    < td_c40b.index('static void td_nade_book(')
assert td_c40b.count('td_put_u32le(dug + 11, (uint32_t)nz);') == 1
assert td_c40b.count('td_send_raw(dug, sizeof(dug));') == 1
print('Nade crater voice pins passed')


td_c41 = (root / 'src/td_server.c').read_text()
assert td_c41.count('#define TD_DIFFICULTY_EASY_TURRET 1.4f') == 1
assert td_c41.count('#define TD_DIFFICULTY_EASY_WAVE 2.0f') == 1
assert td_c41.count('#define TD_DIFFICULTY_HARD_TURRET 0.8f') == 1
assert td_c41.count('#define TD_DIFFICULTY_HARD_WAVE 0.5f') == 1
assert td_c41.count('enum { TD_DIFFICULTY_NORMAL, TD_DIFFICULTY_EASY, TD_DIFFICULTY_HARD };') == 1
assert td_c41.count('static int td_difficulty = TD_DIFFICULTY_NORMAL;') == 1
assert td_c41.count('static float td_difficulty_turret_scale(void) {') == 1
assert td_c41.count('static float td_difficulty_wave_pay(void) {') == 1
assert td_c41.count('static int td_difficulty_turret_damage(int level) {') == 1
assert td_c41.count('static void td_difficulty_command(int seat, const char* line) {') == 1
assert td_c41.count('Difficulty: easy - the guns bite 40% harder, the wave pays double.') == 1
assert td_c41.count('Difficulty: normal - the fight as it always stood.') == 1
assert td_c41.count('Difficulty: hard - the guns bite 20% softer, the wave pays half.') == 1
assert td_c41.count('The stand reads nothing: /difficulty easy, /difficulty normal, /difficulty hard') == 2
assert td_c41.count("memcmp(line, \"/difficulty\", 11) == 0") == 2
assert td_c41.count('td_difficulty_turret_damage(t->level)') == 2
assert td_c41.count('* td_difficulty_wave_pay() + 0.5f') == 1
assert td_c41.count('td_difficulty = TD_DIFFICULTY_NORMAL; /* the stand resets with the world */') == 1
# The levers are read where the guns bite and the wave pays, far above
# where the word lands: the helpers must stand before the first read or
# the builds wear an implicit declaration under -Werror.
assert td_c41.index('static int td_difficulty_turret_damage(int level) {') < td_c41.index('td_difficulty_turret_damage(t->level)')
assert td_c41.index('static float td_difficulty_wave_pay(void) {') < td_c41.index('* td_difficulty_wave_pay() + 0.5f')
assert 'Commands here: /clearwave, /dosh, /boss, /turret, /money, /buy, /difficulty' in td_c41
assert 'Commands here: /clearwave, /dosh, /boss, /money, /buy, /difficulty' in td_c41

print('Difficulty stand pins passed')


td_c42 = (root / 'src/td_server.c').read_text()
td_c42_horde = (root / 'src/td_horde.c').read_text()
td_c42_horde_h = (root / 'src/td_horde.h').read_text()
assert td_c42.count('#define TD_CORE_PAINTER 254') == 1
assert td_c42.count('static void td_kill_command(int seat) {') == 1
assert td_c42.count('td_kill_player(-1, TD_KILL_FALL);') == 2
assert td_c42.count('memcmp(line, "/kill", 5) == 0') == 2
assert td_c42.count('memcmp(line, "/core", 5) == 0') == 2
assert td_c42.count(', /difficulty, /kill, /core, /va, /brute");') == 2
assert td_c42.count('td_kill_command(seat);') == 1
assert td_c42.count('td_kill_command(0);') == 1
assert td_c42.count('static int td_core_land(int x, int y) {') == 1
assert td_c42.count('libvxl_map_get(&td_world, x, y, 62) != 0') == 1
assert td_c42.count('static void td_nearest_land(int* x, int* y) {') == 1
assert td_c42.count('static void td_erase_core_column(void) {') == 1
assert td_c42.count('static void td_build_core_column(int foot_z) {') == 1
assert td_c42.count('static void td_air_core_column(void) {') == 1
assert td_c42.count('0x7F3080FFu);') == 3
assert td_c42.count('static void td_core_command(int seat, const char* line) {') == 1
assert td_c42.count('The core only stands in a tower defense world.') == 1
assert td_c42.count('usage: /core x y [z] (the cell; z, the layer its foot stands in)') == 1
assert td_c42.count('The core already stands at %d, %d.') == 1
assert td_c42.count('The core stands at %d, %d.') == 1
assert td_c42.count("the core moved to %d, %d by %s's word") == 1
assert td_c42.count('td_horde_move_core(td_core_x, td_core_y,') == 1
# the levers of tour 113 taught the lesson: every helper stands above its
# first read, or the builds wear an implicit declaration under -Werror
assert td_c42.index('static void td_core_command(int seat, const char* line) {') < td_c42.index('td_core_command(seat, line)')
assert td_c42.index('static void td_kill_command(int seat) {') < td_c42.index('td_kill_command(seat);')
assert td_c42_horde.count('void td_horde_move_core(int x, int y, int top_z) {') == 1
assert td_c42_horde.count('h_dirty = 1;') == 2
assert td_c42_horde_h.count('void td_horde_move_core(int x, int y, int top_z);') == 1
assert 'td_horde_move_core' in td_c42_horde_h

print('Kill and core words pins passed')


td_c43 = (root / 'src/td_server.c').read_text()
td_c43_hud = (root / 'src/hud.c').read_text()
td_c43_h = (root / 'src/td_server.h').read_text()
assert td_c43.count('static const char* (*td_map_advance_hook)(void);') == 1
assert td_c43.count('void td_server_set_map_advance_hook(const char* (*hook)(void)) {') == 1
assert td_c43.count('const char* td_server_map_path(void) {') == 1
assert td_c43.count('static void td_map_advance_command(int seat) {') == 1
assert td_c43.count('Map advance: no other map stands beside the course in the game files.') == 1
assert td_c43.count('Map advance: %s stands next - leave and press Tower Defense to play it.') == 1
assert td_c43.count('memcmp(line, "/va", 3) == 0') == 2
assert td_c43.count('memcmp(line, "/mapadvance", 11) == 0') == 2
assert td_c43.count('td_map_advance_command(seat);') == 1
assert td_c43.count('td_map_advance_command(0);') == 1
assert td_c43.count(', /difficulty, /kill, /core, /va, /brute");') == 2
assert td_c43_hud.count('static const char* towerdefense_map_advance_next(void) {') == 1
assert td_c43_hud.count('td_server_set_map_advance_hook(towerdefense_map_advance_next);') == 1
assert td_c43_hud.count('towerdefense_selected = idx + 1;') == 1
assert td_c43_hud.count('idx = (i + 1) % n;') == 1
assert td_c43_h.count('const char* td_server_map_path(void);') == 1
assert td_c43_h.count('void td_server_set_map_advance_hook(const char* (*hook)(void));') == 1
# the words stand above the hands that call them, the lesson the red run taught
assert td_c43.index('static void td_map_advance_command(int seat) {') < td_c43.index('td_map_advance_command(seat);')
assert td_c43.index('static const char* (*td_map_advance_hook)(void);') < td_c43.index('static void td_map_advance_command(int seat) {')
assert td_c43_hud.index('towerdefense_map_advance_next(void) {') < td_c43_hud.index('static void hud_towerdefense_init')

print('Map advance word pins passed')


td_c44 = (root / 'src/td_server.c').read_text()
td_c44_horde = (root / 'src/td_horde.c').read_text()
td_c44_horde_h = (root / 'src/td_horde.h').read_text()
# the specials' own stand, the source's six tuning rows verbatim
assert td_c44.count('TD_SPECIAL_SPITTER,') == 1
assert td_c44.count('TD_SPECIAL_COUNT') >= 3
assert td_c44.count('{"Spitter", 65, 5, 3, 0, 0, 0, 0, 0, 4, 1, 0, 100},') == 1
assert td_c44.count('{"Tank", 69, 10, 3, 0, 0, 0, 0, 0, 3, 1, 0, 20},') == 1
assert td_c44.count('{"Healer", 67, 8, 10, 0, 0, 0, 0, 0, 10, 3, 0, 100},') == 1
assert td_c44.count('{"Leaper", 66, 6, 7, 40, 4, 10, 3, 0, 0, 0, 0, 100},') == 1
assert td_c44.count('{"Breaker", 68, 7, 8, 60, 0, 0, 0, 0, 0, 0, 0, 100},') == 1
assert td_c44.count('{"Boomer", 70, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},') == 1
# the spitter's breath, the tuning the source stands
assert td_c44.count('#define TD_SPIT_EVERY 2.5') == 1
assert td_c44.count('#define TD_SPIT_RANGE 30') == 1
assert td_c44.count('#define TD_SPIT_MIN 3') == 1
assert td_c44.count('#define TD_SPIT_SPEED 10.0f') == 1
assert td_c44.count('#define TD_SPIT_OFF_SHUT 3.0f') == 1
assert td_c44.count('#define TD_SPIT_HOLD 30.0f') == 1
# the plan: the queue, the live kinds (the spitter's stone alone landed),
# the arithmetic, and the call at the wave's own word
assert td_c44.count('static int td_special_due[TD_SPECIAL_DUE_MAX];') == 1
assert td_c44.count('static int td_special_due_n = 0;') == 1
assert td_c44.count('td_special_live[TD_SPECIAL_COUNT] = {1, 1, 1, 1, 1, 0}') == 1  # spitter, tank, healer, leaper and breaker live
assert td_c44.count('static void td_plan_specials(void) {') == 1
assert td_c44.count('td_plan_specials();') == 1
assert td_c44.count('k == TD_SPECIAL_BOOMER') == 1
assert td_c44.count('td_special_due_n < TD_SPECIAL_DUE_MAX') == 1
assert td_c44.index('static void td_plan_specials(void) {') < td_c44.index('td_plan_specials();')
# the brute wears its own face, pays its own bounty, and a hand-placed
# one moves no count of the wave's ledger
assert td_c44.count('td_dress_zombie(int id, int outfit)') == 1
assert td_c44.count('z->special = st ? special : -1;') == 1
assert td_c44.count('z->off_ledger = off_ledger ? 1 : 0;') == 1
assert td_c44.count('z->outfit = st ? st->outfit : 0;') == 1
assert td_c44.count('z->bounty = st ? st->bounty : 0;') == 1
assert td_c44.count('if(!z->off_ledger)') == 1
assert td_c44.count('td_horde_on_zombie_killed();') >= 1
# the bounty pays the hand that felled it: the host's own purse for the
# host's hand, the guest's own purse for a guest's
assert td_c44.count('TD_STORE_PER_KILL + z->bounty;') == 2
assert 'td_seat_zc[killer_id] += TD_STORE_PER_KILL + z->bounty;' in td_c44
# a latecomer sees the true faces of the wave in progress
assert td_c44.count('td_zombies[k].outfit') == 2
# the tread a brute stands for: the healer alone waits a heel
assert td_c44.count('td_spawn_zombie(&due[k], kind, 0);') == 1
assert td_c44.count('TD_SPECIAL_HEALER && lead') == 1
# the spitter's own stand and breath
assert td_c44.count('static int td_spitter_nearest') == 1
assert td_c44.count('static void td_spitter_arc(') == 1
assert td_c44.count('static void td_spitter_tick(td_zombie* z) {') == 1
assert td_c44.count('td_spitter_tick(z);') == 1
assert td_c44.count('p->spit_off <= TD_SPIT_OFF_SHUT') == 2  # the breath of the stand and the windows' hold
assert td_c44.count('p->body.ori.x = -pdx / pd;') == 1  # the stand walks back out of the band
assert td_c44.count('(int)floorf(pos[2] + 2.25f) + 1.5f') == 1
assert td_c44.count('td_acid_spit_book(at_pos, now + (double)rode)') == 1
assert td_c44.count('the client draws the spitball') == 1
assert td_c44.count('td_boss_smoke(0, SMOKE_STYLE_SPRAY, at, 1,') == 1
assert td_c44.index('static int td_spitter_nearest') < td_c44.index('static void td_steer_zombie(td_zombie* p) {')
assert td_c44.index('static void td_spitter_tick(td_zombie* z) {') < td_c44.index('td_spitter_tick(z);')
# the word that stands a brute by hand, host and guest alike
assert td_c44.count('static void td_brute_command(int seat, const char* line) {') == 1
assert td_c44.count('usage: /brute <') == 1
assert td_c44.count('The waves alone stand a brute.') == 1
assert td_c44.count('No wave site stands a floor.') == 1
assert td_c44.count('The %s stands with the waves.') == 1
assert td_c44.count('memcmp(line, "/brute", 6) == 0') == 2
assert td_c44.count('td_brute_command(seat, line);') == 1
assert td_c44.count('td_brute_command(0, line);') == 1
assert td_c44.count('td_spawn_zombie(&at, kind, 1);') == 1
assert td_c44.count(', /va, /brute");') == 2
assert td_c44.index('static void td_brute_command(int seat, const char* line) {') < td_c44.index('td_brute_command(seat, line);')
# the stand the horde owes its floors and its pool
assert td_c44_horde_h.count('int td_horde_spawn_pool(void);') == 1
assert td_c44_horde_h.count('int td_horde_ranked_corner(int rank);') == 1
assert td_c44_horde_h.count('int td_horde_corner_anchor(int corner, int* x, int* y);') == 1
assert td_c44_horde_h.count('int td_horde_stand_floor(int x, int y);') == 1
assert td_c44_horde.count('int td_horde_spawn_pool(void) {') == 1
# the plan closes with the world it belonged to
assert td_c44.count('td_special_due_n = 0;') == 3

print('Spitter brute pins passed')


td_c45 = (root / 'src/td_server.c').read_text()
td_c45_horde = (root / 'src/td_horde.c').read_text()
td_c45_horde_h = (root / 'src/td_horde.h').read_text()
# the leaper's hunt, the tuning the source stands
assert td_c45.count('#define TD_LEAPER_HUNT_CHANCE 100') == 1
assert td_c45.count('#define TD_HUNT_SPRINT 6.0f') == 1
assert td_c45.count('#define TD_LEAP_EVERY 8.0') == 1
assert td_c45.count('#define TD_LEAP_HOLD 1.0') == 1
assert td_c45.count('#define TD_LEAP_PERCH 30') == 1
assert td_c45.count('#define TD_LEAP_COUNTRY 50') == 1
assert td_c45.count('#define TD_LEAP_LIFT 0.25f') == 1
assert td_c45.count('#define TD_PERCH_RISE 4') == 1
# the hunt's own name: the vote, read fresh every tick
assert td_c45.count('static int td_hunt_focus = -1;') == 1
assert td_c45.count('static void td_hunt_vote(void)') == 1
assert td_c45.count('td_hunt_vote();') == 1
assert td_c45.index('static void td_hunt_vote(void)') < td_c45.index('td_hunt_vote();')
assert td_c45.count('static int td_person_alive(int seat)') == 1
assert td_c45.count('static int td_person_pos(int seat, float* pos) {') == 1
assert td_c45.count('static void td_person_vel(int seat, float* vel) {') == 1
# the leaper picks its behaviour at the door: the share in a hundred
assert td_c45.count('z->hunts = (int)(td_rng() % 100u) < TD_LEAPER_HUNT_CHANCE ? 1 : 0;') == 1
assert td_c45.count('z->leap_ready = td_world_time + 2.0;') == 1
assert td_c45.count('if(special == TD_SPECIAL_LEAPER) {') == 1
# the plan grows a kind: the leaper's stone has landed
assert td_c45.count('td_special_live[TD_SPECIAL_COUNT] = {1, 1, 1, 1, 1, 0}') == 1  # spitter, tank, healer, leaper and breaker live
# the press: the hunter never walks the pack's road
assert td_c45.count('p->special == TD_SPECIAL_LEAPER && p->hunts') == 2  # the hunt's mind, and the prints it owes nothing
assert td_c45.count('td_leap_tick(p, hpos, hvel);') == 1
assert td_c45.count('p->input.sprint = pd > TD_HUNT_SPRINT;') == 1  # the hunt's press, the field steering first
assert td_c45.count('td_person_vel(td_hunt_focus, hvel);') == 1
assert td_c45.count('the road walks a hunter the hunt stands down or') == 1
# the pattern's three legs, declared above the steer and defined below
# the boss's own smoke
assert td_c45.count('static void td_leap_tick(td_zombie* z, const float* pos, const float* vel);') == 1
assert td_c45.count('static double td_coil_hold(void)') == 1
assert td_c45.count('return 0.5 + (top - 0.5) * draw;') == 1
assert td_c45.count('static void td_leap_start(td_zombie* z, const float* to, double due,') == 1
assert td_c45.count('static void td_leap_fly(td_zombie* z) {') == 1
assert td_c45.count('static void td_leap_tick(td_zombie* z, const float* pos, const float* vel) {') == 1
assert td_c45.count('inv = 32.0f * (float)hold;') == 1
assert td_c45.count('z->leap_ready = now + TD_LEAP_EVERY;') == 1
assert td_c45.index('static void td_leap_tick(td_zombie* z, const float* pos, const float* vel);') < td_c45.index('td_leap_tick(p, hpos, hvel);')
assert td_c45.index('static void td_leap_tick(td_zombie* z, const float* pos, const float* vel) {') < td_c45.index('td_leap_fly(z);')
# the pounce homes, the perch keeps its place, and both takeoffs announce
# themselves by the same dark red puff
assert td_c45.count('0x80, 0x10, 0x10, 0x70, 3, 2') == 2
assert td_c45.count('td_leap_start(z, to, due, 3);') == 1
assert td_c45.count('td_leap_start(z, to, due, 1);') == 1
assert td_c45.count('lead = (float)due * 0.7f;') == 1
# the perch ring reads the ground the horde itself walks
assert td_c45.count('td_horde_ground(px, py)') == 1
assert td_c45.count('td_horde_ground(qx, qy)') == 1
assert td_c45.count('if(qz > stand - TD_PERCH_RISE)') == 1
assert td_c45_horde_h.count('int td_horde_ground(int x, int y);') == 1
assert td_c45_horde.count('int td_horde_ground(int x, int y) {') == 1
# a leaper in flight is steered server side, before the world steps the
# body, and the pattern's own tick stands down while a flight holds it
assert td_c45.count('if(z->leap_stage == 1 || z->leap_stage == 3)') == 2
assert td_c45.count('td_leap_fly(z);') == 1
# the hunt's name closes with the world it belonged to
assert td_c45.count("td_hunt_focus = -1; /* the hunt's name closes with it */") == 1

print('Leaper hunt pins passed')


td_c46 = (root / 'src/td_server.c').read_text()
td_c46_horde = (root / 'src/td_horde.c').read_text()
td_c46_horde_h = (root / 'src/td_horde.h').read_text()
# the boomer's own rounds and wick, the tuning the source stands
assert td_c46.count('#define TD_BOOMER_WAVE_FIRST 6') == 1
assert td_c46.count('#define TD_BOOMER_WAVE_EVERY 5') == 1
assert td_c46.count('#define TD_BOOMER_WAVE_SCALE 60') == 1
assert td_c46.count('#define TD_BOOMER_FUSE 8.0') == 1
assert td_c46.count('#define TD_BOOMER_ARM 10') == 1
assert td_c46.count('#define TD_BOOMER_RED_LEAD 5.0') == 1
assert td_c46.count('#define TD_BOOMER_CORE_HURT 30') == 1
assert td_c46.count('#define TD_BOOMER_CHASE 30.0f') == 1
assert td_c46.count('#define TD_BOOMER_STUCK 1.0') == 1
# the wick's own clocks ride the walker itself, unlit at the door
assert td_c46.count('double bomb_at;') == 1
assert td_c46.count('double bomb_beat_at;') == 1
assert td_c46.count('int bomb_red;') == 1
assert td_c46.count('z->bomb_at = -1.0;') == 1
# the rounds the boomers own: thinned while the wave waits, each tread
# a boomer, and the horde's own scale is the word the host gives it
assert td_c46.count('static int td_boomer_wave(int wave) {') == 1
assert td_c46.count('td_horde_set_wave_scale(td_boomer_wave(td_horde_wave() + 1)') == 1
assert td_c46.count('} else if(td_boomer_wave(td_horde_wave())) {') == 1
assert td_c46.count('td_spawn_zombie(&due[k], TD_SPECIAL_BOOMER, 0);') == 1
assert td_c46_horde_h.count('void td_horde_set_wave_scale(int scale);') == 1
assert td_c46_horde.count('void td_horde_set_wave_scale(int scale) {') == 1
assert td_c46_horde.count('h_cfg.wave_scale = scale;') == 1
# the plan keeps no place for it: the boomer walks only its own rounds
assert td_c46.count('if(k == TD_SPECIAL_BOOMER)') == 1
# the wick: the arm, the pinned, the core light it; the fuse ends it;
# the blink rides a beat that quickens, a bed and a column its colours
assert td_c46.count('static void td_boomer_tick(td_zombie* z) {') == 1
assert td_c46.count('if(met || pinned || td_zombie_at_core(cx, cy, fz)) {') == 1
assert td_c46.count('z->bomb_at = now + TD_BOOMER_FUSE;') == 1
assert td_c46.count('td_kill_zombie(z, -1, TD_KILL_GRENADE);') == 1
assert td_c46.count('if(beat < 0.12)') == 1
assert td_c46.count('td_boss_smoke(1, SMOKE_STYLE_COLUMN, at, 1,') == 1
assert td_c46.count('td_boomer_tick(z);') == 1
assert td_c46.index('static void td_boomer_tick(td_zombie* z) {') < td_c46.index('td_boomer_tick(z);')
# the burst: the hole two blocks each way and four high, the grenade's
# own bite on both sides, the core's toll, the orange announcement
assert td_c46.count('static void td_boom_blast(td_zombie* z) {') == 1
assert td_c46.index('static void td_boom_blast(td_zombie* z);') < td_c46.index('td_boom_blast(z);')
assert td_c46.count('for(dx = -2; dx <= 2; ++dx)') == 1
assert td_c46.count('for(dz = -3; dz <= 0; ++dz)') == 1
# the boomer's own burst: no hand of a defender's did this, so the fall
# pays nobody
assert td_c46.count('td_hurt_zombie(q, td_zombie_hp(q) - dmg, TD_KILL_GRENADE, -1);') == 1
assert td_c46.count('td_horde_on_core_damaged(TD_BOOMER_CORE_HURT);') == 1
assert td_c46.count('td_boss_smoke(0, SMOKE_STYLE_BLAST, at, 4,') == 1
# a boomer always bursts in the end: the shot as much as the wick
assert td_c46.count('if(z->special == TD_SPECIAL_BOOMER && td_world_valid)') == 1
# the short chase: inside the reach, the person's ground is its road
assert td_c46.count('if(p->special == TD_SPECIAL_BOOMER && td_hunt_focus >= 0') == 1
# it votes only inside the reach of its chase
assert td_c46.count('if(!z->hunts && z->special != TD_SPECIAL_BOOMER)') == 1
assert td_c46.count('bd <= TD_BOOMER_CHASE * TD_BOOMER_CHASE)') == 1

print('Boomer blast pins passed')


td_c47 = (root / 'src/td_server.c').read_text()
# the tank's hide: the share a volley pays in rounds, booked whole a
# whole at a time - the walker carries the dust itself
assert td_c47.count('double hide_dust;') == 1
# the hide reads inside the hurt, before the fall: each hit leaves it
# standing a fifth of itself, and the dust gathers until a whole
# rounds off - a heal passes through untouched
assert td_c47.count('if(z->special == TD_SPECIAL_TANK && hp_value < z->hp) {') == 1
assert td_c47.count('* (double)td_specials[TD_SPECIAL_TANK].keeps / 100.0;') == 1
assert td_c47.count('const int whole = (int)owed;') == 1
assert td_c47.count('z->hide_dust = owed - (double)whole;') == 1
assert td_c47.count('hp_value = z->hp - whole;') == 1
assert td_c47.index('if(z->special == TD_SPECIAL_TANK && hp_value < z->hp) {') < td_c47.index('td_kill_zombie(z, killer, kill_type);')
# the tank stands with the waves: the plan grows it from its third,
# one more a wave, held at the twenty its keeps cap rides
assert td_c47.count('{"Tank", 69, 10, 3, 0, 0, 0, 0, 0, 3, 1, 0, 20},') == 1
assert td_c47.count('td_special_live[TD_SPECIAL_COUNT] = {1, 1, 1, 1, 1, 0}') == 1  # spitter, tank, healer, leaper and breaker live

print('Tank hide pins passed')


td_c48 = (root / 'src/td_server.c').read_text()
# the healer's own clocks and words, the tuning the source stands: the
# beat, the span a shadow keeps, the reach it reads the hurt in
assert td_c48.count('#define TD_HEAL_BEAT 0.5') == 1
assert td_c48.count('#define TD_HEAL_JOIN 24.0f') == 1
assert td_c48.count('#define TD_HEALER_REACH 20.0f') == 1
# the beds of pale blue, their band under the acid's own ten
assert td_c48.count('#define TD_HEAL_BEDS 30') == 1
assert td_c48.count('#define TD_HEAL_BED_FIRST (TD_ACID_BED_FIRST - TD_HEAL_BEDS)') == 1
assert td_c48.count('#define TD_HEAL_RED 0xA8') == 1
assert td_c48.count('#define TD_HEAL_GREEN 0xC8') == 1
assert td_c48.count('#define TD_HEAL_BLUE 0xFF') == 1
# the healer never leads: the shadow is the walker nearest it inside
# the span, and the follower branch holds it at a heel from then on
assert td_c48.count('static int td_follow_the_near(td_zombie* p) {') == 1
assert td_c48.count('if(!shadow || best > TD_HEAL_JOIN * TD_HEAL_JOIN)') == 1
assert td_c48.count('p->ahead_id = shadow->id;') == 1
assert td_c48.index('static int td_follow_the_near(td_zombie* p) {') < td_c48.index('if(p->special == TD_SPECIAL_HEALER && td_follow_the_near(p)) {')
assert td_c48.count('if(p->special == TD_SPECIAL_HEALER && td_follow_the_near(p)) {') == 1
# alone on the field it sheds the pack it gathered: no walker ever
# walks behind a healer
assert td_c48.count('if(p->special == TD_SPECIAL_HEALER)\n\t\t\ttd_hand_pack_over(p);') == 1
# the work, at the pool's own beat: a bed of pale blue at the feet of
# every walker its reach holds, and the worst hurt among them mended
# by the pace of a second level sentry each beat
assert td_c48.count('static void td_healer_tick(double now) {') == 1
assert td_c48.count('td_healer_tick(td_world_time);') == 1
assert td_c48.index('static void td_healer_tick(double now) {') < td_c48.index('td_healer_tick(td_world_time);')
assert td_c48.count('td_heal_beat_at = now + TD_HEAL_BEAT;') == 1
assert td_c48.count('const int mend = (int)((double)td_turret_damage[1]') == 1
assert td_c48.count('TD_HEAL_BED_FIRST + td_heal_bed_next') == 1
assert td_c48.count('td_heal_bed_next = (td_heal_bed_next + 1) % TD_HEAL_BEDS;') == 1
assert td_c48.count('if(w->special == TD_SPECIAL_HEALER)') == 1
assert td_c48.count('worst->hp < 100 && mend > 0') == 1
# the healer stands with the waves: the plan grows it from its tenth,
# one more each third wave, held at the hundred its cap rides
assert td_c48.count('{"Healer", 67, 8, 10, 0, 0, 0, 0, 0, 10, 3, 0, 100},') == 1
assert td_c48.count('td_special_live[TD_SPECIAL_COUNT] = {1, 1, 1, 1, 1, 0}') == 1

print('Healer mend pins passed')


td_c49 = (root / 'src/td_server.c').read_text()
# the breaker's own words, the tuning the source stands: the charge, the
# pace of the stroke, the band its line begins inside, the flight's
# strips and the shoulder of its lane
assert td_c49.count('#define TD_BREAKER_CHARGE 24.0f') == 1
assert td_c49.count('#define TD_BREAKER_STROKE 1.5') == 1
assert td_c49.count('#define TD_BREAKER_DIG_RANGE 50.0f') == 1
assert td_c49.count('#define TD_BREAKER_FLIGHT_DEPTH 3') == 1
assert td_c49.count('#define TD_BREAKER_LANE_MARGIN 3') == 1
# the line: straight at the core, sprinting while the march is long,
# the facing column cast at the foot, the head and the sky over it
assert td_c49.count('static void td_breaker_tick(td_zombie* p, int cx, int cy, int fz) {') == 1
assert td_c49.count('p->input.sprint = d > TD_BREAKER_CHARGE;') == 1
assert td_c49.count('p->input.jump = 1;   /* no licence to dig: the stair-hop */') == 1
assert td_c49.count('if(now < p->spade_at + TD_BREAKER_STROKE)') == 1
# the stroke: standing at the face, onto rock only, the core holding
# every cell of its column - the flat cut three mates wide and four
# high, or the flight of strips when the core stands over the feet
assert td_c49.count('const int core_above =') == 1
assert td_c49.count('for(int i = 0; i < TD_BREAKER_FLIGHT_DEPTH; ++i)') == 1
assert td_c49.count('td_spade_cell(p, bx, by, bz);') == 2  # the dig walk's flight and the breaker's
assert td_c49.count('for(int z = fz - 3; z <= fz; ++z)') == 1
assert td_c49.count('td_spade_cell(p, bx, by, z);') == 1
assert td_c49.count('TD_H_STAND_HEAD + 2') == 2  # the flight cuts its room the same both ways
assert td_c49.count('td_show_swing(p, TD_BREAKER_STROKE);') == 1
# the siege is the last stretch only: steer hands it over inside the
# band, and out of it the breaker owes the pack's prints nothing
assert td_c49.count('td_breaker_tick(p, cx, cy, fz);') == 1
assert td_c49.index('static void td_breaker_tick(td_zombie* p, int cx, int cy, int fz) {') < td_c49.index('td_breaker_tick(p, cx, cy, fz);')
assert td_c49.count('TD_BREAKER_DIG_RANGE * TD_BREAKER_DIG_RANGE') == 1
assert td_c49.count('p->special == TD_SPECIAL_BREAKER') == 2  # the band in the steer, and the ahead it never reads
# the breaker stands with the waves: the chance kind, sixty a place a
# wave from its eighth
assert td_c49.count('{"Breaker", 68, 7, 8, 60, 0, 0, 0, 0, 0, 0, 0, 100},') == 1
assert td_c49.count('td_special_live[TD_SPECIAL_COUNT] = {1, 1, 1, 1, 1, 0}') == 1

print('Breaker siege pins passed')


# td_c50: the hunt's own field. The walk the hunters press along is the
# same walk the pack walks to the core - flooded from the person the vote
# names, every surface of their column at zero and their four neighbours
# at one, refreshed once a cell and once a second while they hold it,
# staled with every recompute, and stood down with the name. The advice is
# the pack's own weighing read on the hunt field; the straight press is
# what a walker falls back to where the field holds no data, and a hunt
# gone silent hands its hunter to the road until the field reads again.
td_c50_horde_h = (root / 'src/td_horde.h').read_text()
td_c50_horde = (root / 'src/td_horde.c').read_text()
td_c50 = (root / 'src/td_server.c').read_text()
# the tuning the field runs on, and the three reads it lends
assert td_c50_horde_h.count('#define TD_H_HUNT_REFRESH 1.0') == 1
assert td_c50_horde_h.count('void td_horde_hunt_follow(int px, int py, double now);') == 1
assert td_c50_horde_h.count('int td_horde_hunt_step(int x, int y, int* tx, int* ty);') == 1
assert td_c50_horde_h.count('int td_horde_hunt_reach(int x, int y);') == 1
# the field itself: its own array beside the core's, its person's cell, its clock
assert td_c50_horde.count('static int32_t* h_hunt_dist = NULL;') == 1
assert td_c50_horde.count('static int h_hunt_x = -1, h_hunt_y = -1;') == 1
assert td_c50_horde.count('h_hunt_at = -1e9;') == 3  # the static, the stale recompute, the stop
assert td_c50_horde.count('h_hunt_x = -1;') == 2    # the stand-down and the stop
assert td_c50_horde.count('h_hunt_dist = (int32_t*)malloc') == 1
assert td_c50_horde.count('free(h_hunt_dist);') == 1
# the seeding: the person's column at zero, the four neighbours at one
assert td_c50_horde.count('if(seed_x >= 0 && seed_y >= 0) {') == 1
assert td_c50_horde.count('td_horde_surf_count(seed_x, seed_y); ++k)') == 1
assert td_c50_horde.count('int x = seed_x + kDx[k], y = seed_y + kDy[k];') == 1
assert td_c50_horde.count('/* the hunt seeds closed; the core seeds close above */') == 1
# the follow: a flood the moment the person takes a cell, once a second
# while they hold it, the name's absence standing the hunt down
assert td_c50_horde.count('h_flood(h_hunt_dist, -1, -1, 0, NULL, 0, px, py);') == 1
assert td_c50_horde.count('now - h_hunt_at < TD_H_HUNT_REFRESH)') == 1
# the advice: the pack's own weighing on the hunt field, at the person no
# step helps, off the field the straight press, terrain permitting
assert td_c50_horde.count('int td_horde_hunt_step(int x, int y, int* tx, int* ty) {') == 1
assert td_c50_horde.count('h_best_state(h_hunt_dist, x, y)') == 2
assert td_c50_horde.count("return 0; /* at the person's own cell: the hunter's own business */") == 1
assert td_c50_horde.count('int sx = ax >= ay ? (h_hunt_x > x ? 1 : -1) : 0;') == 1
# the reach: the silence -1 the chase probe and the windows read
assert td_c50_horde.count('if(h_hunt_x < 0 || h_hunt_dist == NULL)') == 1
# the defs lend before the server borrows
assert td_c50_horde.index('int td_horde_hunt_step(int x, int y, int* tx, int* ty) {') < \
       td_c50_horde.index('h_flood(h_hunt_dist, -1, -1, 0, NULL, 0, px, py);')
# the world follows the name the vote drew, flood and stand-down alike
assert td_c50.count('td_horde_hunt_follow((int)floorf(hpos[0]),') == 1
assert td_c50.count('td_horde_hunt_follow(-1, -1, now);') == 1
assert td_c50.index('td_hunt_vote();') < td_c50.index('td_horde_hunt_follow((int)floorf(hpos[0]),')
# the press itself: the field steers first, the stand keeps the band,
# the stair either way is hopped where the face reads it
assert td_c50.count('static void td_face_ahead(td_zombie* p, int cx, int cy, int fz,') == 1
assert td_c50.count('static void td_hop_step(td_zombie* p, int cx, int cy, int fz) {') == 1
assert td_c50.count('td_hop_step(p, cx, cy, fz);') == 1
assert td_c50.count('static void td_hunt_tick(td_zombie* p, int cx, int cy, int fz) {') == 1
assert td_c50.count('stepped = td_horde_hunt_step(cx, cy, &hx, &hy);') == 1
assert td_c50.count('band_stand = (float)TD_SPIT_RANGE;') == 1
assert td_c50.count('p->input.mf = p->special == TD_SPECIAL_LEAPER ||') == 1
assert td_c50.count('p->input.sprint = pd > TD_HUNT_SPRINT;') == 1
assert td_c50.count('td_hunt_tick(p, cx, cy, fz);') == 2  # the hunt's minds and the boomer's chase
assert td_c50.index('static void td_hunt_tick(td_zombie* p, int cx, int cy, int fz) {') < \
       td_c50.index('td_hunt_tick(p, cx, cy, fz);')
# the hunt owns its hunter only while the field reads at the feet: a
# silence hands it to the road, and takes it back when the field reads
assert td_c50.count('hunt_blind = hunts_mind &&') == 1
assert td_c50.count('td_horde_hunt_reach(cx, cy) < 0 &&') == 1
assert td_c50.count('the road walks a hunter the hunt stands down or') == 1
assert td_c50.count('if(!hunt_handled) {') == 1
# a hunter's windows score on the hunt while the hunt reads, on the road
# while the hunter walks it blind, and the design's own holds stand
# excused: the spitter's band with its line flying, the leaper mid air
assert td_c50.count('int hunts_on_own = 0;') == 1
assert td_c50.count('hunts_on_own = p->leap_stage != 0;') == 1
assert td_c50.count('if(hunts_on_own)') == 1
assert td_c50.count('hunts_mind && !hunts_on_own && !hunt_blind') == 1
assert td_c50.count('const int hunt_own = td_horde_hunt_reach(cx, cy);') == 1
assert td_c50.count('if(hunt_own >= 0)') == 1
assert td_c50.count('score = hunt_own;') == 1

print('Hunt field pins passed')

# td_c51: the record book. The best wave a map stood, one line a map in
# towerdefense_scores.txt, kept where the client scans the same book
# from - the tower defense folder the settings name, the server's own
# side when the settings say nothing - and read whole again at every
# start of a world: the first word the name, the second the count, a
# doubled name keeping the bigger of its counts, any line that holds
# less skipped. A map owns its line by the name the map menu knows,
# the file sans folder and suffix, every mark a name cannot hold folded
# to an underscore. A wave the run stands past the book is a record the
# moment it rises - the page turns then and there, the fall of an old
# best said once - and the cheat words, /dosh, /clearwave and
# /difficulty, buy their help at the price of the run: the page it
# opened with is stood back as it was, and the word goes out once.
td_c51 = (root / 'src/td_server.c').read_text()
# the shelf and the page's own name
assert '#include "config.h"' in td_c51
assert 'static void td_score_path(char* path, size_t n) {' in td_c51
assert 'snprintf(path, n, "%s/towerdefense_scores.txt",' in td_c51
assert 'snprintf(path, n, "towerdefense_scores.txt");' in td_c51
assert 'static void td_score_name_of(char* out, size_t n) {' in td_c51
assert 'if(dot && (size_t)(dot - own) > from)' in td_c51
assert 'snprintf(out, n, "%s", "TheCourse");' in td_c51
assert "\tout[i] = '_';" in td_c51
# the page's own state
assert '#define TD_SCORE_SLOTS 64' in td_c51
assert '#define TD_SCORE_NAME_MAX 48' in td_c51
assert td_c51.count('td_score_book_n < TD_SCORE_SLOTS') == 3  # the load, the note, the foul
assert 'static char td_score_own[TD_SCORE_NAME_MAX] = "";' in td_c51
assert 'static int td_score_best = -1;' in td_c51
assert 'static int td_score_stand = -1;' in td_c51
# the load: parse plain, cut at '#' and ';', the doubled name keeps the max
assert 'static void td_load_score_book(void) {' in td_c51
assert "if(*mark == '#' || *mark == ';')" in td_c51
assert 'td_score_name_of(td_score_own, sizeof(td_score_own));' in td_c51
assert 'if(wave > td_score_book_wave[k])' in td_c51
assert 'td_score_stand = td_score_best;' in td_c51
assert 'the record book holds wave %d on %s' in td_c51
# the save: the book written whole, header and lines
assert 'static void td_save_score_book(void) {' in td_c51
assert 'out = fopen(path, "wb");' in td_c51
assert 'fputs("# The tower defense record book: one line a map, its\\n", out);' in td_c51
assert 'fputs("# best wave, kept beside the server, the same place as\\n", out);' in td_c51
assert 'fputs("# the tuning file. A line here the game does not say may\\n", out);' in td_c51
assert 'fputs("# live here as well.\\n", out);' in td_c51
assert 'fprintf(out, "%s %d\\n", td_score_book_name[k], td_score_book_wave[k]);' in td_c51
assert 'the record book cannot be written' in td_c51
# the note: a record the moment it rises, the old best's fall said once
assert 'static void td_note_score_wave(int wave) {' in td_c51
assert 'if(wave <= 0 || wave <= td_score_best)' in td_c51
assert 'Wave %d: the record falls.' in td_c51
assert td_c51.count('td_save_score_book();') == 3  # the note, the foul's two ways out
# the foul: the page stood back, the blank taken back, the word out once
assert 'static void td_foul_score(void) {' in td_c51
assert 'if(td_score_best > td_score_stand)' in td_c51
assert 'td_score_book_wave[k] = td_score_stand;' in td_c51
assert 'td_score_book_n = last;' in td_c51
assert 'The book turns its back on this run.' in td_c51
# the defs lend before the server borrows
assert td_c51.index('static void td_load_score_book(void) {') < td_c51.index('td_load_score_book();')
assert td_c51.index('static void td_note_score_wave(int wave) {') < td_c51.index('td_note_score_wave(td_horde_wave());')
assert td_c51.index('static void td_foul_score(void) {') < td_c51.index('td_foul_score();')
# the book opens with the world and says its page when one holds a best
assert td_c51.index('td_load_score_book();') < td_c51.index('The record book holds wave %d on this map.')
# the note lands after the wave's own word, at every wave the run stands
assert td_c51.index('"Wave %d: %d zombies coming"') < td_c51.index('td_note_score_wave(td_horde_wave());')
# the cheat words foul the run: the dosh after its grant, the difficulty
# after its word, the clearwave before its sweep, both dispatches
assert td_c51.count('td_foul_score();') == 4
assert td_c51.count('td_foul_score();\n\t\t\t\ttd_clear_wave_host();') == 2
assert td_c51.index('td_foul_score();') < td_c51.index('td_clear_wave_host();')

print('Score book pins passed')

# td_c52: the weapon ladders. A rung of the store is looks AND numbers:
# every class fights with the row its rung owns - the source's own
# table (WeaponTiers.h kGuns), one row a rung, rung 0 the classic, the
# rungs 1-4 the store's - so the damage a round pays, the cadence the
# server holds, the magazine, the reserve, the reload's own clock (a
# shell a step for the shotgun) and the spade's reach and bite are the
# rung's own, never the stock's. The recoil is the client's own kick,
# the share of the stock gun's the rung's row carries.
td_c52 = (root / 'src/td_server.c').read_text()
# the ladders themselves, row for row
assert 'static const td_gun_spec td_guns[3][5] = {' in td_c52
assert '{0.5F, 5, 25, 2.5F, 0, {39, 80, 26, 26}, 1.0F},' in td_c52  # the M14: the free dress
assert '{0.3125F, 12, 60, 2.5F, 0, {98, 200, 66, 66}, 1.0F},' in td_c52  # the SV99: full auto
assert '{0.11F, 18, 72, 2.5F, 0, {17, 45, 11, 11}, 0.5F},' in td_c52  # the MP5K: half the kick
assert '{0.1F, 24, 96, 2.5F, 0, {29, 75, 18, 18}, 2.0F},' in td_c52  # the AK-47: double
assert '{0.0611F, 240, 480, 2.5F, 0, {41, 105, 25, 25}, 2.0F},' in td_c52  # the M134
assert '{1.0F, 12, 96, 0.5F, 1, {54, 74, 32, 32}, 1.0F},' in td_c52  # the Remington
assert td_c52.count('{1.0F, 12, 96, 0.5F, 1, {54, 74, 32, 32}, 1.0F},') == 2  # the pad keeps the table square
assert 'static const td_spade_spec td_spades[4] = {' in td_c52
assert '{1.5F, 200, 2.0F},' in td_c52  # the Lightsaber: the doubled bite
# the rung a dress climbs its class to: the word's own suffix, the tier the source's catalogue carries
assert 'static int td_store_skin_tier(int index) {' in td_c52
assert 'memcmp(lvl, "_lvl", 4) != 0' in td_c52
# the class wears the highest rung its dresses own, the floor the first
assert 'static int td_store_tier(const unsigned char* owned, int gun) {' in td_c52
assert 'int best = 1;' in td_c52
assert "it->effect != TD_STORE_WEAPON_SKIN || (int)it->arg != gun" in td_c52
assert 'static int td_gun_tier(void) {' in td_c52
assert 'static int td_seat_gun_tier(int seat) {' in td_c52
assert 'static int td_spade_tier(void) {' in td_c52
# the damage, the headshot's own mark and the ball's hide read the rung
assert ('const td_gun_spec* gun =\n'
        '\t\t&td_guns[td_player.weapon % 3][td_gun_tier()];') in td_c52
assert td_c52.count('td_guns[td_player.weapon % 3][td_gun_tier()].damage') == 1  # the ball alone - the walkers ride the client's own Hit word now
assert ('dmg = td_guns[td_seat_weapon[seat] % 3]\n'
        '\t       [td_seat_gun_tier(seat)].damage[0]\n'
        '\t      + td_seat_gun_damage_bonus[seat][td_seat_weapon[seat] % 3];') in td_c52
# the cadence the server holds is the rung's
assert td_c52.count('[td_gun_tier()];') >= 3  # the bands, the restock and the clock
# the spade's swing rides the client's own word too: the reach and
# the bite of the row the attacker's own rung carries
assert '&td_spades[td_spade_tier()];' in td_c52
assert 'reach = 3.0F * spade->range;' in td_c52
assert 'dmg = spade->melee_damage;' in td_c52
assert 'td_hurt_zombie(z, td_zombie_hp(z) - dmg, kill_type, seat);' in td_c52
# the reload's answer waits out the rung's own clock, a shell a step
assert 'gun->slow' in td_c52
assert 'gun->reload_time * (spent > 0 ? spent : 0)' in td_c52
# a rung bought mid-fight hands the held gun its new magazine at once
assert ('if(seat) {\n'
        '\t\t\tif(td_seat_gun_tier(seat) != rung_before)\n'
        '\t\t\t\ttd_restock_seat(seat);\n'
        '\t\t} else if(td_gun_tier() != rung_before) {\n'
        '\t\t\ttd_restock_player();\n'
        '\t\t}') in td_c52
# the defs lend before the server borrows
assert td_c52.index('static int td_gun_tier(void) {') < td_c52.index('td_gun_tier()];')
assert td_c52.index('static int td_seat_gun_tier(int seat) {') < td_c52.index('[td_seat_gun_tier(seat)].damage[0]')
assert td_c52.index('static int td_store_skin_tier(int index) {') < td_c52.index('static int td_store_tier(')
# the client: the cadence and the kick climb the same ladder
td_c52_w = (root / 'src/weapon.c').read_text()
assert 'static const float weapon_tier_delay[3][4] = {' in td_c52_w
assert '{0.5F, 0.4545F, 0.3571F, 0.3125F},' in td_c52_w
assert '{0.11F, 0.1F, 0.0917F, 0.0611F},' in td_c52_w
assert 'static const float weapon_tier_recoil[3][4] = {' in td_c52_w
assert '{0.5F, 2.0F, 1.0F, 2.0F},' in td_c52_w
assert '*vert_recoil = 0.0125 * share;' in td_c52_w
# the shotgun's hand fills the rung's own magazine, not the stock's six
assert ('if(local_player_ammo\n'
        '\t\t\t\t   < weapon_ammo(players[local_player_id].weapon)) {') in td_c52_w
assert 'if(local_player_ammo < 6)' not in td_c52_w

print('Weapon ladders pins passed')

# td_c53: the core's own mender, the rocket's own nose and the
# dresser's own fitter. Standing at the core's ground holds a hand on
# it: the hand gives the whole of what a restock holds - health,
# grenades (the rocket's wider pouch the way the range reads it),
# blocks and the gun's reserve, once a breath apart, never over a
# reload in flight; the seats stand apart, their hand the host's. The
# rocket's kv6 stands backwards: the hand turns it about its own up
# before it draws, and the matrix back again, so the flash and the
# casings keep their own places. The dress models wear a fitter read
# warm from TowerDefense/kv6/WeaponMods/scale.txt - a bare number fits
# every dress, "<folder> number" fits that dress alone - polled once
# a second, re-read without a rebuild or a restart.
td_c53 = (root / 'src/td_server.c').read_text()
# the core's own mender
assert '#define TD_CORE_MEND_GAP 1.5' in td_c53
assert 'static double td_core_mend_last = -2.0;' in td_c53
assert 'static void td_core_mend_tick(void) {' in td_c53
assert 'const int rpg = td_store_find("rpg", 3);' in td_c53
assert 'const int allowance = rpg >= 0 && td_store_level[rpg] >= 1 ? 5 : 3;' in td_c53
assert 'if(!td_horde_running() || !td_player.spawned || !td_player.alive)' in td_c53
assert 'if(td_reload_reply_at >= 0.0)' in td_c53
assert 'td_horde_near_core(cx, cy, 3) || fz <= td_core_ground_z - 3 ||' in td_c53
assert 'fz > td_core_ground_z + 1)' in td_c53
assert td_c53.count('td_set_player_hp(100 + td_max_hp_bonus,') == 2  # the card and the mend
assert 'if(td_player_grenades < allowance)' in td_c53
assert 'if(td_player_grenades < allowance)\n\t\ttd_player_grenades = allowance;' in td_c53
assert 'td_world_time - td_core_mend_last < TD_CORE_MEND_GAP' in td_c53
assert td_c53.count('td_core_mend_last = -2.0;') == 2  # the stand and the world's reset
assert td_c53.count('td_restock_player();') == 5  # the store's words, the reload and the mend
# the defs lend before the server borrows; the mend ticks with the world
assert td_c53.index('static void td_core_mend_tick(void) {') < td_c53.index('td_core_mend_tick();')
# the rocket's own nose: turned about its up before it draws, back again after
td_c53_p = (root / 'src/player.c').read_text()
assert td_c53_p.count('matrix_rotate(matrix_model, 180.0F, 0.0F, 1.0F, 0.0F);') == 2
assert td_c53_p.index('matrix_rotate(matrix_model, 180.0F') < td_c53_p.index('kv6_render(dress, p->team);')
assert 'kv6_render(&model_grenade, p->team);' in td_c53_p  # the stock grenade keeps its own place
# the dresser's own fitter, read warm while the game draws
td_c53_s = (root / 'src/smoke_ext_store.c').read_text()
assert 'TowerDefense/kv6/WeaponMods/scale.txt' in td_c53_s
assert 'static float dress_scale(int dress) {' in td_c53_s
assert 'dress_scale_one[dress] > 0.0F' in td_c53_s
assert 'return dress_scale_all;' not in td_c53_s  # the default fits are worn under the fitter's own word
assert 'return dress_scale_all * dress_scale_defaults[dress];' in td_c53_s
# the fits the code itself hands the dresses, one a dress
assert 'static const float dress_scale_defaults[' in td_c53_s
assert '5.0F,    /* RifleLvl3 */' in td_c53_s
assert '1.15F,   /* RifleLvl2 */' in td_c53_s
assert '0.51F,   /* SMGLvl3 */' in td_c53_s
assert '0.3F,    /* ShotgunLvl2 */' in td_c53_s
assert '1.2F,    /* ShotgunLvl3 */' in td_c53_s
assert '1.2F,    /* GrenadeRPG */' in td_c53_s
# the fitter says its word in the console, so a size the eye does not see is read
assert 'log_info("Mode store: %s dress wears %.2f",' in td_c53_s
assert 'static void dress_reload(int dress) {' in td_c53_s
assert 'dress_stock(store_dresses[dress].gun)->scale * fit' in td_c53_s
assert 'const float fit = dress_scale(dress);' in td_c53_s
assert 'static void dress_scale_poll(void) {' in td_c53_s
assert 'time(NULL)' in td_c53_s
assert td_c53_s.count('unsigned char* bytes;') == 2  # the catalogue's read and the fitter's, the loader's own unsigned hand
# the fitter reads the whole file, not a page: a header of comments eats
# half a kilobyte before a dress line stands (a 594-byte file wore only
# its first 511 bytes)
assert 'static char dress_scale_text[4096];' in td_c53_s
assert 'char text[4096];' in td_c53_s
assert 'text[512]' not in td_c53_s
# a bare number fits every dress, but only a number it could actually
# read and that is a real, positive size: a number it cannot read leaves
# the fit it had
assert 'if(sscanf(q, "%f", &read) == 1 && isfinite(read) && read > 0.0F)' in td_c53_s
assert 'float all = dress_scale_all;' in td_c53_s
assert 'strcmp(store_dresses[k].folder, word) == 0' in td_c53_s
assert 'if(dress_tried[k])\n            dress_reload(k);' in td_c53_s
assert 'dress_scale_poll();' in td_c53_s
assert ('if(!dress_tried[best]) {\n'
        '        dress_tried[best] = true;\n'
        '        dress_reload(best);') in td_c53_s
# the fitter reads before the dresses stand, and after the store says its word
assert td_c53_s.index('static void dress_scale_poll(void) {') < td_c53_s.index('dress_scale_poll();')
assert td_c53_s.index('dress_scale_poll();') < td_c53_s.index('int best = -1;')

print('Core mend pins passed')

# td_c54: the class swap heard, the returner's field whole. The gun
# menu's word is taken the reference's own way: the hand falls on the
# class change's own coin and rises again wearing the gun it asked,
# the seats told the same way by the wire's own KillAction. A client
# back at the table is owed the field it left: the store's
# already-sent word is worth nothing to a hand that arrives empty, so
# the sent word is struck at the connect; the walkers standing and
# the balls rolling are said again at the claim, so the returner's
# field holds its horde whole and not a screen of ghosts.
td_c54 = (root / 'src/td_server.c').read_text()
# the class swap, the reference's own answer
assert '#define TD_KILL_CLASS_CHANGE 6' in td_c54
assert 'case PACKET_CHANGEWEAPON_ID:' in td_c54
assert 'if(len < 1 + 2)' in td_c54
assert 'if(asked > 2)' in td_c54
assert 'td_player.weapon = asked;' in td_c54
assert 'td_kill_player(-1, TD_KILL_CLASS_CHANGE);' in td_c54
assert 'kill[3] = TD_KILL_CLASS_CHANGE;' in td_c54
# a word the hand already holds changes nothing
assert 'td_player.weapon == asked' in td_c54
assert 'td_seat_weapon[seat] == asked' in td_c54
assert 'td_seat_weapon[seat] = asked;' in td_c54
# the swap stands before the seat swap, its neighbour on the wire
assert td_c54.index('case PACKET_CHANGEWEAPON_ID:') < td_c54.index('case PACKET_CHANGETEAM_ID:')
# the returner's field: the horde said again, whole, at the claim
assert 'static void td_zombie_full_send_seat(int seat, int outfits) {' in td_c54
assert td_c54.count('td_zombie_full_send_seat(') == 3  # the def, the host's claim and a seat's
assert 'td_zombie_full_send_seat(0, td_ext_outfit);' in td_c54
assert 'td_zombie_full_send_seat(seat, td_seat_ext_outfit[seat]);' in td_c54
assert 'td_boss_full_send_seat(0);' in td_c54  # the host's claim owes its balls too
# the walkers said again wear the same words the risers do
assert td_c54.index('static void td_zombie_full_send_seat(') < td_c54.index('static void td_spawn_zombie(')
assert td_c54.count('tool[2] = TD_TOOL_SPADE;') == 2  # the riser and the returner
# the store's already-sent word struck at the connect, the whole owed again
assert 'td_store_seat_sent_any[0] = 0;' in td_c54
assert 'td_store_seat_resend[0] = 0.0;' in td_c54
assert 'memset(td_store_seat_sent_level[0], 0,' in td_c54
assert td_c54.index('td_store_seat_sent_any[0] = 0;') > td_c54.index('td_core_last_sent = 0;')

print('Class swap and return pins passed')

# td_c55: the refill's own word, the mend's own silence. The magazine's
# answer alone never filled a hand: the reference's refill word (Restock)
# rides beside it and resets the client's own count of grenades and
# blocks, its health and its magazine whole, the switch's own sound the
# sign. The mend heals in a fall's own silence, not the gun's bell - a
# full chest rang hurt on every breath at the core. The purse's word
# carries the hand's grenade count and the hand's count only grows to
# it, never shrinks: the server's pouch is the truth of it, the rocket's
# wider pouch among it; the blocks stand apart, the server never books a
# block spent, its word always says fifty.
td_c55 = (root / 'src/td_server.c').read_text()
assert 'restock[0] = PACKET_RESTOCK_ID;' in td_c55
assert 'restock[1] = 0;' in td_c55
assert td_c55.index('td_send_raw_unreliable(buf, sizeof(buf));') < td_c55.index('restock[0] = PACKET_RESTOCK_ID;')
assert td_c55.count('td_restock_player();') == 5  # the store's words, the reload and the mend, as before
# the mend: the refill said first, the health after so a card's bonus stands; a fall's silence, never the gun's bell
assert td_c55.count('td_set_player_hp(100 + td_max_hp_bonus, TD_KILL_FALL,') == 2  # the card and the mend
assert td_c55.count('td_set_player_hp(100 + td_max_hp_bonus, TD_KILL_WEAPON') == 0
assert td_c55.index('td_restock_player();') < td_c55.index('td_set_player_hp(100 + td_max_hp_bonus, TD_KILL_FALL,')
# the client's own pouch, grown to the wire's word, never shrunk by it
td_c55_s = (root / 'src/smoke_ext.c').read_text()
assert '#include "player.h"' in td_c55_s
assert 'if(fresh.grenades > local_player_grenades)' in td_c55_s
assert 'local_player_grenades = fresh.grenades;' in td_c55_s
assert 'fresh.blocks > local_player_blocks' not in td_c55_s  # the blocks stand apart
assert td_c55_s.index('if(fresh.grenades > local_player_grenades)') < td_c55_s.index('store = fresh;')

print('Refill word pins passed')

# td_c56: the coop page stood down for the beta. The friend code field
# and the Join beside it wear the border's own grey and answer nothing -
# the textbox and the button both NOINTERACT, the join road untaken - and
# the page says the truth where the games would stand: beta version,
# online co-op not yet supported.
hud_c20 = (root / 'src/hud.c').read_text()
assert 'Beta version - online co-op not yet supported' in hud_c20
assert 'No public games right now' not in hud_c20
assert 'hud_textbox(ctx, towerdefense_friend_code, sizeof(towerdefense_friend_code), MU_OPT_NOINTERACT)' in hud_c20
assert 'mu_button_ex(ctx, "Join", 0, MU_OPT_NOINTERACT);' in hud_c20
assert 'if(mu_button_ex(ctx, "Join", 0, 0)) {' not in hud_c20
assert 'towerdefense_join_host = true;' not in hud_c20  # the road stands, untaken by the button
# the field and the button wear the border's grey, the base beside them
assert 'ctx->style->colors[MU_COLOR_BASE] = ctx->style->colors[MU_COLOR_BORDER];' in hud_c20
assert 'ctx->style->colors[MU_COLOR_BUTTON] = ctx->style->colors[MU_COLOR_BORDER];' in hud_c20

print('Beta coop page pins passed')

# td_c56: the numbers the wire pays and the xray it stands the walkers
# in. The client's estimate climbs the store's own ladder - the same
# rows the server's table keeps (WeaponTiers.h), the stock rows
# standing in for a world the store never stood in; sub 9 hands the
# shooter's own number to the damage numbers under the ball's 0x100
# key; and the silhouettes ride two roads - the teamplay ESP marks the
# server flares each special and each boomer beat under, and the
# boss's own black second pass behind the terrain, behind the
# boss_xray setting.
weapon_c56 = (root / 'src/weapon.c').read_text()
assert 'static const int weapon_tier_damage[3][4][4] = {' in weapon_c56
assert '{39, 80, 26, 26}, {59, 120, 40, 40}, {78, 160, 53, 53}, {98, 200, 66, 66}},' in weapon_c56
assert '{17, 45, 11, 11}, {29, 75, 18, 18}, {35, 90, 22, 22}, {41, 105, 25, 25}},' in weapon_c56
assert '{22, 30, 13, 13}, {32, 44, 19, 19}, {54, 74, 32, 32}, {54, 74, 32, 32}},' in weapon_c56
assert 'const int rung = smoke_ext_store_tier(gun);' in weapon_c56
assert 'rung >= 1 && rung <= 4 && gun >= 0 && gun <= 2' in weapon_c56
assert 'return weapon_tier_damage[gun][rung - 1][1];' in weapon_c56
assert 'return weapon_tier_damage[gun][rung - 1][3];' in weapon_c56
assert weapon_c56.index('static const int weapon_tier_damage') < weapon_c56.index('int weapon_get_damage(')

smoke_c56 = (root / 'src/smoke_ext.c').read_text()
assert '#include "damagenumbers.h"' in smoke_c56
assert 'const int damage = (int)read_u16le(body + 1);' in smoke_c56
assert 'const float x = (float)read_s16le(body + 3) / 8.0f;' in smoke_c56
assert 'const float z = (float)body[7] / 4.0f;' in smoke_c56
assert 'damagenumbers_add(0x100 + (int)id, damage, x, y, z);' in smoke_c56
assert 'if(len != 8)' in smoke_c56
smoke_h56 = (root / 'src/smoke_ext.h').read_text()
assert "9 (BossDamage) hands the shooter's own number to the" in smoke_h56

boss_c56 = (root / 'src/smoke_ext_boss.c').read_text()
assert '#include "config.h"' in boss_c56
assert 'for(int pass = 0; pass < (settings.boss_xray ? 2 : 1); ++pass) {' in boss_c56
assert 'static void boss_xray_begin(void) {' in boss_c56
assert 'static void boss_xray_end(void) {' in boss_c56
assert 'glBlendFunc(GL_ZERO, GL_ZERO);' in boss_c56
assert 'glDepthFunc(GL_GREATER);' in boss_c56
assert 'glDepthMask(GL_FALSE);' in boss_c56
assert 'glIsEnabled(GL_BLEND)' in boss_c56
assert boss_c56.index('static void boss_xray_begin') < boss_c56.index('boss_xray_begin();')

config_h56 = (root / 'src/config.h').read_text()
assert 'int boss_xray;' in config_h56
config_c56 = (root / 'src/config.c').read_text()
assert 'config_seti("client", "boss_xray"' in config_c56
assert 'IMPORT_SETTING(settings.boss_xray, boss_xray, atoi(value) ? 1 : 0);' in config_c56
main_c56 = (root / 'src/main.c').read_text()
assert 'settings.boss_xray = 1;' in main_c56

td_c56 = (root / 'src/td_server.c').read_text()
# the flare each brute walks under, the source's own six colours
assert 'static unsigned td_special_flare(int special) {' in td_c56
assert 'case TD_SPECIAL_SPITTER: return 0x20FF60u;' in td_c56
assert 'case TD_SPECIAL_TANK: return 0x3080FFu;' in td_c56
assert 'case TD_SPECIAL_HEALER: return 0xA040FFu;' in td_c56
assert 'case TD_SPECIAL_LEAPER: return 0xFF3030u;' in td_c56
assert 'case TD_SPECIAL_BREAKER: return 0xFFD020u;' in td_c56
assert 'case TD_SPECIAL_BOOMER: return 0xE06000u;' in td_c56
# the ESP mark: teamplay's second sub, an endless outline in the world
assert 'static void td_send_mark_seat(int seat, int id, unsigned rgb,' in td_c56
assert 'buf[pos++] = TD_PACKET_TEAMPLAY_ID;' in td_c56
assert 'buf[pos++] = 2; /* ESP Mark */' in td_c56
assert 'td_put_f32le(buf + pos, (float)INFINITY);' in td_c56
assert 'buf[pos++] = 1; /* the body\'s outline, in the world */' in td_c56
assert 'buf[pos++] = flags;' in td_c56
assert 'static void td_send_mark(int id, unsigned rgb, unsigned char flags) {' in td_c56
assert td_c56.count('if(!td_seat_ext_teamplay_of(k) || !td_seats[k])') == 3  # the mark, the wearers' own two words
# the marks the table owes: at the spawn, at the join, and each beat the
# boomer's shade changes under
assert 'td_send_mark(z->id, td_special_flare(z->special), 1);' in td_c56
assert td_c56.count('td_send_mark_seat(seat, z->id,') == 1
assert '&& td_seat_ext_teamplay_of(seat))' in td_c56
assert '(shade_r << 16) | (shade_g << 8) | shade_b' in td_c56
assert '1u | 4u);' in td_c56
# the defs lend before the server borrows
assert td_c56.index('static unsigned td_special_flare(int special);') < td_c56.index('td_special_flare(z->special)')
assert td_c56.index('static void td_send_mark(int id, unsigned rgb, unsigned char flags);') < td_c56.index('td_send_mark(z->id,')

print('Rung numbers and xray pins passed')

# td_c57: the walkers take the client's own Hit word. The reference's
# truth: the hurt lands where the shooter's screen says it lands, the
# walker and the band on the wire, the number the band's table owes.
td_c57 = (root / 'src/td_server.c').read_text()
# the word itself, once, read by the host's and the seats' own hands
assert td_c57.count('static void td_hit_word(int seat, const unsigned char* data, size_t len) {') == 1
assert td_c57.count('case PACKET_HIT_ID:') == 2
assert td_c57.count('td_hit_word(0, data, len);') == 1
assert td_c57.count('td_hit_word(seat, data, len);') == 1
# the defs lend before the server borrows - the CI lesson, kept
assert td_c57.index('static void td_hit_word(') < td_c57.index('case PACKET_HIT_ID:')
for _ref in ('static td_zombie* td_zombie_by_id', 'static int td_seat_gun_tier',
             'static int td_spade_tier', 'static void td_hurt_zombie',
             'static int td_store_tier'):
    assert td_c57.index(_ref) < td_c57.index('static void td_hit_word('), _ref
# the band's number reads the rung's own table, the paid band on top:
# the guest's own paid band is the guest's own
assert 'dmg = gun->damage[value]' in td_c57
assert '(seat ? td_seat_gun_damage_bonus[seat][td_seat_weapon[seat] % 3]' in td_c57
assert ': td_gun_damage_bonus[td_player.weapon % 3]);' in td_c57
assert 'value == HITTYPE_HEAD ? TD_KILL_HEADSHOT' in td_c57
assert 'if(value > HITTYPE_SPADE)' in td_c57
assert 'z = td_zombie_by_id(data[1]);' in td_c57
assert 'td_hurt_zombie(z, td_zombie_hp(z) - dmg, kill_type, seat);' in td_c57
# the swing reads the row the attacker's own rung carries, host and seat
assert 'if(tool != TD_TOOL_SPADE && tool != TD_TOOL_WEAPON)' in td_c57
assert '&td_spades[td_store_tier(td_seat_store_level[seat], 3)]' in td_c57
assert 'if(dx * dx + dy * dy + dz * dz > reach * reach)' in td_c57
assert 'dmg = spade->melee_damage;' in td_c57
# the server's own cast is gone: no second ray beside the client's word
assert 'td_ray_bands' not in td_c57
assert 'td_fire_round' not in td_c57
assert 'td_spade_swing' not in td_c57
# the ball keeps its own read, on the gun's own clock, host and seats
assert td_c57.count('td_boss_shot_host();') == 1
assert td_c57.count('td_boss_shot_seat(seat);') == 1
# the fire tick keeps no zombie cast between the clock and the ball
_fire = td_c57[td_c57.index("the ball's own read, on the gun's own clock"):
              td_c57.index('td_boss_shot_host();')]
assert 'td_hurt_zombie' not in _fire

print('Walker hit word pins passed')

td_c58 = (root / 'src/td_server.c').read_text()
# the rocket's own numbers, read straight off the wire's contract
assert td_c58.count('#define TD_NADE_ROCKET_SPEED 60.0f') == 1
assert td_c58.count('#define TD_NADE_ROCKET_GRAVITY 0.138f') == 1
assert td_c58.count('#define TD_NADE_ROCKET_RANGE 300.0f') == 1
assert td_c58.count('#define TD_NADE_ROCKET_SCALE 1.5f') == 1
assert td_c58.count('#define TD_NADE_ROCKET_REACH 0.5f') == 1
# the slot keeps the round's own name
assert td_c58.count('\tint rocket;') == 1
# the flight read whole at the release, before the booking that owes it
assert td_c58.count('static void td_nade_rocket_impact(') == 1
assert td_c58.index('static void td_nade_rocket_impact(') \
    < td_c58.index('static void td_nade_book(')
assert td_c58.count('td_nade_rocket_impact(pos, dir, at_pos, &at_t);') == 1
# the dress must be bought before the word is honoured, host and seat
assert td_c58.count('if(td_store_level[rpg] < 1 || td_player_grenades <= 0)') == 1
assert td_c58.count('|| td_seat_store_level[seat][rpg] < 1)') == 1
assert td_c58.count('td_thrown_nades[slot].rocket = 1;') == 1
# the grenade's own booking clears the round's name
assert td_c58.count('td_thrown_nades[best].rocket = 0;') == 1
# the silent refusal of the fuse below zero is gone: the word is spoken
assert 'no dress the store sells speaks it here' not in td_c58
# the blast learned the rocket's narrower word; the boss keeps its own
assert td_c58.count('static float td_blast_at(') == 1
assert td_c58.count('return td_blast_at(blast, who, scale, 1.0f);') == 1
assert td_c58.index('static float td_blast_at(') \
    < td_c58.index('static float td_boss_blast(')
assert td_c58.count('td_blast_at(pos, who, scale, reach_scale)') == 3
assert td_c58.count('td_blast_at(pos, b->pos, scale, reach_scale)') == 1
assert td_c58.count('const float scale = g->rocket ? TD_NADE_ROCKET_SCALE : 1.0f;') == 1
assert td_c58.count('const float reach_scale = g->rocket ? TD_NADE_ROCKET_REACH : 1.0f;') == 1
# the pocket: the grenade's own cube grown into a rounded one
assert td_c58.count('const float crater = scale * sqrtf(3.0f);') == 1
assert td_c58.count('const int span = (int)crater;') == 1
assert td_c58.count('for(dx = -span; dx <= span; ++dx)') == 1
assert td_c58.count('> crater * crater)') == 1

hud_c58 = (root / 'src/hud.c').read_text()
assert hud_c58.count('smoke_ext_store_tier(4) >= 1') == 1
assert hud_c58.count('g.fuse_length = -1.0F;') == 1

main_c58 = (root / 'src/main.c').read_text()
assert main_c58.count('smoke_ext_store_tier(4) >= 1') == 1
assert main_c58.count('g.fuse_length = -1.0F;') == 1
assert main_c58.count('#include "smoke_ext_store.h"') == 1

net_c58 = (root / 'src/network.c').read_text()
# the validation no longer refuses the rocket's own word
assert 'p->fuse_length < 0.0F ||' not in net_c58
assert net_c58.count('if(p->fuse_length < 0.0F && !grenade.acid) {') == 1
assert net_c58.count('grenade.fuse_length = GRENADE_ROCKET_RANGE / GRENADE_ROCKET_SPEED;') == 1

grenade_h58 = (root / 'src/grenade.h').read_text()
assert grenade_h58.count('unsigned char rocket;') == 1
assert grenade_h58.count('#define GRENADE_ROCKET_SPEED 60.0F') == 1
assert grenade_h58.count('#define GRENADE_ROCKET_GRAVITY 0.138F') == 1
assert grenade_h58.count('#define GRENADE_ROCKET_RANGE 300.0F') == 1

grenade_c58 = (root / 'src/grenade.c').read_text()
assert grenade_c58.count('static int grenade_rocket_move(') == 1
assert grenade_c58.count('static int grenade_rocket_ball_met(') == 1
assert grenade_c58.index('static int grenade_rocket_ball_met(') \
    < grenade_c58.index('static int grenade_move(')
assert grenade_c58.count('if(g->rocket)\n\t\treturn grenade_rocket_move(g, dt);') == 1
assert grenade_c58.count('burst = grenade_rocket_move(g, dt) != 0;') == 1
# the wake speaks white now, a wisp quick to thin (td_c60 tells the rest)
assert grenade_c58.count('particle_create_wisp(0xFFFFFF, g->pos.x, g->pos.y,') == 1
assert grenade_c58.count('if(!g->rocket') == 1
assert grenade_c58.count('GrenadeRPG/Rocket.kv6') == 1
assert grenade_c58.count('if(g->rocket && grenade_rocket_model.voxels)') == 1

print('Rocket round pins passed')

# td_c59: the tower spends no block. The server never books a block spent
# and the wire keeps saying fifty, so the client's own prediction was the
# only count that ever fell: it stands down in the tower - the store's word
# heard once - and the fifty stands the whole defence, in the hand and on
# the wire the same.
player_c59 = (root / 'src/player.c').read_text()
# the store's own word is spoken in smoke_ext.h, not the store's own
# head - the build refused the gate until the file was let in
assert player_c59.count('#include "smoke_ext.h"') == 1
assert player_c59.count('if(!smoke_ext_store() && local_player_blocks)') == 1
assert player_c59.count('local_player_blocks--;') == 1
assert 'the tower spends no block' in player_c59
# the destroy's own give-back stays, capped at the fifty as it always was
assert player_c59.count('local_player_blocks = min(local_player_blocks + 1, 50);') == 1
# the gate stands in the build's own send, after the word it predicts
assert player_c59.index('network_send(PACKET_BLOCKACTION_ID, &blk, sizeof(blk));') \
    < player_c59.index('if(!smoke_ext_store() && local_player_blocks)')

print('Standing fifty pins passed')

# td_c60: the round's own polish. The model rides its road at a quarter
# of the parts' scale, its nose turned to the way it flies - the stand
# of the tracers plus a half turn for the community model's -Z warhead
# (the kv6 loader trades the file's y for the render's z) - and the
# wake it leaves is white, thrice as thick, thinned in eight tenths,
# while the landing speaks one orange bloom where the grenade threw
# its whole debris show. The engine's own colours read blue-first,
# so the fire's red rides the low byte: the orange is 0x0080FF.
grenade_c60 = (root / 'src/grenade.c').read_text()
# the scale: a quarter of the parts' own word
assert grenade_c60.count('0.025F);') == 1
# the nose: the round's own face turned to the road it flies - the
# loader trades the kv6's y for the render's z, so the nose xrs
# reads on its own -Y rides -Z here; the tracer's stand alone flew
# the tail ahead, the half turn puts the nose first instead
assert grenade_c60.count('matrix_pointAt(matrix_model, ox, oy, oz);') == 1
assert grenade_c60.count('matrix_rotate(matrix_model, 90.0F, 0.0F, 1.0F, 0.0F);') == 1
assert grenade_c60.count('matrix_rotate(matrix_model, 180.0F, 0.0F, 1.0F, 0.0F);') == 1
assert grenade_c60.index('matrix_pointAt(matrix_model, ox, oy, oz);') \
    < grenade_c60.index('matrix_rotate(matrix_model, 90.0F, 0.0F, 1.0F, 0.0F);') \
    < grenade_c60.index('matrix_rotate(matrix_model, 180.0F, 0.0F, 1.0F, 0.0F);') \
    < grenade_c60.index('matrix_upload();')
# the landing: one orange bloom, the debris show left to the grenade -
# the tesselator reads its bytes blue-first, so the fire's red rides
# the low byte and the orange is 0x0080FF, not the web's own 0xFF8000
assert grenade_c60.count('particle_create_smoke(0x0080FF, g->pos.x, g->pos.y + 0.5F,') == 1
assert grenade_c60.count('particle_create_smoke(0xFF8000, g->pos.x, g->pos.y + 0.5F,') == 0
# the wake: three seeds a tick on the same radius, thrice the road's
# own scarf, thinned as fast as it always was
assert grenade_c60.count('g->pos.z, 0.5F, 3);') == 1
assert grenade_c60.count('particle_create_smoke(0x505050, g->pos.x, g->pos.y,') == 0
assert grenade_c60.count('if(g->rocket && grenade_rocket_model.voxels)') == 1
assert grenade_c60.count('if(!g->rocket') == 1

particle_c60 = (root / 'src/particle.c').read_text()
assert particle_c60.count('void particle_create_wisp(') == 1
assert particle_c60.count('.type = 249,') == 1
assert particle_c60.count('(p->type == 249) ? 0.8F') == 2
assert particle_c60.count('p->type == 250 || p->type == 249') == 2
assert particle_c60.count('if(p->type == 249) {') == 1

particle_h60 = (root / 'src/particle.h').read_text()
assert particle_h60.count('void particle_create_wisp(') == 1

print('Rocket polish pins passed')
