/* Camera-oriented, purely visual sky. It never changes the map or fog state. */
#include <math.h>
#include "common.h"
#include "config.h"
#include "camera.h"
#include "glx.h"
#include "lighting.h"
#include "map.h"
#include "matrix.h"
#include "window.h"
#include "texture.h"
#include "tesselator.h"
#include "sound.h"
#include "sky.h"

static GLuint sky_program;
/* Compiling is retried a few times. The old code latched "attempted" before
   the compile result was known, so one transient failure (driver hiccup,
   context loss) removed the sky for the rest of the session. */
#define SKY_COMPILE_ATTEMPTS 3
static int sky_compile_attempts;

/* ── Weather lightning ────────────────────────────────────────────────── */
static float lightning_flash = 0.0F;
static float lightning_timer = 5.0F;
static uint32_t lightning_rng = 0x6C8E9CF5u;
#define LIGHTNING_BOLT_POINTS 12
#define LIGHTNING_BRANCH_POINTS 4
static float lightning_points[LIGHTNING_BOLT_POINTS][3];
static float lightning_branches[2][LIGHTNING_BRANCH_POINTS][3];
static float lightning_branch_origin[2][3];
static float lightning_mid[3];
static int lightning_has_bolt;
static struct tesselator lightning_tess;
static int lightning_tess_ready;

