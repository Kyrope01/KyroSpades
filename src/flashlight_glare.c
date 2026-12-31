/* Flashlight V1 lamp glare, following extensions/flashlight.md.
 * Each lit remote player has a screen-space lens flare centred on the
 * projected lamp. It is the sun's lens flare pattern (a bright core plus the
 * ghost chain along the axis toward the screen centre), tinted with the
 * light's own colour and scaled down a little to suit a hand-held lamp rather
 * than a star. Strength is modulated by Beam, Lens, Distance, Fog, visibility,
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

#define GLARE_PI 3.14159265358979323846F
/* The sun's flare is sized for a light at infinity; a lamp reads better a
   little smaller. Every pattern distance is divided by this. */
#define FLARE_SCALE 0.72F
/* One additive full-screen pass per light. Keep a busy night map bounded: the
   strongest lamps win. */
#define FLARE_MAX 6
#define FLARE_COMPILE_ATTEMPTS 3

static mat4 glare_view, glare_proj;
static bool glare_valid;
static float glare_fade[FLASHLIGHT_PLAYERS];

static unsigned int flare_program;
static int flare_uni_pos = -1, flare_uni_color = -1, flare_uni_strength = -1, flare_uni_scale = -1;
static int flare_compile_attempts;

#if defined(OPENGL_CORE)
#define FLARE_VERTEX_HEADER "#version 330 core\nlayout(location = 0) in vec2 a_Position;\nout vec2 v_Clip;\n"
#define FLARE_FRAGMENT_HEADER "#version 330 core\nin vec2 v_Clip;\nout vec4 flare_pixel;\n#define FLARE_OUT flare_pixel\n"
#define FLARE_POSITION "a_Position"
#elif defined(OPENGL_ES)
#define FLARE_VERTEX_HEADER "attribute vec2 a_Position;\nvarying vec2 v_Clip;\n"
#define FLARE_FRAGMENT_HEADER "#ifdef GL_FRAGMENT_PRECISION_HIGH\nprecision highp float;\n#else\nprecision mediump float;\n#endif\nvarying vec2 v_Clip;\n#define FLARE_OUT gl_FragColor\n"
#define FLARE_POSITION "a_Position"
#else
#define FLARE_VERTEX_HEADER "#version 120\nvarying vec2 v_Clip;\n"
#define FLARE_FRAGMENT_HEADER "#version 120\nvarying vec2 v_Clip;\n#define FLARE_OUT gl_FragColor\n"
#define FLARE_POSITION "gl_Vertex.xy"
#endif

static const char* flare_vertex_shader = FLARE_VERTEX_HEADER
        "void main() {\n"
        "    v_Clip = " FLARE_POSITION ";\n"
        "    gl_Position = vec4(v_Clip, 0.0, 1.0);\n"
        "}\n";

/* Same profile as the sun's lens flare in main.c, in the light's own colour:
   the core is exp(-dist*40), then the five ghosts at 0.125, 0.25, 0.375, 0.55
   and -0.0875 of the axis toward the screen centre. flareScale divides every
   distance so the whole flare fits a lamp. */
static const char* flare_fragment_shader = FLARE_FRAGMENT_HEADER
        "uniform vec2 flarePos;\n"
        "uniform vec3 flareColor;\n"
        "uniform float flareStrength;\n"
        "uniform float flareScale;\n"
        "void main() {\n"
        "    vec2 uv = v_Clip * 0.5 + 0.5;\n"
        "    vec2 p = (uv - flarePos) / flareScale;\n"
        "    float dist = length(p);\n"
        "    vec3 flare = flareColor * exp(-dist * 40.0) * 0.75;\n"
        "    vec2 axis = vec2(0.5) - flarePos;\n"
        "    float axisLen = length(axis);\n"
        "    if (axisLen > 0.001) {\n"
        "        axis /= axisLen;\n"
        "        flare += flareColor * exp(-length(p - axis * 0.125) * 120.0) * 0.30;\n"
        "        flare += flareColor * exp(-length(p - axis * 0.25) * 100.0) * 0.25;\n"
        "        flare += flareColor * exp(-length(p - axis * 0.375) * 80.0) * 0.20;\n"
        "        flare += flareColor * exp(-length(p - axis * 0.55) * 72.0) * 0.175;\n"
        "        flare += flareColor * exp(-length(p + axis * 0.0875) * 160.0) * 0.15;\n"
        "    }\n"
        "    FLARE_OUT = vec4(flare * flareStrength, 1.0);\n"
        "}\n";

/* Compiled once, like the sun's flare shader. Returns 0 when this context has
   no GLSL (the sun's lens flare is absent there too, so nothing is lost). */
