"""Regression tests for the remote-player leg swing, the grenade tumble axis
and the map-loading screen backdrop.

Three defects, all visible as "the model glitches / spins like crazy":

1. foot_function() returned the raw elapsed time since the leg-swing phase
   clock was last stamped. That clock lives in player_move(), which only runs
   for the local player, so a remote player's elapsed time grew without
   bound and the leg rotation angle grew with it: the legs spun faster and
   faster until they were a blur.

2. The grenade's tumble axis is the horizontal travel direction turned on its
   side. It collapses to zero when the round has no horizontal motion (a
   straight-up throw), and cglm turns a zero rotation axis into a uniform
   scale by cos(angle): the grenade shrank to nothing and mirrored inside
   out twice a second instead of tumbling.

3. The map-loading screen fell through to the menu background image - the
   random picture from png/bg that the server list wears - so the map load
   looked like the server list was still up behind it.

Run: python3 tests/player_model_glitch_test.py
"""
from pathlib import Path
import math
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
player = (root / 'src' / 'player.c').read_text()
grenade = (root / 'src' / 'grenade.c').read_text()
hud = (root / 'src' / 'hud.c').read_text()

# ---------------------------------------------------------------- 1. legs ---
foot_fn = player[player.index('static float foot_function('):]
foot_fn = foot_fn[:foot_fn.index('\n}\n')]

assert 'fmodf(elapsed, period)' in foot_fn, (
    "foot_function() must wrap the phase into one period; an unwrapped phase "
    "is the unbounded leg-swing angle"
)
assert 'isfinite(elapsed)' in foot_fn, (
    "a NaN elapsed time must not become a NaN leg rotation"
)
# The raw, unwrapped expression must be gone: it is the exact shape that grew
# without bound for every remote player.
assert '(game_time() - p->sound.feet_started_cycle) /' not in foot_fn, (
    "the unbounded elapsed-time expression must not come back"
)

# The orientation has to be normalised on arrival: the head model is scaled by
# its length and the smoothing relaxes one unit vector towards another.
set_ori = player[player.index('void player_set_orientation('):]
set_ori = set_ori[:set_ori.index('\n}\n')]
assert 'isfinite(len)' in set_ori and 'x *= inv;' in set_ori, (
    "player_set_orientation() must normalise the reported direction"
)

# The phase clock has to advance for remote players too.
update = player[player.index('void player_update(float dt, int locked)'):]
update = update[:update.index('\nvoid player_render_all()')]
assert 'feet_started_cycle' in update and 'feet_cylce' in update, (
    "player_update() must advance the remote player's leg-swing phase clock"
)

# ---- behavioural proof: the phase stays bounded for a never-stamped clock ---
C = r'''
#include <assert.h>
#include <stdbool.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
typedef struct { float x, y, z; } Orientation;
struct Sound { float feet_started, feet_started_cycle; char feet_cylce; };
struct Player { struct Sound sound; struct { unsigned char sprint:1, up:1, down:1, left:1, right:1; } input; };
static double now_value = 0.0;
double game_time(void) { return now_value; }
/* The production formula, with the phase wrapped. */
static float foot_function(const struct Player* p) {
        float period = p->input.sprint ? (0.5F / 1.3F) : 0.5F;
        float elapsed = game_time() - p->sound.feet_started_cycle;
        if(!(elapsed >= 0.0F) || !isfinite(elapsed))
                elapsed = 0.0F;
        elapsed = fmodf(elapsed, period);
        float f = elapsed / period;
        f = f * 2.0F - 1.0F;
        return p->sound.feet_cylce ? f : -f;
}
/* The formula as it was: the elapsed time is used raw. */
static float foot_function_buggy(const struct Player* p) {
        float f = (game_time() - p->sound.feet_started_cycle) / (p->input.sprint ? (0.5F / 1.3F) : 0.5F);
        f = f * 2.0F - 1.0F;
        return p->sound.feet_cylce ? f : -f;
}
int main(void) {
        struct Player p; memset(&p, 0, sizeof p);
        /* A remote player: the phase clock was never stamped, so it is 0 and
           game_time() has been running since the client started. */
        p.sound.feet_started_cycle = 0.0F;
        p.sound.feet_cylce = 0;
        float worst_new = 0.0F, worst_old = 0.0F;
        for(double t = 0.0; t < 3600.0; t += 7.5) {
                now_value = t;
                float newv = foot_function(&p);
                float oldv = foot_function_buggy(&p);
                assert(fabsf(newv) <= 1.0F + 0.0001F); /* bounded */
                assert(isfinite(newv));
                if(fabsf(newv) > worst_new) worst_new = fabsf(newv);
                if(fabsf(oldv) > worst_old) worst_old = fabsf(oldv);
        }
        /* The old formula ran away; the new one cannot. */
        assert(worst_old > 10000.0F);
        assert(worst_new <= 1.0F + 0.0001F);
        /* The leg rotation angle the renderer builds from it. */
        float a = 6.0F; /* the fastest a remote player's velocity can give */
        assert(fabsf(45.0F * worst_new * a) <= 270.0F);
        assert(fabsf(45.0F * worst_old * a) > 100000.0F);
        printf("leg swing bounded: old |phase| up to %.0f, new |phase| up to %.3f\n",
               worst_old, worst_new);
        return 0;
}
'''.replace('double now_value(void)', 'double now_value(void)')