static uint32_t lightning_rand(void) {
        lightning_rng ^= lightning_rng << 13;
        lightning_rng ^= lightning_rng >> 17;
        lightning_rng ^= lightning_rng << 5;
        return lightning_rng;
}
static float lightning_randf(void) {
        return (float)(lightning_rand() & 0xFFFFFFu) / 16777216.0F;
}
static int lightning_weather_active(void) {
        return settings.sky_clouds && settings.sky_cloud_coverage > 0.01F
                && (settings.rain || settings.snow_storm || settings.dust_storm);
}
static void lightning_trigger_bolt(void) {
        if(map_size_x <= 0 || map_size_z <= 0) {
                lightning_has_bolt = 0;
                return;
        }
        int sky_arc = (int)(lightning_rand() % 100u) < 45;
        float cx = 0.0F, cy = 0.0F, cz = 0.0F;
        if(sky_arc) {
                /* Cloud-to-cloud discharge: jagged horizontal streak across
                   the cloud layer with branching forks instead of a ground hit. */
                float ang = lightning_randf() * 6.2831853F;
                float dist = 22.0F + lightning_randf() * 28.0F;
                cx = camera_x + cosf(ang) * dist;
                cz = camera_z + sinf(ang) * dist;
                cy = 104.0F + lightning_randf() * 16.0F;
                cx = fmaxf(4.0F, fminf((float)map_size_x - 4.0F, cx));
                cz = fmaxf(4.0F, fminf((float)map_size_z - 4.0F, cz));
                float dir_ang = lightning_randf() * 6.2831853F;
                float length = 34.0F + lightning_randf() * 32.0F;
                float dx = cosf(dir_ang), dz = sinf(dir_ang);
                for(int i = 0; i < LIGHTNING_BOLT_POINTS; i++) {
                        float t = (float)i / (float)(LIGHTNING_BOLT_POINTS - 1);
                        float jitter_x = (i == 0 ? 0.0F : (lightning_randf() - 0.5F) * 5.0F);
                        float jitter_z = (i == 0 ? 0.0F : (lightning_randf() - 0.5F) * 5.0F);
                        float jitter_y = (i == 0 ? 0.0F : (lightning_randf() - 0.5F) * 3.5F);
                        lightning_points[i][0] = fmaxf(1.0F, fminf((float)map_size_x - 1.0F,
                                cx + dx * length * t + jitter_x));
                        lightning_points[i][1] = fmaxf(96.0F, fminf(124.0F, cy + jitter_y));
                        lightning_points[i][2] = fmaxf(1.0F, fminf((float)map_size_z - 1.0F,
                                cz + dz * length * t + jitter_z));
                }
                for(int b = 0; b < 2; b++) {
                        int anchor = 3 + b * 4;
                        lightning_branch_origin[b][0] = lightning_points[anchor][0];
                        lightning_branch_origin[b][1] = lightning_points[anchor][1];
                        lightning_branch_origin[b][2] = lightning_points[anchor][2];
                        float bx = lightning_points[anchor][0];
                        float by = lightning_points[anchor][1];
                        float bz = lightning_points[anchor][2];
                        float bang = dir_ang + ((b & 1) ? 1.0F : -1.0F) * (0.45F + lightning_randf() * 0.55F);
                        for(int j = 0; j < LIGHTNING_BRANCH_POINTS; j++) {
                                float step = 3.0F + lightning_randf() * 4.5F;
                                bx += cosf(bang) * step;
                                bz += sinf(bang) * step;
                                by += (lightning_randf() - 0.45F) * 3.0F;
                                lightning_branches[b][j][0] = fmaxf(1.0F, fminf((float)map_size_x - 1.0F, bx));
                                lightning_branches[b][j][1] = fmaxf(94.0F, fminf(126.0F, by));
                                lightning_branches[b][j][2] = fmaxf(1.0F, fminf((float)map_size_z - 1.0F, bz));
                        }
                }
        } else {
                /* Classic cloud-to-ground strike. */
                float ang = lightning_randf() * 6.2831853F;
                float dist = 18.0F + lightning_randf() * 34.0F;
                float gx = camera_x + cosf(ang) * dist;
                float gz = camera_z + sinf(ang) * dist;
                gx = fmaxf(2.0F, fminf((float)map_size_x - 2.0F, gx));
                gz = fmaxf(2.0F, fminf((float)map_size_z - 2.0F, gz));
                float top_y = 112.0F;
                float ground_y = (float)map_height_at((int)gx, (int)gz) + 1.0F;
                if(ground_y > top_y - 10.0F)
                        ground_y = top_y - 10.0F;
                cx = gx; cz = gz;
                for(int i = 0; i < LIGHTNING_BOLT_POINTS; i++) {
                        float t = (float)i / (float)(LIGHTNING_BOLT_POINTS - 1);
                        if(i > 0 && i < LIGHTNING_BOLT_POINTS - 1) {
                                cx += (lightning_randf() - 0.5F) * 4.5F;
                                cz += (lightning_randf() - 0.5F) * 4.5F;
                                cx = fmaxf(1.0F, fminf((float)map_size_x - 1.0F, cx));
                                cz = fmaxf(1.0F, fminf((float)map_size_z - 1.0F, cz));
                        }
                        lightning_points[i][0] = cx;
                        lightning_points[i][1] = top_y + (ground_y - top_y) * t;
                        lightning_points[i][2] = cz;
                }
                for(int b = 0; b < 2; b++) {
                        int anchor = 4 + b * 3;
                        lightning_branch_origin[b][0] = lightning_points[anchor][0];
                        lightning_branch_origin[b][1] = lightning_points[anchor][1];
                        lightning_branch_origin[b][2] = lightning_points[anchor][2];
                        float bx = lightning_points[anchor][0];
                        float by = lightning_points[anchor][1];
                        float bz = lightning_points[anchor][2];
                        float sign = (b & 1) ? 1.0F : -1.0F;
                        for(int j = 0; j < LIGHTNING_BRANCH_POINTS; j++) {
                                bx += sign * (1.0F + lightning_randf() * 2.0F);
                                bz += (lightning_randf() - 0.5F) * 3.0F;
                                by -= 3.5F + lightning_randf() * 2.0F;
                                lightning_branches[b][j][0] = fmaxf(1.0F, fminf((float)map_size_x - 1.0F, bx));
                                lightning_branches[b][j][1] = fmaxf(ground_y, by);
                                lightning_branches[b][j][2] = fmaxf(1.0F, fminf((float)map_size_z - 1.0F, bz));
                        }
                }
        }
        int mid = LIGHTNING_BOLT_POINTS / 2;
        lightning_mid[0] = lightning_points[mid][0];
        lightning_mid[1] = lightning_points[mid][1];
        lightning_mid[2] = lightning_points[mid][2];
        lightning_has_bolt = 1;
        int sound_idx = (int)(lightning_rand() % 4u);
        sound_create(SOUND_LOCAL, &sound_lightning[sound_idx], 0.0F, 0.0F, 0.0F);
}
void lightning_update(float dt) {
        if(dt <= 0.0F)
                return;
        if(lightning_flash > 0.0F) {
                lightning_flash -= dt * 3.2F;
                if(lightning_flash < 0.0F)
                        lightning_flash = 0.0F;
        }
        if(lightning_flash > 0.02F && lightning_has_bolt) {
                lighting_submit_point(lightning_mid[0], lightning_mid[1], lightning_mid[2],
                                      0.72F, 0.82F, 1.0F, 70.0F, 7.0F * lightning_flash);
        }
        if(!lightning_weather_active()) {
                lightning_timer = 2.5F + lightning_randf() * 4.0F;
                return;
        }
        lightning_timer -= dt;
        if(lightning_timer <= 0.0F) {
                lightning_flash = 1.0F;
                lightning_trigger_bolt();
                lightning_timer = 4.0F + lightning_randf() * 9.0F;
        }
}

