/* Flashlight V1 lamp glare, following extensions/flashlight.md.
 * Each lit remote player has a screen-space additive glow and core centred on
 * the projected lamp, modulated by Beam, Lens, Distance, Fog, visibility,
 * fade-in and night darkness. */
#include <math.h>
#include <stdint.h>
#include <string.h>
#include "common.h"
#include "camera.h"
#include "config.h"
#include "daytime_weather.h"
#include "demo.h"
#include "flashlight_ext.h"
#include "flashlight_glare.h"
#include "glx.h"
#include "lighting.h"
#include "matrix.h"
#include "player.h"
#include "window.h"

#define GLARE_PI 3.14159265358979323846f
#define GLARE_RINGS 12
#define GLARE_SEGMENTS 16

static mat4 glare_view, glare_proj;
static bool glare_valid;
static float glare_fade[FLASHLIGHT_PLAYERS];

void flashlight_glare_reset(void) {
    memset(glare_fade, 0, sizeof glare_fade);
    glare_valid = false;
}

void flashlight_glare_capture(void) {
    matrix_load(glare_view, matrix_view);
    matrix_load(glare_proj, matrix_projection);
    glare_valid = true;
}

static bool project_point(float x, float y, float z, float* sx, float* sy) {
    vec4 p = {x, y, z, 1.0F}, eye, clip;
    glmc_mat4_mulv(glare_view, p, eye);
    glmc_mat4_mulv(glare_proj, eye, clip);
    if(!isfinite(clip[3]) || clip[3] < 0.001F) return false;
    *sx = (clip[0] / clip[3] + 1.0F) * 0.5F * (float)settings.window_width;
    *sy = (clip[1] / clip[3] + 1.0F) * 0.5F * (float)settings.window_height;
    return isfinite(*sx) && isfinite(*sy);
}

static float smoothstep01(float x) {
    if(x <= 0.0F) return 0.0F;
    if(x >= 1.0F) return 1.0F;
    return x * x * (3.0F - 2.0F * x);
}

static float radial_alpha(float r) {
    if(r < 0.0F) r = 0.0F;
    if(r >= 1.0F) return 0.0F;
    float q = 0.05F / (r + 0.05F);
    float edge = 1.0F - r * r;
    return 1.0F - expf(-2.0F * q * q * edge * edge);
}

/* Radial profile drawn as concentric triangle bands. */
static void draw_radial(float cx, float cy, float radius,
                        float red, float green, float blue, float brightness) {
    if(!(radius > 0.5F) || !(brightness > 0.001F)) return;
    float verts[GLARE_SEGMENTS * 6 * 3];
    for(int ring = 0; ring < GLARE_RINGS; ring++) {
        float r0 = (float)ring / GLARE_RINGS;
        float r1 = (float)(ring + 1) / GLARE_RINGS;
        float rm = (r0 + r1) * 0.5F;
        float alpha = radial_alpha(rm) * brightness;
        if(alpha <= 0.0005F) continue;
        float in_r = radius * r0, out_r = radius * r1;
        int v = 0;
        for(int s = 0; s < GLARE_SEGMENTS; s++) {
            float a0 = (float)s * (2.0F * GLARE_PI / GLARE_SEGMENTS);
            float a1 = (float)(s + 1) * (2.0F * GLARE_PI / GLARE_SEGMENTS);
            float c0 = cosf(a0), s0 = sinf(a0), c1 = cosf(a1), s1 = sinf(a1);
            float p0x = cx + c0 * in_r, p0y = cy + s0 * in_r;
            float p1x = cx + c1 * in_r, p1y = cy + s1 * in_r;
            float q0x = cx + c0 * out_r, q0y = cy + s0 * out_r;
            float q1x = cx + c1 * out_r, q1y = cy + s1 * out_r;
            verts[v++] = p0x; verts[v++] = p0y; verts[v++] = 0.0F;
            verts[v++] = q0x; verts[v++] = q0y; verts[v++] = 0.0F;
            verts[v++] = q1x; verts[v++] = q1y; verts[v++] = 0.0F;
            verts[v++] = p0x; verts[v++] = p0y; verts[v++] = 0.0F;
            verts[v++] = q1x; verts[v++] = q1y; verts[v++] = 0.0F;
            verts[v++] = p1x; verts[v++] = p1y; verts[v++] = 0.0F;
        }
        glColor4f(red, green, blue, alpha);
        glx_draw_vertices_3d(verts, (size_t)v, GL_TRIANGLES);
    }
}