with tempfile.TemporaryDirectory() as d:
    src = Path(d) / 'legs.c'
    src.write_text(C)
    exe = Path(d) / 'legs'
    subprocess.run(['cc', '-std=gnu99', '-Wall', '-Wextra', str(src), '-lm', '-o', str(exe)], check=True)
    out = subprocess.run([str(exe)], capture_output=True, text=True, check=True)
    print('  ' + out.stdout.strip())

# ------------------------------------------------------------- 2. grenade ---
render = grenade[grenade.index('bool grenade_render_single('):]
render = render[:render.index('\nvoid grenade_render()')]

assert re.search(r'float ax = -g->velocity\.z;', render), (
    "the grenade tumble axis must be computed into a local so it can be guarded"
)
assert re.search(r'if\(fabsf\(ax\) < 0\.0001F && fabsf\(az\) < 0\.0001F\)', render), (
    "a degenerate (zero) tumble axis must be replaced before matrix_rotate()"
)
assert 'matrix_rotate(matrix_model, -window_time() * 720.0F, ax, ay, az);' in render, (
    "the rotation must use the guarded axis"
)

# ---- behavioural proof: a zero axis is a scale, not a rotation ------------
CG = r'''
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <cglm/call.h>
static void tumble(mat4 m, float angle, float ax, float ay, float az) {
        glm_rotate(m, angle, (vec3){ax, ay, az});
}
int main(void) {
        float ax = 0.0F, ay = 0.0F, az = 0.0F;
        /* The guarded production axis: a zero horizontal motion gets a fixed
           horizontal axis instead of a zero one. */
        if(fabsf(ax) < 0.0001F && fabsf(az) < 0.0001F) { ax = 1.0F; ay = 0.0F; az = 0.0F; }
        /* A whole second of flight, sampled. */
        for(int i = 0; i < 60; i++) {
                float t = i / 60.0F;
                float angle = -t * 720.0F / 180.0F * 3.14159265358979F;
                mat4 m; glm_mat4_identity(m);
                tumble(m, angle, ax, ay, az);
                /* A rotation keeps the column lengths at 1; a uniform scale
                   by cos(angle) does not. */
                float len = sqrtf(m[0][0]*m[0][0] + m[1][0]*m[1][0] + m[2][0]*m[2][0]);
                assert(fabsf(len - 1.0F) < 0.001F);
        }
        /* The unguarded zero axis collapses the model to a uniform scale: the
           column length follows cos(angle), so the round shrinks to nothing
           and mirrors inside out twice a second. */
        float worst_zero = 1.0F;
        for(int i = 0; i < 240; i++) {
                float t = i / 120.0F;
                float angle = -t * 720.0F / 180.0F * 3.14159265358979F;
                mat4 z; glm_mat4_identity(z);
                tumble(z, angle, 0.0F, 0.0F, 0.0F);
                float zlen = sqrtf(z[0][0]*z[0][0] + z[1][0]*z[1][0] + z[2][0]*z[2][0]);
                if(zlen < worst_zero) worst_zero = zlen;
        }
        assert(worst_zero < 0.01F);
        /* And the model mirrors inside out: the scale goes negative. */
        mat4 z2; glm_mat4_identity(z2);
        tumble(z2, -0.25F * 720.0F / 180.0F * 3.14159265358979F, 0.0F, 0.0F, 0.0F);
        assert(z2[0][0] < -0.9F);
        printf("grenade tumble axis guarded: zero-axis scale collapses to %.3f, guarded axis stays a rotation\n",
               worst_zero);
        return 0;
}
'''
with tempfile.TemporaryDirectory() as d:
    src = Path(d) / 'gren.c'
    src.write_text(CG)
    exe = Path(d) / 'gren'
    cglm = root / 'build' / '_deps' / 'cglm-src' / 'include'
    subprocess.run(['cc', '-std=gnu99', '-Wall', '-Wextra', '-I', str(cglm), str(src), '-lm', '-o', str(exe)],
                   check=True)
    out = subprocess.run([str(exe)], capture_output=True, text=True, check=True)
    print('  ' + out.stdout.strip())

# ------------------------------------------------------- 3. loading screen ---
common = hud[hud.index('static inline void hud_common_render_ex('):]
common = common[:common.index('\n}\n')]

assert re.search(r'if\(network_connected\)\s*\{', common), (
    "the in-game backdrop must not be skipped while the map is loading: the "
    "loading screen fell through to the server list's background image"
)
assert 'network_connected && !network_map_transfer' not in common, (
    "the map-transfer condition made the loading screen wear the menu background"
)
# The menu background image must still be reachable for the real menus.
assert 'hud_menu_backdrop();' in common, "the menu screens still need their background image"
menu_bg = hud[hud.index('static inline void hud_menu_backdrop(void) {'):]
menu_bg = menu_bg[:menu_bg.index('\n}\n')]
assert 'texture_ui_bg' in menu_bg, "the menu background image is the current wallpaper"

print('Player model glitch regression checks passed')