float lightning_flash_intensity(void) {
        return lightning_flash;
}

static void lightning_add_cube(struct tesselator* tess, float x, float y, float z,
                               float side, unsigned int color, float alpha) {
        float bx = x - side * 0.5F, by = y - side * 0.5F, bz = z - side * 0.5F;
        static const float shade[6] = {0.82F, 0.94F, 0.72F, 1.0F, 0.86F, 0.96F};
        for(int f = 0; f < 6; f++) {
                int r = (int)((float)((color >> 0) & 0xFF) * shade[f]);
                int g = (int)((float)((color >> 8) & 0xFF) * shade[f]);
                int b = (int)((float)((color >> 16) & 0xFF) * shade[f]);
                unsigned int c = (unsigned int)r | ((unsigned int)g << 8) | ((unsigned int)b << 16)
                        | ((unsigned int)(fmaxf(0.0F, fminf(1.0F, alpha)) * 255.0F) << 24);
                tesselator_set_color(tess, c);
                tesselator_addf_cube_face(tess, (enum tesselator_cube_face)f, bx, by, bz, side);
        }
}

static void lightning_add_segment(struct tesselator* tess,
                                  const float* a, const float* b, float side, float alpha) {
        float dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2];
        float len = sqrtf(dx * dx + dy * dy + dz * dz);
        if(len < 0.01F)
                return;
        int steps = (int)ceilf(len / 0.85F);
        if(steps < 1) steps = 1;
        if(steps > 48) steps = 48;
        for(int i = 0; i <= steps; i++) {
                float t = (float)i / (float)steps;
                float s = side * (0.75F + 0.35F * sinf((float)i * 2.3F));
                lightning_add_cube(tess, a[0] + dx * t, a[1] + dy * t, a[2] + dz * t,
                                   s, rgb(205, 225, 255), alpha);
        }
}

void lightning_render_3d(void) {
        if(lightning_flash <= 0.02F || !lightning_has_bolt)
                return;
        if(!lightning_tess_ready) {
                tesselator_create(&lightning_tess, VERTEX_FLOAT, 0, 0);
                lightning_tess_ready = 1;
        }
        tesselator_clear(&lightning_tess);
        float alpha = fminf(1.0F, lightning_flash * 1.6F);
        for(int i = 1; i < LIGHTNING_BOLT_POINTS; i++)
                lightning_add_segment(&lightning_tess, lightning_points[i - 1], lightning_points[i],
                                      0.72F, alpha);
        for(int b = 0; b < 2; b++) {
                lightning_add_segment(&lightning_tess, lightning_branch_origin[b], lightning_branches[b][0],
                                      0.48F, alpha);
                for(int j = 1; j < LIGHTNING_BRANCH_POINTS; j++)
                        lightning_add_segment(&lightning_tess, lightning_branches[b][j - 1],
                                              lightning_branches[b][j], 0.42F, alpha);
        }
        if(lightning_tess.quad_count == 0)
                return;

        GLboolean depth_was = glIsEnabled(GL_DEPTH_TEST);
        GLboolean cull_was = glIsEnabled(GL_CULL_FACE);
        GLboolean blend_was = glIsEnabled(GL_BLEND);
        GLboolean depth_mask_was = GL_TRUE;
        glGetBooleanv(GL_DEPTH_WRITEMASK, &depth_mask_was);
        GLint blend_src_rgb = GL_ONE, blend_dst_rgb = GL_ZERO;
        GLint blend_src_a = GL_ONE, blend_dst_a = GL_ZERO;
        glGetIntegerv(GL_BLEND_SRC_RGB, &blend_src_rgb);
        glGetIntegerv(GL_BLEND_DST_RGB, &blend_dst_rgb);
        glGetIntegerv(GL_BLEND_SRC_ALPHA, &blend_src_a);
        glGetIntegerv(GL_BLEND_DST_ALPHA, &blend_dst_a);
        matrix_push(matrix_model);
        matrix_identity(matrix_model);
        matrix_upload();
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        /* Additive transparent geometry must not write depth, or it
           depth-rejects later transparent passes drawn over it. */
        glDepthMask(GL_FALSE);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE);
