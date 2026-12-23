"""Headless checks for eased hover/focus feedback in microui."""
from pathlib import Path
from subprocess import run
from tempfile import TemporaryDirectory

root = Path(__file__).resolve().parents[1]

harness = r'''
#include <assert.h>
#include <string.h>
#include <stdio.h>
#include <math.h>
#include "microui.h"

static mu_Context ui;
#define PLAIN (MU_OPT_NOTITLE | MU_OPT_NOFRAME | MU_OPT_NORESIZE | MU_OPT_NOSCROLL)

static int width(mu_Font font, const char *text, int len) {
    (void)font;
    return 6 * (len < 0 ? (int)strlen(text) : len);
}
static int height(mu_Font font) { (void)font; return 10; }

static mu_Rect button_rect[2];
static mu_Color button_fill[2];

static void render(float t, int mouse_x, int mouse_y, int move) {
    if (move) mu_input_mousemove(&ui, mouse_x, mouse_y);
    ui.time = t;
    mu_begin(&ui);
    assert(mu_begin_window_ex(&ui, "hover", mu_rect(0, 0, 200, 80), PLAIN));
    mu_layout_row(&ui, 2, (int[]){80, 80}, 22);
    mu_button(&ui, "A");
    mu_button(&ui, "B");
    mu_end_window(&ui);
    mu_end(&ui);
    mu_Command *cmd = NULL;
    int index = 0;
    while (mu_next_command(&ui, &cmd)) {
        if (cmd->type != MU_COMMAND_SURFACE) continue;
        mu_Rect r = cmd->surface.rect;
        if (r.w != 80 || r.h != 22) continue;
        assert(index < 2); /* A is drawn first, then B */
        button_rect[index] = r;
        button_fill[index] = cmd->surface.fill;
        index++;
    }
    assert(index == 2);
}

static int between(mu_Color c, mu_Color a, mu_Color b) {
    /* True when c is strictly between a and b componentwise. */
    int lo_r = a.r < b.r ? a.r : b.r, hi_r = a.r > b.r ? a.r : b.r;
    int lo_g = a.g < b.g ? a.g : b.g, hi_g = a.g > b.g ? a.g : b.g;
    int lo_b = a.b < b.b ? a.b : b.b, hi_b = a.b > b.b ? a.b : b.b;
    if (c.r == a.r && c.g == a.g && c.b == a.b) return 0;
    if (c.r == b.r && c.g == b.g && c.b == b.b) return 0;
    return c.r >= lo_r && c.r <= hi_r && c.g >= lo_g && c.g <= hi_g
        && c.b >= lo_b && c.b <= hi_b;
}

static int equal(mu_Color a, mu_Color b) {
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

int main(void) {
    mu_init(&ui);
    ui.text_width = width;
    ui.text_height = height;

    mu_Color rest = ui.style->colors[MU_COLOR_BUTTON];
    mu_Color hover = ui.style->colors[MU_COLOR_BUTTONHOVER];
    mu_Color focus = ui.style->colors[MU_COLOR_BUTTONFOCUS];

    /* Resting frame records the button positions. */
    render(0.0f, 0, 0, 0);
    assert(equal(button_fill[0], rest) && equal(button_fill[1], rest));

    int ax = button_rect[0].x + 5, ay = button_rect[0].y + 5;
    int bx = button_rect[1].x + 5, by = button_rect[1].y + 5;

    /* Move onto A: it should ease from rest to HOVER, never to focus. */
    render(0.016f, ax, ay, 1);
    assert(between(button_fill[0], rest, hover));
    assert(equal(button_fill[1], rest));

    float t = 0.016f;
    for (int i = 0; i < 40; i++) {
        t += 0.016f;
        render(t, ax, ay, 0);
    }
    assert(equal(button_fill[0], hover));
    assert(!equal(button_fill[0], focus));
    assert(equal(button_fill[1], rest));

    /* Sweep from A to B: A must fade back out over several frames while B
       fades in, rather than snapping to rest once B owns the animation. */
    t += 0.016f;
    render(t, bx, by, 1);
    assert(between(button_fill[0], rest, hover));
    assert(between(button_fill[1], rest, hover));
    mu_Color a_after_one = button_fill[0];
    t += 0.016f;
    render(t, bx, by, 0);
    assert(between(button_fill[0], rest, hover));
    assert(!equal(button_fill[0], a_after_one)); /* still easing, not frozen */
    for (int i = 0; i < 40; i++) {
        t += 0.016f;
        render(t, bx, by, 0);
    }
    assert(equal(button_fill[0], rest));
    assert(equal(button_fill[1], hover));

    /* Reduced motion drops the easing but keeps hover/focus color feedback. */
    ui.reduced_motion = 1;
    t += 0.016f;
    render(t, ax, ay, 1);
    assert(equal(button_fill[0], hover));
    assert(equal(button_fill[1], rest));

    puts("Eased hover feedback checks passed");
    return 0;
}
'''

with TemporaryDirectory() as tmp:
    source = Path(tmp) / "hover.c"
    executable = Path(tmp) / "hover"
    source.write_text(harness)
    run(["cc", "-std=c99", "-I", str(root / "src"), str(source),
         str(root / "src/microui.c"), "-lm", "-o", str(executable)], check=True)
    run([str(executable)], check=True)
print("Menu hover easing checks passed")
