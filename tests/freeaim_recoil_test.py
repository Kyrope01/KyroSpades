"""Free aim recoil: the kick moves the aim (crosshair), not the view."""
from pathlib import Path
import subprocess, tempfile

root = Path(__file__).resolve().parents[1]
camera = (root / 'src/camera.c').read_text()
weapon = (root / 'src/weapon.c').read_text()

helpers = camera[camera.index('static float camera_angle_delta('):camera.index('void camera_freeaim_reset(void) {')]
recoil = camera[camera.index('/* Weapon recoil kick.'):camera.index('void camera_look_delta(float yaw_delta, float pitch_delta) {')]
overflow = camera[camera.index('void camera_overflow_adjust() {'):camera.index('void camera_apply() {')]

# weapon.c must route the shot kick through the helper, not straight into the camera
shot = weapon[weapon.index('double horiz_recoil, vert_recoil;'):weapon.index('camera_freeaim_recoil(')]
assert 'camera_rot_x +=' not in shot and 'camera_rot_y -=' not in shot
assert 'camera_freeaim_recoil(horiz_recoil, vert_recoil);' in weapon
assert 'void camera_freeaim_recoil(float yaw_delta, float pitch_delta);' in (root / 'src/camera.h').read_text()

harness = r'''
#include <math.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#define PI 3.14159265358979323846F
#define DOUBLEPI (2.0F * PI)
#define EPSILON 0.0001F
enum camera_mode { CAMERAMODE_SELECTION, CAMERAMODE_FPS, CAMERAMODE_SPECTATOR, CAMERAMODE_BODYVIEW, CAMERAMODE_DEATH };
static enum camera_mode camera_mode = CAMERAMODE_FPS;
static float camera_rot_x = 1.0F, camera_rot_y = 1.0F;
static float camera_crosshair_rot_x = 1.0F, camera_crosshair_rot_y = 1.0F;
static float camera_muzzle_rot_x = 1.0F, camera_muzzle_rot_y = 1.0F;
static struct { int free_aim; float free_aim_deadzone_h, free_aim_deadzone_v; } settings =
    { 1, 6.0F, 4.0F };
static int ads_active = 0;
static int camera_freeaim_ads_active(void) { return ads_active; }
''' + helpers + overflow + recoil + r'''
static void reseat(float y) {
    camera_rot_x = camera_crosshair_rot_x = camera_muzzle_rot_x = 1.0F;
    camera_rot_y = camera_crosshair_rot_y = camera_muzzle_rot_y = y;
}
int main(void) {
    const float v = 4.0F * PI / 180.0F, h = 6.0F * PI / 180.0F;
    /* Free aim: the shot kick lands on the crosshair and the camera holds still. */
    reseat(1.0F);
    camera_freeaim_recoil(0.0005F, 0.05F);
    assert(fabsf(camera_rot_x - 1.0F) < 1e-6F && fabsf(camera_rot_y - 1.0F) < 1e-6F);
    assert(fabsf(camera_crosshair_rot_x - 1.0005F) < 1e-6F);
    assert(fabsf(camera_crosshair_rot_y - 0.95F) < 1e-6F);

    /* A kick larger than the deadzone stops at its edge: the aim cannot leave
       the deadzone without the mouse moving the view, so a burst pins there
       instead of dragging the camera up. */
    reseat(1.0F);
    camera_freeaim_recoil(0.0F, 0.5F);
    assert(fabsf(camera_rot_y - 1.0F) < 1e-6F);
    assert(fabsf(camera_crosshair_rot_y - (1.0F - v)) < 1e-6F);
    camera_freeaim_recoil(0.5F, 0.0F);
    assert(fabsf(camera_rot_x - 1.0F) < 1e-6F);
    assert(fabsf(camera_crosshair_rot_x - (1.0F + h)) < 1e-6F);

    /* Downward kick and the pitch pole are both clamped. */
    reseat(0.01F);
    camera_freeaim_recoil(0.0F, -0.5F);
    assert(fabsf(camera_rot_y - 0.01F) < 1e-6F);
    assert(fabsf(camera_crosshair_rot_y - (0.01F + v)) < 1e-6F);
    reseat(EPSILON);
    camera_freeaim_recoil(0.0F, 1.0F);
    assert(camera_crosshair_rot_y >= EPSILON && camera_rot_y >= EPSILON);

    /* Without free aim the kick is the old view kick. */
    settings.free_aim = 0;
    reseat(1.0F);
    camera_freeaim_recoil(0.0005F, 0.05F);
    assert(fabsf(camera_rot_y - 0.95F) < 1e-6F && fabsf(camera_rot_x - 1.0005F) < 1e-6F);
    assert(fabsf(camera_crosshair_rot_y - 1.0F) < 1e-6F);
    settings.free_aim = 1;

    /* ADS suspends free aim: same view kick. */
    ads_active = 1;
    reseat(1.0F);
    camera_freeaim_recoil(0.0F, 0.05F);
    assert(fabsf(camera_rot_y - 0.95F) < 1e-6F);
    assert(fabsf(camera_crosshair_rot_y - 1.0F) < 1e-6F);
    ads_active = 0;

    /* A deadzone of zero leaves the crosshair nowhere to go, so that axis
       keeps the view kick instead of losing the recoil. */
    settings.free_aim_deadzone_v = 0.0F;
    reseat(1.0F);
    camera_freeaim_recoil(0.0F, 0.05F);
    assert(fabsf(camera_rot_y - 0.95F) < 1e-6F);
    reseat(1.0F);
    camera_freeaim_recoil(0.0005F, 0.0F);
    assert(fabsf(camera_rot_x - 1.0F) < 1e-6F);
    assert(fabsf(camera_crosshair_rot_x - 1.0005F) < 1e-6F);
    settings.free_aim_deadzone_v = 4.0F;

    puts("free aim recoil keeps the camera still and kicks the crosshair");
    return 0;
}
'''

with tempfile.TemporaryDirectory() as d:
    p = Path(d)
    (p / 'recoil.c').write_text(harness)
    subprocess.run(['cc', '-std=gnu99', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=undefined', '-fno-sanitize-recover=all',
                    str(p / 'recoil.c'), '-lm', '-o', str(p / 'recoil')], check=True)
    subprocess.run([str(p / 'recoil')], check=True)