#ifndef OPENGL_CORE
#if !defined(OPENGL_ES)
        glDisable(GL_TEXTURE_2D);
        glDisable(GL_LIGHTING);
#endif
#endif
#ifdef GLX_PROGRAMMABLE
        glx_set_team_color(1.0F, 1.0F, 1.0F);
#endif
        tesselator_draw(&lightning_tess, 1);
        glBlendFuncSeparate((GLenum)blend_src_rgb, (GLenum)blend_dst_rgb,
                            (GLenum)blend_src_a, (GLenum)blend_dst_a);
        if(!blend_was) glDisable(GL_BLEND);
        if(depth_was) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
        if(cull_was) glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE);
        glDepthMask(depth_mask_was);
        matrix_pop(matrix_model);
        matrix_upload();
}

static void cloud_weather_color(float out[3]) {
        if(settings.dust_storm) {
                out[0] = 0.80F; out[1] = 0.64F; out[2] = 0.42F;
        } else if(settings.snow_storm) {
                out[0] = 0.60F; out[1] = 0.70F; out[2] = 0.84F;
        } else if(settings.snow) {
                out[0] = 0.78F; out[1] = 0.85F; out[2] = 0.95F;
        } else if(settings.rain) {
                out[0] = 0.36F; out[1] = 0.40F; out[2] = 0.47F;
        } else {
                out[0] = 0.85F; out[1] = 0.88F; out[2] = 0.92F;
        }
}

#if defined(OPENGL_CORE)
#define SKY_VERTEX_HEADER "#version 330 core\nlayout(location = 0) in vec2 a_Position;\nout vec2 v_Clip;\n"
#define SKY_FRAGMENT_HEADER "#version 330 core\nin vec2 v_Clip;\nout vec4 sky_color;\n#define SKY_OUT sky_color\n"
#define SKY_POSITION "a_Position"
#elif defined(OPENGL_ES)
#define SKY_VERTEX_HEADER "attribute vec2 a_Position;\nvarying vec2 v_Clip;\n"
#define SKY_FRAGMENT_HEADER "#ifdef GL_FRAGMENT_PRECISION_HIGH\nprecision highp float;\n#else\nprecision mediump float;\n#endif\nvarying vec2 v_Clip;\n#define SKY_OUT gl_FragColor\n"
#define SKY_POSITION "a_Position"
#else
#define SKY_VERTEX_HEADER "#version 120\nvarying vec2 v_Clip;\n"
#define SKY_FRAGMENT_HEADER "#version 120\nvarying vec2 v_Clip;\n#define SKY_OUT gl_FragColor\n"
#define SKY_POSITION "gl_Vertex.xy"
#endif

static const char* sky_vertex_shader = SKY_VERTEX_HEADER
        "void main() { v_Clip = " SKY_POSITION "; gl_Position = vec4(v_Clip, 0.0, 1.0); }\n";

