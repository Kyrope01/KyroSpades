"""Particles are lit: unlit billboards follow the daylight and the lights.

Compiles the real lighting_particle_light() against fakes and checks the
renderer wiring in particle.c, duststorm.c and snowstorm.c.
"""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
lighting = (root / 'src/lighting.c').read_text()
particle = (root / 'src/particle.c').read_text()
dust = (root / 'src/duststorm.c').read_text()
snow = (root / 'src/snowstorm.c').read_text()

# ── renderer wiring ──────────────────────────────────────────────────────
for name, text in (('particle.c', particle), ('duststorm.c', dust), ('snowstorm.c', snow)):
    assert '#include "lighting.h"' in text, name
    # the three renderers share one helper in lighting.c instead of copying it
    assert 'lighting_particle_color(' in text, name
    assert 'particle_lit_color' not in text and 'dust_lit(' not in text, name
    assert 'snow_lit(' not in text, name
# every particle colour that reaches a tesselator is scaled, except the muzzle
# flash, which is a light of its own
assert 'lighting_particle_color(p->color, p->x, p->y, p->z)' in particle
assert "p->type == 250 ? p->color" in particle
assert 'lighting_particle_color((p->color & 0xFFFFFF) | 0xFF000000' in particle
assert 'lighting_particle_color(color, x, y, z)' in dust
assert 'lighting_particle_color(color, x, y, z)' in snow
assert 'lighting_particle_color(q->color, q->x, q->y, q->z)' in snow
# the storms' screen-space haze follows the daylight level too
assert 'lighting_particle_color(rgb(201, 166, 116), camera_x, camera_y, camera_z)' in dust
assert 'lighting_particle_color(rgb(214, 224, 238), camera_x, camera_y, camera_z)' in snow
assert lighting.count('lighting_particle_light(float x, float y, float z)') == 1
assert lighting.count('unsigned int lighting_particle_color(unsigned int color, float x, float y, float z)') == 1

# ── the sampler itself ───────────────────────────────────────────────────
structs = lighting[lighting.index('struct lighting_flash {'):lighting.index('struct lighting_uniform_frame {')]
funcs = lighting[lighting.index('static float lighting_color_luma('):lighting.index('static void lighting_build_uniform_arrays(')]

harness = r'''
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <assert.h>
#include <string.h>
#define PI 3.14159265358979323846F
#define LIGHTING_SHADER_LIGHTS 4
#define LIGHTING_FLASH_CAPACITY 32
#define LIGHTING_SUBMISSION_CAPACITY 64
struct flashlight_beam {
    uint8_t reach, cone, red, green, blue, flicker;
};
static struct { int dynamic_light_intensity; } settings = { 1 };
static bool negotiated = false;
static float sunlight = 1.0F;
static bool supported = true;
static int local_player_id = 0;
static double now_time = 100.0;
static struct flashlight_beam beam = { 60, 120, 255, 255, 255, 0 };
static bool beam_dark = false;
static double window_time(void) { return now_time; }
static float lighting_sunlight_scale(void) { return sunlight; }
/* Declared earlier in lighting.c; the slice below expects it. */
static bool particle_frame_valid;
static bool lighting_supported(void) { return supported; }
static bool flashlight_ext_negotiated(void) { return negotiated; }
static struct flashlight_beam flashlight_ext_beam(unsigned int id) { (void)id; return beam; }
static bool flashlight_ext_dark(unsigned int id, double t) { (void)id; (void)t; return beam_dark; }
''' + structs + funcs + r'''
static void reset(void) {
    particle_frame_valid = false;
    memset(frame_lights, 0, sizeof frame_lights);
    frame_light_count = 0;
    memset(&flashlight, 0, sizeof flashlight);
    sunlight = 1.0F;
    supported = true;
    beam_dark = false;
}
int main(void) {
    /* Day, no lights: the particle keeps its daylight colour. */
    reset();
    assert(fabsf(lighting_particle_light(0.0F, 0.0F, 0.0F) - 1.0F) < 1e-6F);
    /* Night, no lights: dark, no more daylight-bright snow. */
    reset(); sunlight = 0.0F;
    assert(lighting_particle_light(0.0F, 0.0F, 0.0F) == 0.0F);
    /* Night with a point light near the particle. */
    reset(); sunlight = 0.0F;
    frame_light_count = 1;
    frame_lights[0].position[0] = 0.0F; frame_lights[0].position[1] = 0.0F; frame_lights[0].position[2] = 0.0F;
    frame_lights[0].color[0] = frame_lights[0].color[1] = frame_lights[0].color[2] = 1.0F;
    frame_lights[0].radius = 10.0F;
    frame_lights[0].intensity = 1.0F;
    float lit = lighting_particle_light(1.0F, 0.0F, 0.0F);
    assert(lit > 0.5F && lit < 1.0F);
    /* Out of range: nothing. */
    assert(lighting_particle_light(50.0F, 0.0F, 0.0F) == 0.0F);
    /* A remote spotlight lights what is inside its cone, not behind it. */
    reset(); sunlight = 0.0F;
    frame_light_count = 1;
    frame_lights[0].spotlight = true;
    frame_lights[0].position[0] = -5.0F; frame_lights[0].position[1] = 0.0F; frame_lights[0].position[2] = 0.0F;
    frame_lights[0].direction[0] = 1.0F; frame_lights[0].direction[1] = 0.0F; frame_lights[0].direction[2] = 0.0F;
    frame_lights[0].spot_color[0] = frame_lights[0].spot_color[1] = frame_lights[0].spot_color[2] = 1.0F;
    frame_lights[0].cone_cos = cosf(0.3F);
    frame_lights[0].radius = 60.0F;
    frame_lights[0].intensity = 1.0F;
    assert(lighting_particle_light(5.0F, 0.0F, 0.0F) > 0.2F);
    assert(lighting_particle_light(-9.0F, 0.0F, 0.0F) < 0.2F);
    /* The local flashlight lights the flakes in its beam. */
    reset(); sunlight = 0.0F;
    flashlight.frame_active = true;
    flashlight.position[0] = 0.0F; flashlight.position[1] = 0.0F; flashlight.position[2] = 0.0F;
    flashlight.direction[0] = 1.0F; flashlight.direction[1] = 0.0F; flashlight.direction[2] = 0.0F;
    flashlight.turned_on = now_time - 10.0;
    assert(lighting_particle_light(4.0F, 0.0F, 0.0F) > 0.2F);
    assert(lighting_particle_light(-4.0F, 0.0F, 0.0F) < 0.2F);
    /* A flicker dropout takes the light away. */
    beam_dark = true;
    particle_frame_valid = false;
    assert(lighting_particle_light(4.0F, 0.0F, 0.0F) == 0.0F);
    beam_dark = false;
    /* Dynamic lights off: daylight still applies. */
    supported = false;
    assert(lighting_particle_light(4.0F, 0.0F, 0.0F) == 0.0F);
    puts("particle lighting passed");
    return 0;
}
'''

with tempfile.TemporaryDirectory() as d:
    p = Path(d)
    (p / 'lit.c').write_text(harness)
    subprocess.run(['cc', '-std=gnu99', '-Wall', '-Wextra', '-Werror',
                    '-Wno-unused-variable',
                    '-fsanitize=undefined', '-fno-sanitize-recover=all',
                    str(p / 'lit.c'), '-lm', '-o', str(p / 'lit')], check=True)
    subprocess.run([str(p / 'lit')], check=True)
print('Particle lighting wiring checks passed')