static bool lamp_position(int id, float pos[3], float axis[3]) {
    const struct Player* p = &players[id];
    float ax = p->orientation_smooth.x, ay = p->orientation_smooth.y, az = p->orientation_smooth.z;
    float len = sqrtf(ax * ax + ay * ay + az * az);
    if(!(len > 0.0001F) || !isfinite(len)) {
        ax = p->orientation.x; ay = p->orientation.y; az = p->orientation.z;
        len = sqrtf(ax * ax + ay * ay + az * az);
    }
    if(!(len > 0.0001F) || !isfinite(len)) return false;
    ax /= len; ay /= len; az /= len;
    axis[0] = ax; axis[1] = ay; axis[2] = az;
    float ex = p->physics.eye.x, ey = p->physics.eye.y, ez = p->physics.eye.z;
    if(!isfinite(ex) || !isfinite(ey) || !isfinite(ez)) return false;
    /* In the player's head, matching the light source used for shading. */
    pos[0] = ex + ax * 0.45F;
    pos[1] = ey + player_height(p) - 0.25F + ay * 0.10F - 0.05F;
    pos[2] = ez + az * 0.45F;
    return true;
}

static bool lamp_visible(int id, const float pos[3], float distance) {
    float dx = pos[0] - camera_x, dy = pos[1] - camera_y, dz = pos[2] - camera_z;
    if(distance <= 0.05F) return true;
    struct Camera_HitType hit;
    camera_hit_mask(&hit, local_player_id, camera_x, camera_y, camera_z,
                    dx, dy, dz, distance - 0.08F);
    if(hit.type == CAMERA_HITTYPE_BLOCK) return false;
    if(hit.type == CAMERA_HITTYPE_PLAYER && hit.player_id != id) return false;
    return true;
}

