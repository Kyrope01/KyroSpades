"""The client hitscan range must cover everything the engine draws.

The weapon, block pick, placement and tracer rays all used a fixed 128-unit
cap. Visibility is a horizontal-radius property (players are culled at
render_distance + 2 in XZ, terrain fogs out at render_distance in XZ), but the
cap was measured along the 3D ray: shooting up at the top of the map from the
ground spends ray length on height, so clearly visible targets near heaven's
level were rendered but never hit. The ray range is now the diagonal of the
visible cylinder, and hits are sent to the server by the client, so a short
ray directly cost damage.
"""
from pathlib import Path
import math, subprocess, tempfile

root = Path(__file__).resolve().parents[1]
s = (root / 'src/camera.c').read_text()
fn = s[s.index('float camera_hit_range(void) {'):]
fn = fn[:fn.index('\n}') + 2]

harness = r'''
#include <assert.h>
#include <math.h>
#include <stdio.h>

struct { float render_distance; } settings;
int map_size_y = 64;

''' + fn + r'''
int main(void) {
        settings.render_distance = 128.0F;
        float range = camera_hit_range();

        /* the diagonal of the visible cylinder: (render_distance + 2)^2 + height^2 */
        assert(fabsf(range - sqrtf(130.0F * 130.0F + 64.0F * 64.0F)) < 1e-4F);
        assert(range > 128.0F);          /* strictly longer than the old cap */

        /* The reported case: on the ground (eye y = 3.1) shooting at something
           at heaven's level (y = 63), well inside the visible 130-block radius. */
        float eye_y = 3.1F, target_y = 63.0F;
        for(float horiz = 100.0F; horiz <= 130.0F; horiz += 10.0F) {
                float dy = target_y - eye_y;
                float ray = sqrtf(horiz * horiz + dy * dy);
                /* old cap missed this; the new range covers it */
                assert(ray > 128.0F || horiz <= 112.0F);
                assert(ray <= range);
        }

        /* Reach grows only inside the visible cylinder's diagonal: a target
           well beyond the drawn radius is still out of range. */
        assert(sqrtf(200.0F * 200.0F + 60.0F * 60.0F) > range);
        assert(sqrtf(200.0F * 200.0F) > range);
        /* and a target inside the visible radius near the ground is covered */
        assert(sqrtf(120.0F * 120.0F) <= range);

        /* a different render distance scales the range */
        settings.render_distance = 64.0F;
        assert(fabsf(camera_hit_range() - sqrtf(66.0F * 66.0F + 64.0F * 64.0F)) < 1e-4F);

        printf("hit range: %.2f at render_distance 128 (old cap was 128.00)\n", range);
        puts("hit range covers visible angled targets");
}
'''
with tempfile.TemporaryDirectory() as d:
    p = Path(d)
    (p / 'x.c').write_text(harness)
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-fsanitize=undefined',
                    '-fno-sanitize-recover=all', str(p / 'x.c'), '-o', str(p / 'x'), '-lm'],
                   check=True)
    r = subprocess.run([str(p / 'x')], capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    assert 'covers visible angled targets' in r.stdout, r.stdout

# source constraints: one shared range, no fixed cap left at the ray call sites
assert 'float camera_hit_range(void);' in (root / 'src/camera.h').read_text()
for f, marker in [('src/weapon.c', 'camera_hit_range())'),
                  ('src/camera.c', 'camera_hit_range())'),
                  ('src/tracer.c', 'camera_hit_range())'),
                  ('src/player.c', 'camera_hit_range())'),
                  ('src/hud.c', 'camera_hit_range())')]:
    t = (root / f).read_text()
    assert marker in t, f
    # no ray call still passes the old fixed cap
    assert 'local_player_id, 128.0F)' not in t, f
    assert 'o[0], o[1], o[2], 128.0F)' not in t, f
    assert 'ray_z, 128.0F)' not in t, f
    assert 'dz / len, 128.0F)' not in t, f
assert 'fmaxf(128.0F, settings.render_distance)' not in (root / 'src/weapon.c').read_text()
assert 'camera_terrain_pick_range(mode, x, y, z, ray_x, ray_y, ray_z, camera_hit_range())' in \
    (root / 'src/camera.c').read_text()

print('hit_range_test: shared ray range wired through weapon/placement/tracer/HUD')