static const char* sky_fragment_shader = SKY_FRAGMENT_HEADER
        "uniform mat4 u_InverseProjection;\n"
        "uniform mat4 u_InverseView;\n"
        "uniform vec3 u_FogColor;\n"
        "uniform float u_Daylight;\n"
        "uniform vec3 u_SunDirection;\n"
        "uniform float u_Gradient;\n"
        "uniform float u_CloudCoverage;\n"
        "uniform float u_CloudOffset;\n"
        "uniform vec3 u_CloudColor;\n"
        "uniform float u_Lightning;\n"
        "float hash2(vec2 p) {\n"
        "    vec3 q = fract(vec3(mod(p, 256.0).xyx) * 0.1031);\n"
        "    q += dot(q, q.yzx + 33.33);\n"
        "    return fract((q.x + q.y) * q.z);\n"
        "}\n"
        "float noise2(vec2 p) {\n"
        "    vec2 i = floor(p), f = fract(p); f = f * f * (3.0 - 2.0 * f);\n"
        "    return mix(mix(hash2(i), hash2(i + vec2(1.0, 0.0)), f.x),\n"
        "               mix(hash2(i + vec2(0.0, 1.0)), hash2(i + vec2(1.0, 1.0)), f.x), f.y);\n"
        "}\n"
        "void main() {\n"
        "    vec4 eye = u_InverseProjection * vec4(v_Clip, -1.0, 1.0);\n"
        "    vec3 ray = normalize((u_InverseView * vec4(eye.xyz, 0.0)).xyz);\n"
        "    float height = smoothstep(0.0, 0.85, max(ray.y, 0.0));\n"
        "    vec3 zenith = mix(u_FogColor, vec3(0.18, 0.28, 0.55) * u_Daylight, u_Gradient);\n"
        "    vec3 color = mix(u_FogColor, zenith, height);\n"
        "    float sun_glow = pow(max(dot(ray, normalize(u_SunDirection)), 0.0), 32.0);\n"
        "    color += vec3(1.0, 0.85, 0.65) * sun_glow * height * u_Daylight * u_Gradient * 0.12;\n"
        /* March through a finite cloud layer instead of projecting a flat
           texture onto the sky. Occupancy is constant within 8-unit cubes;
           density blending softens their edges and gives the layer depth. */
        "    float cloud_opacity = 0.0;\n"
        "    vec3 cloud_light = vec3(0.0);\n"
        "    if(u_CloudCoverage > 0.0 && abs(ray.y) > 0.001) {\n"
        "        vec3 camera = u_InverseView[3].xyz;\n"
        "        float t1 = (96.0 - camera.y) / ray.y;\n"
        "        float t2 = (128.0 - camera.y) / ray.y;\n"
        "        float start = max(min(t1, t2), 0.0);\n"
        "        float end = min(max(t1, t2), 320.0);\n"
        "        if(end > start && start < 320.0) {\n"
        "            float step_len = (end - start) / 24.0;\n"
        "            for(int i = 0; i < 24; ++i) {\n"
        "                float distance = start + (float(i) + 0.5) * step_len;\n"
        "                vec3 p = camera + ray * distance;\n"
        "                p.x += u_CloudOffset * 8.0;\n"
        "                vec3 voxel = floor(p / 8.0);\n"
        "                float shape = noise2((voxel.xz + 0.5) * 0.20);\n"
        "                float layer = abs((voxel.y + 0.5) * 8.0 - 112.0) / 16.0;\n"
        "                float threshold = mix(0.85, 0.48, u_CloudCoverage) + layer * 0.17;\n"
        "                float density = smoothstep(threshold - 0.035, threshold + 0.065, shape);\n"
        "                density *= 1.0 - smoothstep(220.0, 320.0, distance);\n"
        "                float amount = (1.0 - exp(-density * step_len * 0.12)) * (1.0 - cloud_opacity);\n"
        "                float light = mix(0.68, 1.05, clamp((p.y - 96.0) / 32.0, 0.0, 1.0));\n"
        "                vec3 tint = mix(u_FogColor, u_CloudColor * u_Daylight, 0.65);\n"
        "                cloud_light += amount * tint * light;\n"
        "                cloud_opacity += amount;\n"
        "                if(cloud_opacity > 0.98) break;\n"
        "            }\n"
        "        }\n"
        "    }\n"
        "    color = color * (1.0 - cloud_opacity) + cloud_light;\n"
        "    color += vec3(0.55, 0.65, 0.85) * u_Lightning * (0.35 + 0.65 * max(ray.y, 0.0));\n"
        /* The sky alpha carries sun visibility to the flare pass. No depth
           buffer writes: world geometry remains in front of the sky. */
        "    SKY_OUT = vec4(color, 1.0 - cloud_opacity);\n"
        "}\n";