void flashlight_glare_render(float dt) {
    if(!isfinite(dt) || dt < 0.0F) dt = 0.0F;
    if(dt > 0.25F) dt = 0.25F;
    bool active = flashlight_ext_negotiated();
    if(!glare_valid || !active || !network_connected || network_map_transfer) {
        for(int i = 0; i < FLASHLIGHT_PLAYERS; i++)
            if(glare_fade[i] > 0.0F) glare_fade[i] = 0.0F;
        return;
    }
    float fade_step = dt * 10.0F;
    if(fade_step > 1.0F) fade_step = 1.0F;

    float sw = (float)settings.window_width;
    float sh = (float)settings.window_height;
    float sun = lighting_sunlight_scale();
    if(!isfinite(sun)) sun = 1.0F;
    if(sun < 0.0F) sun = 0.0F;
    if(sun > 1.0F) sun = 1.0F;
    float dark_adapt = 1.0F + 7.0F * (1.0F - sun);
    double now = window_time();

    int visible[FLASHLIGHT_PLAYERS];
    float px[FLASHLIGHT_PLAYERS], py[FLASHLIGHT_PLAYERS];
    float amount_glow[FLASHLIGHT_PLAYERS], amount_core[FLASHLIGHT_PLAYERS];
    float cr[FLASHLIGHT_PLAYERS], cg[FLASHLIGHT_PLAYERS], cb[FLASHLIGHT_PLAYERS];
    int count = 0;

    for(int i = 0; i < FLASHLIGHT_PLAYERS; i++) {
        bool lit = i != local_player_id && players[i].connected && players[i].alive
                && players[i].team != TEAM_SPECTATOR
                && flashlight_ext_on((unsigned int)i)
                && !flashlight_ext_dark((unsigned int)i, now);
        float target = 0.0F;
        float pos[3], axis[3];
        struct flashlight_beam beam = flashlight_ext_beam((unsigned int)i);
        float sx = 0.0F, sy = 0.0F;
        if(lit && beam.reach && beam.cone && lamp_position(i, pos, axis)) {
            float dx = camera_x - pos[0], dy = camera_y - pos[1], dz = camera_z - pos[2];
            float d = sqrtf(dx * dx + dy * dy + dz * dz);
            if(d > 0.0001F && isfinite(d) && lamp_visible(i, pos, d)) {
                float cos_theta = (dx * axis[0] + dy * axis[1] + dz * axis[2]) / d;
                if(cos_theta > 1.0F) cos_theta = 1.0F;
                if(cos_theta < -1.0F) cos_theta = -1.0F;
                float theta = acosf(cos_theta);
                float half_angle = beam.cone * (GLARE_PI / 512.0F);
                float beam_term = 1.0F - smoothstep01(theta / half_angle);
                float lens = cos_theta > 0.0F ? cos_theta : 0.0F;
                float dist_term = 1.0F / (1.0F + (d / (float)beam.reach) * (d / (float)beam.reach));
                float dh = hypotf(camera_x - pos[0], camera_z - pos[2]);
                float fog = 1.0F - fminf((dh * dh) / (128.0F * 128.0F), 1.0F);
                float common = dist_term * fog * dark_adapt;
                float glow = (powf(fmaxf(beam_term, 0.0F), 1.5F) + 0.05F * lens) * common;
                float core = (beam_term + 0.2F * lens) * common;
                if(project_point(pos[0], pos[1], pos[2], &sx, &sy)) {
                    float max_r = sh * 0.4F * sqrtf(fmaxf(glow * 1.0F, 0.0F)) + 8.0F;
                    if(sx >= -max_r && sx <= sw + max_r && sy >= -max_r && sy <= sh + max_r) {
                        target = 1.0F;
                        int slot = count++;
                        visible[slot] = i;
                        px[slot] = sx; py[slot] = sy;
                        amount_glow[slot] = glow;
                        amount_core[slot] = core;
                        cr[slot] = beam.red / 255.0F;
                        cg[slot] = beam.green / 255.0F;
                        cb[slot] = beam.blue / 255.0F;
                    }
                }
            }
        }
        if(target > glare_fade[i]) glare_fade[i] += fade_step;
        else glare_fade[i] -= fade_step;
        if(glare_fade[i] < 0.0F) glare_fade[i] = 0.0F;
        if(glare_fade[i] > 1.0F) glare_fade[i] = 1.0F;
    }
    if(!count) return;

    mat4 saved_view, saved_proj, saved_model;
    matrix_load(saved_view, matrix_view);
    matrix_load(saved_proj, matrix_projection);
    matrix_load(saved_model, matrix_model);
    matrix_identity(matrix_view);
    matrix_identity(matrix_model);
    matrix_ortho(matrix_projection, 0.0F, sw, 0.0F, sh, -1.0F, 1.0F);
    matrix_upload();
    matrix_upload_p();

    GLboolean depth_was_on = glIsEnabled(GL_DEPTH_TEST);
    GLboolean blend_was_on = glIsEnabled(GL_BLEND);
    GLint src_rgb = GL_ONE, dst_rgb = GL_ZERO, src_a = GL_ONE, dst_a = GL_ZERO;
    glGetIntegerv(GL_BLEND_SRC_RGB, &src_rgb);
    glGetIntegerv(GL_BLEND_DST_RGB, &dst_rgb);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &src_a);
    glGetIntegerv(GL_BLEND_DST_ALPHA, &dst_a);
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE);

    for(int s = 0; s < count; s++) {
        int i = visible[s];
        float fade = glare_fade[i];
        if(!(fade > 0.001F)) continue;
        float glow = amount_glow[s] * fade;
        float core = amount_core[s] * fade;
        if(glow > 0.001F) {
            float rg = cr[s] * 0.80F + 0.20F;
            float gg = cg[s] * 0.80F + 0.20F;
            float bg = cb[s] * 0.80F + 0.20F;
            float amount = sqrtf(glow);
            float radius = sh * 0.4F * amount;
            draw_radial(px[s], py[s], radius, rg, gg, bg, fminf(amount, 1.0F));
        }
        if(core > 0.001F) {
            float amount = sqrtf(core);
            float radius = sh * 0.12F * amount;
            draw_radial(px[s], py[s], radius, 1.0F, 1.0F, 1.0F, fminf(amount, 1.0F));
        }
    }
    glColor4f(1.0F, 1.0F, 1.0F, 1.0F);
    glBlendFuncSeparate((GLenum)src_rgb, (GLenum)dst_rgb, (GLenum)src_a, (GLenum)dst_a);
    if(blend_was_on) glEnable(GL_BLEND); else glDisable(GL_BLEND);
    if(depth_was_on) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);

    matrix_load(matrix_view, saved_view);
    matrix_load(matrix_projection, saved_proj);
    matrix_load(matrix_model, saved_model);
    matrix_upload();
    matrix_upload_p();
}
