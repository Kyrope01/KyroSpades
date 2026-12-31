"""Objective indicator layout: bottom-centre capture bar, icons above it.

The territory capture bar sits at the bottom centre of the screen (thinner
than before) and the floating tent / intel icon hovers just above its
centre, at half its old size. Both can be active at once and are laid out
side by side from the same helpers.
"""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
hud = (root / 'src/hud.c').read_text()

# The old top-left viewport trick and the fixed 440x20 bar at 0.25*height are
# gone: the icon is placed from the layout helpers instead.
assert 'glViewport(-settings.window_width * 0.4F' not in hud
assert 'settings.window_height * 0.25F, 440.0F * scalef' not in hud

# Both objective icons share one list so tent and intel can show together.
assert 'struct objective_icon icons[2];' in hud
assert hud.count('icons[icon_count++]') == 2
assert '&model_intel' in hud and '&model_tent' in hud
assert 'OBJECTIVE_ICON_SCALE 0.5F' in hud
assert 'objective_bar_rect(&bar_x, &bar_top, &bar_w, &bar_h)' in hud
assert 'objective_bar_rect(&bx, &btop, &bw, &bh)' in hud

source = hud[hud.index('#define OBJECTIVE_BAR_WIDTH'):hud.index('#define PALETTE_CELLS 8')]

harness = r'''
#include <assert.h>
#include <math.h>
#include <stdio.h>
#define CAMERA_DEFAULT_FOV 70.0F
#define PI 3.14159265358979323846F
struct { int window_width, window_height, hud_scale; } settings = { 1280, 720, 100 };
static float hud_game_scale(void) {
        int pct = settings.hud_scale;
        if(pct < 50 || pct > 200) pct = 100;
        return (float)pct / 100.0F;
}
''' + source + r'''
int main(void) {
        float x, top, w, h;
        objective_bar_rect(&x, &top, &w, &h);
        /* bottom-centred: the bar's bottom edge sits just above the screen's
           bottom, horizontally centred, and thinner than the old 20-unit bar */
        assert(fabsf((x + w * 0.5F) - settings.window_width * 0.5F) < 0.01F);
        assert(fabsf((top - h) - settings.window_height * 0.015F) < 0.01F);
        assert(h < 20.0F * objective_scalef());
        /* it stays clear of the block-colour palette's bottom margin */
        assert(top < settings.window_height * 0.045F);
        /* frustum height at the icon distance, from the fixed camera FOV */
        assert(fabsf(objective_view_height() - 2.0F * 10.0F * tanf(70.0F * 0.5F * PI / 180.0F)) < 1e-3F);
        /* twice the HUD scale doubles the bar and keeps it centred */
        settings.hud_scale = 200;
        float x2, top2, w2, h2;
        objective_bar_rect(&x2, &top2, &w2, &h2);
        assert(fabsf(w2 - 2.0F * w) < 0.01F && fabsf(h2 - 2.0F * h) < 0.01F);
        assert(fabsf((x2 + w2 * 0.5F) - settings.window_width * 0.5F) < 0.01F);
        assert(fabsf((top2 - h2) - settings.window_height * 0.015F) < 0.01F);
        assert(top2 < settings.window_height * 0.045F);
        puts("objective indicator layout passed");
        return 0;
}
'''

with tempfile.TemporaryDirectory() as d:
    p = Path(d)
    (p / 'layout.c').write_text(harness)
    subprocess.run(['cc', '-std=gnu99', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=undefined', '-fno-sanitize-recover=all',
                    str(p / 'layout.c'), '-lm', '-o', str(p / 'layout')], check=True)
    subprocess.run([str(p / 'layout')], check=True)

print('Objective indicator layout checks passed')