bool sky_render(void) {
#ifdef OPENGL_ES
        if(gles_version < 2)
                return false;
#else
        if(!glx_version)
                return false;
#endif
#ifdef GLX_PROGRAMMABLE
        if(!glx_default_shader_program())
                return false;
#endif
        if(!sky_program && sky_compile_attempts < SKY_COMPILE_ATTEMPTS) {
                ++sky_compile_attempts;
                sky_program = (GLuint)glx_shader(sky_vertex_shader, sky_fragment_shader);
        }
        if(!sky_program)
                return false;

        mat4 inverse_projection, inverse_view;
        glmc_mat4_inv(matrix_projection, inverse_projection);
        glmc_mat4_inv(matrix_view, inverse_view);
        float fog[3];
        fog_color_render(fog);
        glx_batch2d_flush();
        GLint previous_program = (GLint)glx_current_program();
        GLboolean depth_enabled = glIsEnabled(GL_DEPTH_TEST);
        GLboolean blend_enabled = glIsEnabled(GL_BLEND);
        GLboolean cull_enabled = glIsEnabled(GL_CULL_FACE);
        GLboolean depth_mask;
        glGetBooleanv(GL_DEPTH_WRITEMASK, &depth_mask);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_BLEND);
        glDisable(GL_CULL_FACE);
        glDepthMask(GL_FALSE);
        glx_use_program(sky_program);
        glUniformMatrix4fv(glx_uniform_location(sky_program, "u_InverseProjection"), 1, GL_FALSE, (float*)inverse_projection);
        glUniformMatrix4fv(glx_uniform_location(sky_program, "u_InverseView"), 1, GL_FALSE, (float*)inverse_view);
        glUniform3f(glx_uniform_location(sky_program, "u_FogColor"), fog[0], fog[1], fog[2]);
        glUniform1f(glx_uniform_location(sky_program, "u_Daylight"), lighting_sunlight_scale());
        glUniform3f(glx_uniform_location(sky_program, "u_SunDirection"), sun_dir[0], sun_dir[1], sun_dir[2]);
        glUniform1f(glx_uniform_location(sky_program, "u_Gradient"), settings.sky_gradient ? settings.sky_gradient_intensity : 0.0F);
        glUniform1f(glx_uniform_location(sky_program, "u_CloudCoverage"), settings.sky_clouds ? settings.sky_cloud_coverage : 0.0F);
        glUniform1f(glx_uniform_location(sky_program, "u_CloudOffset"), (float)fmod(window_time() * 0.05, 1280.0));
        float cloud_color[3];
        cloud_weather_color(cloud_color);
        glUniform3f(glx_uniform_location(sky_program, "u_CloudColor"), cloud_color[0], cloud_color[1], cloud_color[2]);
        glUniform1f(glx_uniform_location(sky_program, "u_Lightning"), lightning_flash);
#ifdef GLX_PROGRAMMABLE
        glx_draw_screen_quad();
#else
        glx_client_state_invalidate();
        glBegin(GL_TRIANGLES);
        glVertex2f(-1.0F, -1.0F); glVertex2f(1.0F, -1.0F); glVertex2f(1.0F, 1.0F);
        glVertex2f(-1.0F, -1.0F); glVertex2f(1.0F, 1.0F); glVertex2f(-1.0F, 1.0F);
        glEnd();
#endif
        glx_use_program((GLuint)previous_program);
        glDepthMask(depth_mask);
        if(depth_enabled) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
        if(blend_enabled) glEnable(GL_BLEND); else glDisable(GL_BLEND);
        if(cull_enabled) glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE);
        return true;
}

void sky_deinit(void) {
        if(sky_program)
                glx_delete_program(sky_program);
        sky_program = 0;
        sky_compile_attempts = 0;
        lightning_flash = 0.0F;
        lightning_has_bolt = 0;
        if(lightning_tess_ready) {
                tesselator_free(&lightning_tess);
                lightning_tess_ready = 0;
        }
}