static unsigned int glare_flare_shader(void) {
    if(flare_program) return flare_program;
    if(flare_compile_attempts >= FLARE_COMPILE_ATTEMPTS) return 0;
    ++flare_compile_attempts;
    int program = glx_shader(flare_vertex_shader, flare_fragment_shader);
    if(program <= 0) return 0;
    flare_program = (unsigned int)program;
    flare_uni_pos = glx_uniform_location(flare_program, "flarePos");
    flare_uni_color = glx_uniform_location(flare_program, "flareColor");
    flare_uni_strength = glx_uniform_location(flare_program, "flareStrength");
    flare_uni_scale = glx_uniform_location(flare_program, "flareScale");
    return flare_program;
}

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
    float amount[FLASHLIGHT_PLAYERS];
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
                /* The ghosts run from the lamp toward the screen centre, so a
                   lamp just off screen can still throw part of its flare in. */
                float margin_x = sw * 0.5F, margin_y = sh * 0.5F;
                if(project_point(pos[0], pos[1], pos[2], &sx, &sy)
                   && sx >= -margin_x && sx <= sw + margin_x
                   && sy >= -margin_y && sy <= sh + margin_y) {
                    target = 1.0F;
                    int slot = count++;
                    visible[slot] = i;
                    px[slot] = sx; py[slot] = sy;
                    float strength = sqrtf(fmaxf(glow, 0.0F));
                    amount[slot] = fminf(strength, 1.0F);
                    float r = beam.red / 255.0F, g = beam.green / 255.0F, b = beam.blue / 255.0F;
                    /* Normalise the hue to full brightness so the flare keeps
                       the lamp's colour and intensity is brightness alone. */
                    float peak = fmaxf(r, fmaxf(g, b));
                    if(peak > 0.001F) { r /= peak; g /= peak; b /= peak; }
                    cr[slot] = r; cg[slot] = g; cb[slot] = b;
                }
            }
        }
        if(target > glare_fade[i]) glare_fade[i] += fade_step;
        else glare_fade[i] -= fade_step;
        if(glare_fade[i] < 0.0F) glare_fade[i] = 0.0F;
        if(glare_fade[i] > 1.0F) glare_fade[i] = 1.0F;
    }
    if(!count) return;
    if(!glare_flare_shader()) return;

    /* Keep the strongest lamps only: each one is a full-screen pass. */
    for(int a = 1; a < count; a++) {
        int i = a;
        while(i > 0 && amount[i] * glare_fade[visible[i]] > amount[i - 1] * glare_fade[visible[i - 1]]) {
            int tv = visible[i]; visible[i] = visible[i - 1]; visible[i - 1] = tv;
            float tp = px[i]; px[i] = px[i - 1]; px[i - 1] = tp;
            float tq = py[i]; py[i] = py[i - 1]; py[i - 1] = tq;
            float ta = amount[i]; amount[i] = amount[i - 1]; amount[i - 1] = ta;
            float tr = cr[i]; cr[i] = cr[i - 1]; cr[i - 1] = tr;
            float tg = cg[i]; cg[i] = cg[i - 1]; cg[i - 1] = tg;
            float tb = cb[i]; cb[i] = cb[i - 1]; cb[i - 1] = tb;
            i--;
        }
    }
    if(count > FLARE_MAX) count = FLARE_MAX;

    mat4 saved_view, saved_proj, saved_model;
    matrix_load(saved_view, matrix_view);
    matrix_load(saved_proj, matrix_projection);
    matrix_load(saved_model, matrix_model);
    matrix_identity(matrix_view);
    matrix_identity(matrix_model);
    matrix_identity(matrix_projection);
    matrix_upload();
    matrix_upload_p();

    GLboolean depth_was_on = glIsEnabled(GL_DEPTH_TEST);
    GLboolean blend_was_on = glIsEnabled(GL_BLEND);
    GLboolean cull_was_on = glIsEnabled(GL_CULL_FACE);
    GLboolean scissor_was_on = glIsEnabled(GL_SCISSOR_TEST);
    GLint src_rgb = GL_ONE, dst_rgb = GL_ZERO, src_a = GL_ONE, dst_a = GL_ZERO;
    glGetIntegerv(GL_BLEND_SRC_RGB, &src_rgb);
    glGetIntegerv(GL_BLEND_DST_RGB, &dst_rgb);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &src_a);
    glGetIntegerv(GL_BLEND_DST_ALPHA, &dst_a);
    GLint previous_program = (GLint)glx_current_program();
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);

    glx_use_program(flare_program);
    glUniform1f(flare_uni_scale, FLARE_SCALE);
    for(int s = 0; s < count; s++) {
        float fade = glare_fade[visible[s]];
        float strength = amount[s] * fade;
        if(!(strength > 0.001F)) continue;
        glUniform2f(flare_uni_pos, px[s] / sw, py[s] / sh);
        glUniform3f(flare_uni_color, cr[s], cg[s], cb[s]);
        glUniform1f(flare_uni_strength, strength);
#ifdef GLX_PROGRAMMABLE
        glx_draw_screen_quad();
#else
        glx_client_state_invalidate();
        glBegin(GL_TRIANGLES);
        glVertex2f(-1.0F, -1.0F); glVertex2f(1.0F, -1.0F); glVertex2f(1.0F, 1.0F);
        glVertex2f(-1.0F, -1.0F); glVertex2f(1.0F, 1.0F); glVertex2f(-1.0F, 1.0F);
        glEnd();
#endif
    }
    glx_use_program(previous_program);
    glBlendFuncSeparate((GLenum)src_rgb, (GLenum)dst_rgb, (GLenum)src_a, (GLenum)dst_a);
    if(blend_was_on) glEnable(GL_BLEND); else glDisable(GL_BLEND);
    if(depth_was_on) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
    if(cull_was_on) glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE);
    if(scissor_was_on) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);

    matrix_load(matrix_view, saved_view);
    matrix_load(matrix_projection, saved_proj);
    matrix_load(matrix_model, saved_model);
    matrix_upload();
    matrix_upload_p();
}
