"""UI Scale: persisted setting plus the real menu scaling helpers."""
from pathlib import Path
from subprocess import run
from tempfile import TemporaryDirectory

root = Path(__file__).resolve().parents[1]

config_c = (root / "src/config.c").read_text()
config_h = (root / "src/config.h").read_text()
hud_c = (root / "src/hud.c").read_text()
main_c = (root / "src/main.c").read_text()

# The option persists and survives bad hand-edited config values.
assert "int ui_scale;" in config_h
assert ".ui_scale = 125" in config_c
assert 'config_seti("client", "ui_scale", settings.ui_scale);' in config_c
assert "IMPORT_SETTING(settings.ui_scale, ui_scale, max(100, min(200, atoi(value))));" in config_c

# It sits in Settings -> HUD/UI Settings and offers sane presets with a % label.
start = config_c.index('&settings_tmp.ui_scale')
entry = config_c[start:start + 1200]
assert '.name = "UI Scale"' in entry
assert '.category = "HUD/UI Settings"' in entry
assert '.min = 100' in entry and '.max = 200' in entry
assert '.label_callback = config_label_percent' in entry
assert "snprintf(buffer, length, \"%i%%\", value);" in config_c

# The HUD style/font size reads the scale every frame.
assert "float us = hud_ui_scale();" in main_c
assert "ctx->style->size.y = (int)(10 * us + 0.5F);" in main_c
assert "ctx->style->title_height = (int)(24 * us + 0.5F);" in main_c

# Layout constants that hold text or dialogs scale with the menu.
assert "hud_common_sidebar(ctx, scalex * hud_ui_scale(), scaley);" in hud_c
assert "{hud_ui_len(150.0F), -1}" in hud_c
assert "int cell_w = hud_ui_len(140.0F * scalex);" in hud_c
assert "int dlg_w = hud_ui_len(320.0F);" in hud_c
assert "int pw_w = hud_ui_len(380.0F);" in hud_c

source_start = hud_c.index("/* Platform baseline:")
source_end = hud_c.index("/* microui asks for text widths", source_start)
scale_source = hud_c[source_start:source_end]

harness = r'''
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include "microui.h"

struct RENDER_OPTIONS {
    int window_width, window_height, ui_scale;
} settings;

''' + scale_source + r'''

int main(void) {
    settings.window_width = 1280;
    settings.window_height = 720;
#ifdef OS_IOS
    /* Every iOS device keeps its doubled Retina baseline. */
    settings.ui_scale = 100;
    assert(fabsf(hud_ui_scale() - 2.0F) < 0.0001F);
    settings.ui_scale = 150;
    assert(fabsf(hud_ui_scale() - 3.0F) < 0.0001F);
    assert(hud_ui_len(150.0F) == 450);
    assert(mu_text_height(NULL) == 48);
#else
    settings.ui_scale = 100;
    assert(fabsf(hud_ui_scale() - 1.0F) < 0.0001F);
    assert(hud_ui_len(150.0F) == 150);
    assert(mu_text_height(NULL) == 16);

    settings.ui_scale = 125;
    assert(fabsf(hud_ui_scale() - 1.25F) < 0.0001F);
    assert(hud_ui_len(150.0F) == 188);
    assert(mu_text_height(NULL) == 20);

    settings.ui_scale = 150;
    assert(fabsf(hud_ui_scale() - 1.5F) < 0.0001F);
    assert(hud_ui_len(160.0F) == 240);
    assert(mu_text_height(NULL) == 24);

    settings.ui_scale = 200;
    assert(fabsf(hud_ui_scale() - 2.0F) < 0.0001F);
    assert(hud_ui_len(300.0F) == 600);
    assert(mu_text_height(NULL) == 32);

    /* Configs from other builds or a zeroed harness never collapse the UI;
       an absent or invalid value falls back to the 125% default. */
    settings.ui_scale = 0;
    assert(fabsf(hud_ui_scale() - 1.25F) < 0.0001F);
    settings.ui_scale = 99;
    assert(fabsf(hud_ui_scale() - 1.25F) < 0.0001F);
    settings.ui_scale = 250;
    assert(fabsf(hud_ui_scale() - 1.25F) < 0.0001F);
    settings.ui_scale = -20;
    assert(fabsf(hud_ui_scale() - 1.25F) < 0.0001F);
#endif
    puts("UI scale helpers passed");
    return 0;
}
'''

with TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    for name, extra in (("desktop", []), ("ios", ["-DOS_IOS"])):
        source = tmp / (name + ".c")
        executable = tmp / name
        source.write_text(harness)
        run(["cc", "-std=c99", "-I", str(root / "src")] + extra
            + [str(source), "-lm", "-o", str(executable)], check=True)
        run([str(executable)], check=True)

print("UI Scale setting and scaling helpers passed")
