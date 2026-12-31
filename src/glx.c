
/*
        Copyright (c) 2017-2020 ByteBit

        This file is part of KyroSpades.

        KyroSpades is free software: you can redistribute it and/or modify
        it under the terms of the GNU General Public License as published by
        the Free Software Foundation, either version 3 of the License, or
        (at your option) any later version.

        KyroSpades is distributed in the hope that it will be useful,
        but WITHOUT ANY WARRANTY; without even the implied warranty of
        MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
        GNU General Public License for more details.

        You should have received a copy of the GNU General Public License
        along with KyroSpades.  If not, see <http://www.gnu.org/licenses/>.
*/

#include <stdlib.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#ifdef OPENGL_ES
#include <dlfcn.h>
#endif

#include "common.h"
#include "camera.h"
#include "config.h"
#include "lighting.h"
#include "map.h"
#include "matrix.h"
#include "texture.h"
#include "glx.h"

int glx_version = 0;

/* Per-frame GL work counters (see glx.h). Plain increments: all GL calls are
   issued from the main thread. */
struct glx_frame_stats glx_stats;

void glx_frame_stats_reset(void) {
	memset(&glx_stats, 0, sizeof(glx_stats));
	/* A boundary flush belongs to the new frame, not neither frame. */
	glx_batch2d_flush();
}

void glx_frame_stats_get(struct glx_frame_stats* out) {
	if(out)
		*out = glx_stats;
}
int glx_fog = 0;
int glx_context_version_major = 0;
int glx_context_version_minor = 0;
int gles_version = 0;
float gles_current_color[4] = {1.0F, 1.0F, 1.0F, 1.0F};
static float requested_line_width = 1.0F;

/* ── Tracked shader-program state ──────────────────────────────────────── */

#define GLX_UNIFORM_CACHE_CAPACITY 512U
#define GLX_UNIFORM_NAME_CAPACITY 48U

struct glx_uniform_cache_entry {
        GLuint program;
        uint32_t hash;
        GLint location;
        char name[GLX_UNIFORM_NAME_CAPACITY];
};

static GLuint glx_bound_program = 0;
static struct glx_uniform_cache_entry glx_uniform_cache[GLX_UNIFORM_CACHE_CAPACITY];

static void glx_program_state_reset(void) {
        glx_bound_program = 0;
        memset(glx_uniform_cache, 0, sizeof(glx_uniform_cache));
}

static uint32_t glx_uniform_hash(GLuint program, const char* name, size_t* length) {
        uint32_t hash = 2166136261U ^ (uint32_t)program;
        const unsigned char* start = (const unsigned char*)name;
        const unsigned char* cursor = start;
        while(*cursor) {
                hash ^= *cursor++;
                hash *= 16777619U;
        }
        *length = (size_t)(cursor - start);
        return hash;
}

void glx_use_program(unsigned int program) {
        if(glx_bound_program == (GLuint)program)
                return;
        /* Anything still queued was recorded for the previous program. */
        glx_batch2d_flush();
        glUseProgram((GLuint)program);
        glx_bound_program = (GLuint)program;
}

unsigned int glx_current_program(void) {
        return (unsigned int)glx_bound_program;
}

int glx_uniform_location(unsigned int program, const char* name) {
        GLuint object = (GLuint)program;
        size_t name_length;
        uint32_t hash;
        if(!object || !name)
                return -1;

        hash = glx_uniform_hash(object, name, &name_length);
        if(name_length >= GLX_UNIFORM_NAME_CAPACITY)
                return glGetUniformLocation(object, name);

        /* Bounded direct-mapped cache: deleted entries cannot break probes,
           and a full table replaces collisions instead of scanning forever. */
        struct glx_uniform_cache_entry* entry = &glx_uniform_cache[hash % GLX_UNIFORM_CACHE_CAPACITY];
        if(entry->program == object && entry->hash == hash && strcmp(entry->name, name) == 0)
                return entry->location;
        GLint location = glGetUniformLocation(object, name);
        entry->program = object;
        entry->hash = hash;
        entry->location = location;
        memcpy(entry->name, name, name_length + 1U);
        return location;
}

void glx_delete_program(unsigned int program) {
        GLuint object = (GLuint)program;
        if(!object)
                return;

        if(glx_bound_program == object)
                glx_use_program(0);
        for(size_t i = 0; i < GLX_UNIFORM_CACHE_CAPACITY; i++) {
                if(glx_uniform_cache[i].program == object) {
                        glx_uniform_cache[i].program = 0;
                        glx_uniform_cache[i].hash = 0;
                        glx_uniform_cache[i].name[0] = '\0';
                }
        }
        glDeleteProgram(object);
}

/* ── Programmable default shader ───────────────────────────────────────── */

#ifdef GLX_PROGRAMMABLE
static GLuint default_shader = 0;
static float default_team_color[3] = {1.0F, 1.0F, 1.0F};
/* Default-shader setter state kept across program switches. A request made
   while another program is bound used to be dropped on the floor, so the value
   the caller asked for never reached the shader it would have drawn with. The
   requested value is now remembered and re-applied the next time the default
   shader is bound. */
static float glx_shader_texcoord_scale = 1.0F;
static float glx_shader_alpha_cutoff = 0.0F;
static float glx_shader_light_scale = 1.0F;
static bool glx_shader_alpha_test_enabled = false;
static float glx_shader_alpha_test_threshold = 0.0F;
/* Program the values above were last written to. 0 means "not on the default
   shader", which is what makes the re-apply happen exactly once per transition
   instead of on every per-draw glx_use_default_shader() call. */
static GLuint glx_shader_setters_applied_to = 0;
static GLint loc_u_MVP = -1;
static GLint loc_u_Color = -1;
static GLint loc_u_HasVertexColor = -1;
static GLint loc_u_TextureEnabled = -1;
static GLint loc_u_Texture = -1;
static GLint loc_u_TexCoordScale = -1;
static GLint loc_u_TeamColor = -1;
static GLint loc_u_Model = -1;
static GLint loc_u_Camera = -1;
static GLint loc_u_FogDist = -1;
static GLint loc_u_FogColor = -1;
static GLint loc_u_LightingEnabled = -1;
static GLint loc_u_AlphaCutoff = -1;
static GLint loc_u_LightScale = -1;
static GLuint quad_vbo = 0;
static GLuint line_quad_vbo = 0;
#ifdef OPENGL_CORE
static GLuint default_vao = 0;
static GLuint quad_vao = 0;
#endif

static bool glx_programmable_active(void) {
#ifdef OPENGL_ES
        return gles_version >= 2;
#else
        return glx_version != 0;
#endif
}

static const char* default_vs =
        "attribute vec4 a_Position;\n"
        "attribute vec4 a_Color;\n"
        "attribute vec2 a_TexCoord;\n"
        "attribute vec3 a_Normal;\n"
        "uniform mat4 u_MVP;\n"
        "uniform mat4 u_Model;\n"
        "uniform vec4 u_Color;\n"
        "uniform float u_HasVertexColor;\n"
        "uniform float u_TexCoordScale;\n"
        "uniform vec4 u_TeamColor;\n"
        "uniform vec3 u_Camera;\n"
        "uniform float u_FogDist;\n"
        "varying vec4 v_Color;\n"
        "varying vec2 v_TexCoord;\n"
        "varying vec3 v_WorldPosition;\n"
        "varying vec3 v_WorldNormal;\n"
        "varying float v_FogDistance;\n"
        "void main() {\n"
        "    v_Color = mix(u_Color, a_Color, u_HasVertexColor) * u_TeamColor;\n"
        "    v_TexCoord = a_TexCoord * u_TexCoordScale;\n"
        "    vec3 world = (u_Model * a_Position).xyz;\n"
        "    v_WorldPosition = world;\n"
        "    v_WorldNormal = normalize((u_Model * vec4(a_Normal, 0.0)).xyz);\n"
        "    v_FogDistance = clamp(length(world.xz - u_Camera.xz) * u_FogDist, 0.0, 1.0);\n"
        "    gl_Position = u_MVP * a_Position;\n"
        "}\n";

static const char* default_fs =
        "precision mediump float;\n"
        "varying vec4 v_Color;\n"
        "varying vec2 v_TexCoord;\n"
        "uniform sampler2D u_Texture;\n"
        "uniform float u_TextureEnabled;\n"
        "uniform vec3 u_FogColor;\n"
        "uniform vec3 u_Camera;\n"
        "uniform float u_LightingEnabled;\n"
        "uniform float u_AlphaCutoff;\n"
        "uniform float u_LightScale;\n"
        "uniform vec3 u_SunDirection;\n"
        "uniform vec3 u_SunColor;\n"
        "uniform vec3 u_AmbientLight;\n"
        "uniform vec4 u_LightPositionRadius[4];\n"
        "uniform vec4 u_LightColorIntensity[4];\n"
        "uniform vec4 u_SpotColorCone[4];\n"
        "uniform vec4 u_FlashlightDirection;\n"
        "varying vec3 v_WorldPosition;\n"
        "varying vec3 v_WorldNormal;\n"
        "varying float v_FogDistance;\n"
        "void main() {\n"
        "    vec4 tex = vec4(1.0);\n"
        "    if(u_TextureEnabled > 0.5) tex = texture2D(u_Texture, v_TexCoord);\n"
        "    vec4 c = tex * v_Color;\n"
        "    if(c.a < u_AlphaCutoff) discard;\n"
        "    if(u_LightingEnabled > 0.5) {\n"
        "        vec3 normal = normalize(v_WorldNormal);\n"
        "        float sun = max(dot(normal, normalize(u_SunDirection)), 0.0);\n"
        /* map_sunblock occludes daylight, not nearby flashlight/point lights. */
        "        vec3 light = (u_AmbientLight + u_SunColor * (0.34 * sun)) * u_LightScale;\n"
        "        bool flashlight_active = u_FlashlightDirection.w >= 0.0;\n"
        "        for(int i = 0; i < 4; ++i) {\n"
        "            vec4 pr = u_LightPositionRadius[i];\n"
        "            vec4 ci = u_LightColorIntensity[i];\n"
        "            if(ci.a > 0.0 && (i != 3 || !flashlight_active)) {\n"
        "                vec3 delta = pr.xyz - v_WorldPosition;\n"
        "                float distance_to_light = length(delta);\n"
        "                float distance_ratio = distance_to_light / max(abs(pr.w), 0.0001);\n"
        "                float attenuation = 1.0 - smoothstep(0.0, 1.0, distance_ratio);\n"
        "                attenuation *= attenuation;\n"
        "                vec3 light_direction = delta / max(distance_to_light, 0.0001);\n"
        "                float diffuse = max(dot(normal, light_direction), 0.0);\n"
        "                float facing = 0.18 + 0.82 * diffuse;\n"
        "                if(pr.w < 0.0) {\n"
        "                    float cone = smoothstep(u_SpotColorCone[i].w, mix(u_SpotColorCone[i].w, 1.0, 0.15),\n"
        "                                            dot(-light_direction, normalize(ci.rgb)));\n"
        "                    float fill = clamp(1.0 - distance_to_light / 10.0, 0.0, 1.0);\n"
        "                    fill = 0.30 * fill * fill * attenuation;\n"
        "                    light += u_SpotColorCone[i].rgb * ci.a * (cone * (attenuation + fill) + 0.5 * fill) * facing;\n"
        "                } else {\n"
        "                    light += ci.rgb * ci.a * attenuation * facing;\n"
        "                }\n"
        "            }\n"
        "        }\n"
        "        if(flashlight_active) {\n"
        "            vec4 pr = u_LightPositionRadius[3];\n"
        "            vec4 ci = u_LightColorIntensity[3];\n"
        "            vec3 from_light = v_WorldPosition - pr.xyz;\n"
        "            float light_distance = length(from_light);\n"
        "            vec3 ray_direction = from_light / max(light_distance, 0.0001);\n"
        "            float cone = smoothstep(u_SpotColorCone[3].w, mix(u_SpotColorCone[3].w, 1.0, 0.15),\n"
        "                                    dot(ray_direction, normalize(u_FlashlightDirection.xyz)));\n"
        "            float range = 1.0 - smoothstep(0.0, 1.0, light_distance / max(pr.w, 0.0001));\n"
        "            range *= range;\n"
        "            float diffuse = max(dot(normal, -ray_direction), 0.0);\n"
        "            float fill = clamp(1.0 - light_distance / 10.0, 0.0, 1.0);\n"
        "            fill = 0.30 * fill * fill * range;\n"
        "            light += u_SpotColorCone[3].rgb * ci.a * (cone * (range + fill) + 0.5 * fill) * (0.18 + 0.82 * diffuse);\n"
        "        }\n"
        /* A glowing block's faces are the light themselves (marker alpha written
            by the mesher), so the accumulated light must not dim them. */
        "        float emissive = step(0.995, v_Color.a) * (1.0 - step(0.9995, v_Color.a));\n"
        "        c.rgb *= mix(light, vec3(1.25), emissive);\n"
        "    }\n"
        "    float fog = v_FogDistance * v_FogDistance * (3.0 - 2.0 * v_FogDistance);\n"
        "    gl_FragColor = vec4(mix(c.rgb, u_FogColor, fog), c.a);\n"
        "}\n";
#endif

/* ── Color tracking ──────────────────────────────────────────────────────── */

void glx_set_color4f(float r, float g, float b, float a) {
        gles_current_color[0] = r;
        gles_current_color[1] = g;
        gles_current_color[2] = b;
        gles_current_color[3] = a;
#ifdef OPENGL_ES
        if(gles_version < 2) {
                /* ES 1.1: call real glColor4f via dlsym to avoid macro recursion */
                static void (*real_glColor4f)(float, float, float, float) = NULL;
                static int resolved = 0;
                if(!resolved) {
                        real_glColor4f = (void (*)(float, float, float, float))dlsym(RTLD_DEFAULT, "glColor4f");
                        resolved = 1;
                }
                if(real_glColor4f)
                        real_glColor4f(r, g, b, a);
        }
#elif !defined(OPENGL_CORE)
        /* Parenthesized function name avoids the common.h function macro. */
        (glColor4f)(r, g, b, a);
#endif
}

void glx_get_current_color(float* dst) {
        if(!dst)
                return;
        dst[0] = gles_current_color[0];
        dst[1] = gles_current_color[1];
        dst[2] = gles_current_color[2];
        dst[3] = gles_current_color[3];
}

void glx_set_line_width(float width) {
        requested_line_width = fmaxf(width, 1.0F);
#ifdef OPENGL_CORE
        /* Core implementations are only required to expose width 1. 2D
           helpers expand wider lines into triangles, while native 3D lines
           stay at the universally valid width to avoid GL_INVALID_VALUE. */
        glLineWidth(1.0F);
#else
        glLineWidth(requested_line_width);
#endif
}

void glx_set_team_color(float r, float g, float b) {
#ifdef GLX_PROGRAMMABLE
        /* The saved default tint must track the request even while another
           program is bound: HUD/2D draws restore it from here. */
        default_team_color[0] = r;
        default_team_color[1] = g;
        default_team_color[2] = b;
        if(glx_programmable_active()) {
                GLint prog;
                prog = (GLint)glx_current_program();
                if(prog) {
                        if(prog == (GLint)default_shader) {
                                if(loc_u_TeamColor >= 0)
                                        glUniform4f(loc_u_TeamColor, r, g, b, 1.0F);
                        } else {
                                GLint loc = glx_uniform_location(prog, "u_TeamColor");
                                if(loc >= 0)
                                        glUniform4f(loc, r, g, b, 1.0F);
                        }
                }
        }
#endif
}

/* ── GL version detection ────────────────────────────────────────────────── */

static void glx_detect_context_version(void) {
#ifdef OPENGL_ES
        glx_context_version_major = gles_version;
        glx_context_version_minor = gles_version >= 2 ? 0 : 1;
#else
        const char* version = (const char*)glGetString(GL_VERSION);
        glx_context_version_major = 0;
        glx_context_version_minor = 0;
        if(version)
                sscanf(version, "%d.%d", &glx_context_version_major, &glx_context_version_minor);
#endif
}

bool glx_version_at_least(int major, int minor) {
        return glx_context_version_major > major
                || (glx_context_version_major == major && glx_context_version_minor >= minor);
}

void glx_init() {
        glx_program_state_reset();
        glx_detect_context_version();
        log_info("Renderer context capabilities: %d.%d", glx_context_version_major, glx_context_version_minor);
#ifndef OPENGL_ES
        glx_version = glx_version_at_least(2, 0);
#else
        glx_version = gles_version >= 2;
#endif

#ifdef OPENGL_CORE
        GLint profile = 0;
        if(!glx_version_at_least(3, 3)) {
                log_fatal("OpenGL Core renderer requires version 3.3 or newer (received %d.%d)",
                          glx_context_version_major, glx_context_version_minor);
                exit(1);
        }
        glGetIntegerv(GL_CONTEXT_PROFILE_MASK, &profile);
        if(!(profile & GL_CONTEXT_CORE_PROFILE_BIT)) {
                log_fatal("OpenGL Core renderer received a non-Core context (profile mask 0x%x)", profile);
                exit(1);
        }

        /* A vertex array object is mandatory in Core. Keep one renderer-wide
           VAO bound: individual draws update its attribute descriptions. */
        glGenVertexArrays(1, &default_vao);
        if(!default_vao) {
                log_fatal("Could not create the mandatory OpenGL Core vertex array object");
                exit(1);
        }
        glBindVertexArray(default_vao);
#endif

#ifdef GLX_PROGRAMMABLE
        if(glx_programmable_active()) {
                default_shader = glx_shader(default_vs, default_fs);
                if(default_shader) {
                        loc_u_MVP = glx_uniform_location(default_shader, "u_MVP");
                        loc_u_Color = glx_uniform_location(default_shader, "u_Color");
                        loc_u_HasVertexColor = glx_uniform_location(default_shader, "u_HasVertexColor");
                        loc_u_TextureEnabled = glx_uniform_location(default_shader, "u_TextureEnabled");
                        loc_u_Texture = glx_uniform_location(default_shader, "u_Texture");
                        loc_u_TexCoordScale = glx_uniform_location(default_shader, "u_TexCoordScale");
                        loc_u_TeamColor = glx_uniform_location(default_shader, "u_TeamColor");
                        loc_u_Model = glx_uniform_location(default_shader, "u_Model");
                        loc_u_Camera = glx_uniform_location(default_shader, "u_Camera");
                        loc_u_FogDist = glx_uniform_location(default_shader, "u_FogDist");
                        loc_u_FogColor = glx_uniform_location(default_shader, "u_FogColor");
                        loc_u_LightingEnabled = glx_uniform_location(default_shader, "u_LightingEnabled");
                        loc_u_AlphaCutoff = glx_uniform_location(default_shader, "u_AlphaCutoff");
                        loc_u_LightScale = glx_uniform_location(default_shader, "u_LightScale");
                        glx_use_program(default_shader);
                        glUniform1i(loc_u_Texture, 0);
                        glUniform4f(loc_u_Color, 1.0F, 1.0F, 1.0F, 1.0F);
                        glUniform1f(loc_u_HasVertexColor, 0.0F);
                        glUniform1f(loc_u_TextureEnabled, 0.0F);
                        glUniform1f(loc_u_LightingEnabled, 0.0F);
                        glUniform1f(loc_u_AlphaCutoff, 0.0F);
                        glUniform1f(loc_u_LightScale, 1.0F);
                        glUniform1f(loc_u_TexCoordScale, 1.0F);
                        default_team_color[0] = default_team_color[1] = default_team_color[2] = 1.0F;
                        glUniform4f(loc_u_TeamColor, 1.0F, 1.0F, 1.0F, 1.0F);
                        glUniformMatrix4fv(loc_u_Model, 1, GL_FALSE,
                                (float[]) {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1});
                        glUniform3f(loc_u_Camera, 0.0F, 0.0F, 0.0F);
                        glUniform1f(loc_u_FogDist, 0.0F);
                        glUniform3f(loc_u_FogColor, 0.0F, 0.0F, 0.0F);
                        GLint sun_location = glx_uniform_location(default_shader, "u_SunDirection");
                        GLint sun_color_location = glx_uniform_location(default_shader, "u_SunColor");
                        GLint ambient_location = glx_uniform_location(default_shader, "u_AmbientLight");
                        if(sun_location >= 0) glUniform3f(sun_location, -0.5F, 0.8F, -0.3F);
                        if(sun_color_location >= 0) glUniform3f(sun_color_location, 1.0F, 0.94F, 0.82F);
                        if(ambient_location >= 0) glUniform3f(ambient_location, 0.68F, 0.72F, 0.80F);
                        /* Every default-shader uniform uploads while the program
                           is bound: glUniform* writes the currently bound program,
                           so uploading the flashlight direction after unbinding
                           left u_FlashlightDirection at (0,0,0,0), which the
                           fragment shader reads as an enabled flashlight. */
                        GLint flashlight_dir_location = glx_uniform_location(default_shader, "u_FlashlightDirection");
                        if(flashlight_dir_location >= 0)
                                glUniform4f(flashlight_dir_location, 0.0F, 0.0F, -1.0F, -1.0F);
                        /* The setter statics mirror these initial values, so the
                           first transition into the shader need not re-upload. */
                        glx_shader_texcoord_scale = 1.0F;
                        glx_shader_alpha_cutoff = 0.0F;
                        glx_shader_light_scale = 1.0F;
                        glx_shader_setters_applied_to = (GLuint)default_shader;
                        glx_use_program(0);
#ifdef OPENGL_ES
                        log_info("GLES 2.0 default shader compiled (program %u)", default_shader);
#else
                        log_info("Core-compatible default shader compiled (program %u)", default_shader);
#endif
                } else {
#ifdef OPENGL_CORE
                        log_fatal("Required OpenGL Core default shader compilation failed");
                        exit(1);
#else
                        log_error("Programmable default shader compilation failed");
#endif
                }
        } else {
                log_info("GLES 1.1 fallback path");
        }
#endif
}

#define GLX_BATCH2D_MAX_VERTS 8192

static bool batch2d_enabled = false;
static bool batch2d_flushing = false; /* guards re-entry from glx_use_program */
static int batch2d_verts = 0;
static GLuint batch2d_vbo = 0;
static float batch2d_pos[GLX_BATCH2D_MAX_VERTS * 3];
static unsigned char batch2d_col[GLX_BATCH2D_MAX_VERTS * 4];

void glx_deinit(void) {
        /* Discard queued vertices before any program switch can flush them. */
        batch2d_verts = 0;
        batch2d_enabled = false;
        batch2d_flushing = false;
#ifdef GLX_PROGRAMMABLE
        if(batch2d_vbo)
                glDeleteBuffers(1, &batch2d_vbo);
#endif
        batch2d_vbo = 0;
#ifdef GLX_PROGRAMMABLE
        if(line_quad_vbo)
                glDeleteBuffers(1, &line_quad_vbo);
        if(quad_vbo)
                glDeleteBuffers(1, &quad_vbo);
        /* Unbind before deleting: a custom program left bound here would
           outlive the tracker, which is reset at the end of this function. */
        glx_use_program(0);
        if(default_shader)
                glx_delete_program(default_shader);
        line_quad_vbo = 0;
        quad_vbo = 0;
        default_shader = 0;
        glx_shader_setters_applied_to = 0;
        glx_shader_alpha_test_enabled = false;
        glx_shader_alpha_test_threshold = 0.0F;
#endif
#ifdef OPENGL_CORE
        if(default_vao || quad_vao)
                glBindVertexArray(0);
        if(quad_vao)
                glDeleteVertexArrays(1, &quad_vao);
        if(default_vao)
                glDeleteVertexArrays(1, &default_vao);
        quad_vao = 0;
        default_vao = 0;
#endif
        glx_set_explicit_attributes(false);
        glx_client_state_invalidate();
        requested_line_width = 1.0F;
        glx_program_state_reset();
}

/* ── Shader compilation (unified for desktop GL + ES 2.0) ────────────────── */

#ifdef OPENGL_CORE
static char* glx_replace_all(const char* source, const char* from, const char* to) {
        size_t source_len = strlen(source);
        size_t from_len = strlen(from);
        size_t to_len = strlen(to);
        size_t count = 0;
        const char* scan = source;
        /* An empty needle never advances, so strstr loops forever. */
        if(from_len == 0)
                return NULL;
        while((scan = strstr(scan, from)) != NULL) {
                count++;
                scan += from_len;
        }

        size_t output_len = source_len - count * from_len + count * to_len;
        char* output = malloc(output_len + 1);
        if(!output)
                return NULL;

        const char* input = source;
        char* out = output;
        while((scan = strstr(input, from)) != NULL) {
                size_t prefix = (size_t)(scan - input);
                memcpy(out, input, prefix);
                out += prefix;
                memcpy(out, to, to_len);
                out += to_len;
                input = scan + from_len;
        }
        strcpy(out, input);
        return output;
}

static bool glx_replace_owned(char** source, const char* from, const char* to) {
        char* replaced = glx_replace_all(*source, from, to);
        if(!replaced)
                return false;
        free(*source);
        *source = replaced;
        return true;
}

/* Most portable shaders in the renderer use the GLES2/GLSL 1.20 spelling.
   Convert that small, well-defined vocabulary to 3.30 Core at the API boundary
   instead of maintaining duplicate copies of every post-process shader. */
/* Only "#version" followed by a digit (or whitespace then a digit) is the GLSL
   directive; "#versionSomething" is an ordinary token. */
static bool glx_starts_with_version_directive(const char* source) {
        if(!source || source[0] != '#' || source[1] != 'v')
                return false;
        const char* p = source + 2;
        while(*p == ' ' || *p == '\t')
                p++;
        return strncmp(p, "ersion", 6) == 0 && p[6] >= '0' && p[6] <= '9';
}

static char* glx_prepare_desktop_shader(const char* source, bool fragment) {
        if(!source)
                return NULL;
        size_t source_len = strlen(source);
        char* prepared = malloc(source_len + 1);
        if(!prepared)
                return NULL;
        memcpy(prepared, source, source_len + 1);

        if(glx_starts_with_version_directive(source))
                return prepared;

        if(!glx_replace_owned(&prepared, "precision mediump float;", "")
                || !glx_replace_owned(&prepared, "precision highp float;", "")
                || !glx_replace_owned(&prepared, "precision lowp float;", "")) {
                free(prepared);
                return NULL;
        }

        if(glx_version_at_least(3, 3)) {
                if(!glx_replace_owned(&prepared, "attribute", "in")
                        || !glx_replace_owned(&prepared, "varying", fragment ? "in" : "out")
                        || !glx_replace_owned(&prepared, "texture2D", "texture")
                        || (fragment && !glx_replace_owned(&prepared, "gl_FragColor", "core_FragColor"))) {
                        free(prepared);
                        return NULL;
                }
                const char* preamble = fragment
                        ? "#version 330 core\nout vec4 core_FragColor;\n"
                        : "#version 330 core\n";
                size_t preamble_len = strlen(preamble);
                size_t prepared_len = strlen(prepared);
                char* with_version = malloc(preamble_len + prepared_len + 1);
                if(!with_version) {
                        free(prepared);
                        return NULL;
                }
                memcpy(with_version, preamble, preamble_len);
                memcpy(with_version + preamble_len, prepared, prepared_len + 1);
                free(prepared);
                prepared = with_version;
        }
        return prepared;
}
#endif

int glx_shader(const char* vertex, const char* fragment) {
#ifndef OPENGL_ES
        if(!glx_version)
                return 0;
#endif
#ifdef OPENGL_CORE
        char* prepared_vertex = glx_prepare_desktop_shader(vertex, false);
        char* prepared_fragment = glx_prepare_desktop_shader(fragment, true);
        if((vertex && !prepared_vertex) || (fragment && !prepared_fragment)) {
                free(prepared_vertex);
                free(prepared_fragment);
                log_error("Out of memory while preparing desktop shader source");
                return 0;
        }
        const char* vertex_source = prepared_vertex;
        const char* fragment_source = prepared_fragment;
#else
        const char* vertex_source = vertex;
        const char* fragment_source = fragment;
#endif
        #ifdef OPENGL_ES
        if(gles_version < 2) {
                /* No GLSL without ES 2.0: fail loudly instead of feeding a 1.1
                   driver shader objects it does not have. */
                log_error("Shader creation refused: GLSL is unavailable before GLES 2.0");
                return 0;
        }
#endif
        int v = 0, f = 0;
        bool compile_failed = false;
        if(vertex_source) {
                v = glCreateShader(GL_VERTEX_SHADER);
                if(!v) {
                        log_error("Could not create the vertex shader object");
                        compile_failed = true;
                } else {
                        glShaderSource(v, 1, (const GLchar* const*)&vertex_source, NULL);
                        glCompileShader(v);
                        GLint ok = 0;
                        glGetShaderiv(v, GL_COMPILE_STATUS, &ok);
                        if(!ok) {
                                char log[1024];
                                log[0] = 0;
                                glGetShaderInfoLog(v, sizeof(log), NULL, log);
                                log_error("Vertex shader compile error: %s", log);
                                compile_failed = true;
                        }
                }
        }

        if(fragment_source) {
                f = glCreateShader(GL_FRAGMENT_SHADER);
                if(!f) {
                        log_error("Could not create the fragment shader object");
                        compile_failed = true;
                } else {
                        glShaderSource(f, 1, (const GLchar* const*)&fragment_source, NULL);
                        glCompileShader(f);
                        GLint ok = 0;
                        glGetShaderiv(f, GL_COMPILE_STATUS, &ok);
                        if(!ok) {
                                char log[1024];
                                log[0] = 0;
                                glGetShaderInfoLog(f, sizeof(log), NULL, log);
                                log_error("Fragment shader compile error: %s", log);
                                compile_failed = true;
                        }
                }
        }

#ifdef OPENGL_CORE
        free(prepared_vertex);
        free(prepared_fragment);
#endif

        if(compile_failed) {
                if(v) glDeleteShader(v);
                if(f) glDeleteShader(f);
                return 0;
        }
        int program = glCreateProgram();
        if(!program) {
                if(v) glDeleteShader(v);
                if(f) glDeleteShader(f);
                return 0;
        }
        if(v)
                glAttachShader(program, v);
        if(f)
                glAttachShader(program, f);
        glBindAttribLocation(program, 0, "a_Position");
        glBindAttribLocation(program, 1, "a_Color");
        glBindAttribLocation(program, 2, "a_TexCoord");
        glBindAttribLocation(program, 3, "a_Normal");
        glLinkProgram(program);

        GLint linked = 0;
        glGetProgramiv(program, GL_LINK_STATUS, &linked);
        if(!linked) {
                char log[1024];
                log[0] = 0;
                glGetProgramInfoLog(program, sizeof(log), NULL, log);
                log_error("Shader link error: %s", log);
        }

        if(v) glDeleteShader(v);
        if(f) glDeleteShader(f);

        /* Previously this returned `program` unconditionally, so a shader that
           failed to compile or link still handed back a non-zero (but unusable)
           program object. Callers that gate on `if(shader)` were then fooled into
           using a dead program, whose draw call no-ops — which on iOS looked like
           "the post-processed frame never reaches the screen". Return 0 on failure
           so callers can detect it and fall back. */
        if(!linked) {
                glx_delete_program(program);
                return 0;
        }
        return program;
}

/* ── Display list abstraction ─────────────────────────────────────────────── */

static bool explicit_vertex_attributes = false;

void glx_set_explicit_attributes(bool enabled) {
        explicit_vertex_attributes = enabled;
}

bool glx_uses_explicit_attributes(void) {
        return explicit_vertex_attributes;
}

void glx_displaylist_create(struct glx_displaylist* x, bool has_color, bool has_normal) {
        /* Re-creating over a live object leaks its GL resource. */
        if(x->valid)
                glx_displaylist_destroy(x);
        memset(x, 0, sizeof(*x));
        x->has_color = has_color;
        x->has_normal = has_normal;
        x->has_texcoord = false;

#ifndef GLX_PROGRAMMABLE
        x->use_legacy = !glx_version || settings.force_displaylist;
        if(x->use_legacy) {
                x->legacy = glGenLists(1);
        } else {
                glGenBuffers(1, &x->modern);
        }
#else
        glGenBuffers(1, &x->modern);
#endif
        /* Allocation failure: leave the object in a state that draws nothing. */
        if(!x->legacy && !x->modern)
                return;
        x->valid = true;
        x->buffer_size = 0;
        x->size = 0;
}

void glx_displaylist_destroy(struct glx_displaylist* x) {
        if(!x->valid)
                return;
#ifndef GLX_PROGRAMMABLE
        if(x->use_legacy) {
                if(x->legacy)
                        glDeleteLists(x->legacy, 1);
        } else {
                if(x->modern)
                        glDeleteBuffers(1, &x->modern);
        }
#else
        if(x->modern)
                glDeleteBuffers(1, &x->modern);
#endif
        x->legacy = 0;
        x->modern = 0;
        x->buffer_size = 0;
        x->size = 0;
        x->valid = false;
}

void glx_displaylist_update(struct glx_displaylist* x, size_t size, int type, void* color, void* vertex, void* normal,
                                                        void* texcoord) {
        x->has_texcoord = (texcoord != NULL);
        x->type = type;
        x->size = size;
        /* A freshly generated VBO has no data store. Calling glBufferSubData on
           it, even for a zero-byte model/team section, is an invalid operation
           on strict drivers. There is nothing to upload or draw in this case. */
        if(size == 0)
                return;

        if(type != GLX_DISPLAYLIST_NORMAL && type != GLX_DISPLAYLIST_POINTS && type != GLX_DISPLAYLIST_ENHANCED) {
                log_warn("Display list update rejected: unknown vertex type %d", type);
                x->size = 0;
                return;
        }

        /* glDrawArrays counts vertices in a GLsizei. */
        if(size > (size_t)INT_MAX) {
                log_warn("Display list update rejected: %zu vertices exceeds the GL vertex limit", size);
                x->size = 0;
                return;
        }

        /* A display list without its GL object can draw nothing. */
#ifndef GLX_PROGRAMMABLE
        if(x->use_legacy) {
                if(!x->legacy) {
                        x->size = 0;
                        return;
                }
        } else
#endif
        {
                if(!x->modern) {
                        x->size = 0;
                        return;
                }
        }

        /* Uploading a NULL pointer for a non-empty attribute range is invalid. */
        if(!vertex || (x->has_color && !color) || (x->has_normal && !normal) || (x->has_texcoord && !texcoord)) {
                log_warn("Display list update rejected: missing vertex data pointer");
                x->size = 0;
                return;
        }

#ifndef GLX_PROGRAMMABLE
        if(x->use_legacy) {
                /* The pointers below refer to client memory, not VBO offsets. */
                if(glx_version)
                        glBindBuffer(GL_ARRAY_BUFFER, 0);
                glNewList(x->legacy, GL_COMPILE);
                /* OpenGL only records commands issued inside the list body, so
                   the client-state enables must live inside glNewList/glEndList
                   to be replayed by glCallList. */
                glEnableClientState(GL_VERTEX_ARRAY);
                if(x->has_color)
                        glEnableClientState(GL_COLOR_ARRAY);
                if(x->has_normal)
                        glEnableClientState(GL_NORMAL_ARRAY);
                if(x->has_texcoord)
                        glEnableClientState(GL_TEXTURE_COORD_ARRAY);
                glx_client_state_invalidate();

                if(size > 0) {
                        if(x->has_color)
                                glColorPointer(4, GL_UNSIGNED_BYTE, 0, color);

                        switch(type) {
                                case GLX_DISPLAYLIST_NORMAL: glVertexPointer(3, GL_SHORT, 0, vertex); break;
                                case GLX_DISPLAYLIST_POINTS:
                                case GLX_DISPLAYLIST_ENHANCED: glVertexPointer(3, GL_FLOAT, 0, vertex); break;
                        }

                        if(x->has_normal)
                                glNormalPointer(GL_BYTE, 0, normal);
                        if(x->has_texcoord)
                                glTexCoordPointer(2, GL_FLOAT, 0, texcoord);
                        glDrawArrays((type == GLX_DISPLAYLIST_POINTS) ? GL_POINTS : GL_QUADS, 0, x->size);
                }
                glEndList();
                /* glCallList re-issues the pointer/enable commands but not the
                   disables, so release exactly what was enabled above. */
                if(x->has_texcoord)
                        glDisableClientState(GL_TEXTURE_COORD_ARRAY);
                if(x->has_normal)
                        glDisableClientState(GL_NORMAL_ARRAY);
                if(x->has_color)
                        glDisableClientState(GL_COLOR_ARRAY);
                glDisableClientState(GL_VERTEX_ARRAY);
                glx_client_state_invalidate();
        } else {
#endif
                size_t len_vertex = ((type == GLX_DISPLAYLIST_NORMAL) ? sizeof(GLshort) : sizeof(GLfloat)) * 3;
                size_t len_color = x->has_color ? (sizeof(GLubyte) * 4) : 0;
                size_t len_normal = x->has_normal ? (sizeof(GLbyte) * 3) : 0;
                size_t len_texcoord = x->has_texcoord ? (sizeof(float) * 2) : 0;
                size_t stride = len_vertex + len_color + len_normal + len_texcoord;
                /* Guard the byte computation against size_t overflow. */
                if(stride != 0 && x->size > SIZE_MAX / stride) {
                        log_warn("Display list update rejected: %zu vertices overflow the upload size", x->size);
                        x->size = 0;
                        return;
                }
                size_t required_bytes = x->size * stride;
                int grow_buffer = required_bytes > x->buffer_size;

                glBindBuffer(GL_ARRAY_BUFFER, x->modern);

                if(grow_buffer) {
                        /* These buffers are re-streamed with glBufferSubData on every
                           displaylist update (per-frame water, chunk remeshes), so ask
                           the driver for write-combined dynamic memory instead of
                           static VRAM that can stall on orphaning/rewrite. */
                        glBufferData(GL_ARRAY_BUFFER, required_bytes, NULL, GL_DYNAMIC_DRAW);
                        x->buffer_size = required_bytes;
                } else {
                        /* Orphan the previous store before rewriting it. Without
                           this, glBufferSubData has to either stall until the GPU
                           stops reading the buffer (up to a full frame for the
                           water mesh) or internally allocate anyway. glBufferData
                           with NULL hands the driver a fresh block and lets it
                           retire the old one asynchronously — the classic
                           streaming idiom. The whole buffer is rewritten below
                           every time, so no partial-update semantics are lost. */
                        glBufferData(GL_ARRAY_BUFFER, x->buffer_size, NULL, GL_DYNAMIC_DRAW);
                }

                glx_stats_upload((unsigned long)required_bytes);
                glBufferSubData(GL_ARRAY_BUFFER, 0, x->size * len_vertex, vertex);

                size_t offset = x->size * len_vertex;

                if(x->has_color) {
                        glBufferSubData(GL_ARRAY_BUFFER, offset, x->size * len_color, color);
                        offset += x->size * len_color;
                }

                if(x->has_normal) {
                        glBufferSubData(GL_ARRAY_BUFFER, offset, x->size * len_normal, normal);
                        offset += x->size * len_normal;
                }

                if(x->has_texcoord) {
                        glBufferSubData(GL_ARRAY_BUFFER, offset, x->size * len_texcoord, texcoord);
                }

                glBindBuffer(GL_ARRAY_BUFFER, 0);
#ifndef GLX_PROGRAMMABLE
        }
#endif
}

/* ── Client-array shadow (see glx.h) ──────────────────────────────────────── */

#define CS_VERTEX   1u
#define CS_COLOR    2u
#define CS_NORMAL   4u
#define CS_TEXCOORD 8u

/* cs_trusted is true only between glx_client_state_begin() and
   glx_client_state_end(), i.e. while a run of draws may legitimately leave the
   client arrays enabled. Outside that window - and after anything that touches
   client state - every draw enables and releases its own arrays.

   cs_synced says whether the shadow is a known-accurate picture of GL inside an
   active scope. It starts clear at begin() because arrays enabled before the
   scope are unknown, so the first cs_bind() of a scope issues every call and
   leaves both the shadow and GL in the mesh's exact state. From then on the
   shadow alone decides and only the differences are pushed. */
static bool cs_trusted = false;
static bool cs_synced = false;
static unsigned cs_arrays = 0; /* arrays the shadow believes are enabled */

#ifndef OPENGL_CORE

/* Enable/disable a client array unless the shadow already knows the state.
   With cs_trusted clear this is a plain call that also records the result. */
static void cs_enable(unsigned bit, GLenum cap) {
        if(!cs_trusted || !cs_synced || !(cs_arrays & bit)) {
                glEnableClientState(cap);
                cs_arrays |= bit;
        }
}

static void cs_disable(unsigned bit, GLenum cap) {
        if(!cs_trusted || !cs_synced || (cs_arrays & bit)) {
                glDisableClientState(cap);
                cs_arrays &= ~bit;
        }
}

/* Release everything the shadow enabled and drop the array-buffer binding. */
static void cs_release(void) {
        if(cs_arrays & CS_TEXCOORD)
                glDisableClientState(GL_TEXTURE_COORD_ARRAY);
        if(cs_arrays & CS_NORMAL)
                glDisableClientState(GL_NORMAL_ARRAY);
        if(cs_arrays & CS_COLOR)
                glDisableClientState(GL_COLOR_ARRAY);
        if(cs_arrays & CS_VERTEX)
                glDisableClientState(GL_VERTEX_ARRAY);
        if(cs_arrays)
                glBindBuffer(GL_ARRAY_BUFFER, 0);
        cs_arrays = 0;
}

/* Point the client arrays at one display list's per-attribute buffer. Shared
   by the per-draw path and the in-scope path so the two cannot drift apart. */
static void cs_bind(struct glx_displaylist* x, int type, size_t len_vertex, size_t len_color, size_t len_normal) {
        cs_enable(CS_VERTEX, GL_VERTEX_ARRAY);
        glBindBuffer(GL_ARRAY_BUFFER, x->modern);

        switch(type) {
                case GLX_DISPLAYLIST_NORMAL: glVertexPointer(3, GL_SHORT, 0, NULL); break;
                case GLX_DISPLAYLIST_POINTS:
                case GLX_DISPLAYLIST_ENHANCED: glVertexPointer(3, GL_FLOAT, 0, NULL); break;
        }

        size_t offset = x->size * len_vertex;

        if(x->has_color) {
                cs_enable(CS_COLOR, GL_COLOR_ARRAY);
                glColorPointer(4, GL_UNSIGNED_BYTE, 0, (const void*)offset);
                offset += x->size * len_color;
        } else {
                cs_disable(CS_COLOR, GL_COLOR_ARRAY);
        }

        if(x->has_normal) {
                cs_enable(CS_NORMAL, GL_NORMAL_ARRAY);
                glNormalPointer(GL_BYTE, 0, (const void*)offset);
                offset += x->size * len_normal;
        } else {
                cs_disable(CS_NORMAL, GL_NORMAL_ARRAY);
        }

        if(x->has_texcoord) {
                cs_enable(CS_TEXCOORD, GL_TEXTURE_COORD_ARRAY);
                glTexCoordPointer(2, GL_FLOAT, 0, (const void*)offset);
        } else {
                cs_disable(CS_TEXCOORD, GL_TEXTURE_COORD_ARRAY);
        }

        /* Every array was just set to this mesh's exact state, so the shadow
           now describes GL and the rest of the scope can diff against it. */
        if(cs_trusted)
                cs_synced = true;
}

#endif /* OPENGL_CORE */

void glx_client_state_begin(void) {
        cs_trusted = true;
        cs_synced = false;
        cs_arrays = 0;
}

void glx_client_state_end(void) {
#ifndef OPENGL_CORE
        cs_release();
#endif
        cs_trusted = false;
        cs_synced = false;
}

void glx_client_state_invalidate(void) {
        cs_trusted = false;
        cs_synced = false;
}

void glx_displaylist_draw(struct glx_displaylist* x, int type) {
        glx_batch2d_flush();
        if(x->size == 0)
                return;
        if(type != x->type) {
                log_warn("Display list vertex type mismatch: uploaded %d, requested %d", x->type, type);
                return;
        }
#ifndef GLX_PROGRAMMABLE
        if(x->use_legacy) {
                /* A compiled list re-issues its own client-state commands, so
                   the shadow cannot be trusted across it. */
                glx_client_state_invalidate();
                if(x->has_texcoord) {
                        glEnableClientState(GL_TEXTURE_COORD_ARRAY);
                        glx_stats_draw();
                        glCallList(x->legacy);
                        glDisableClientState(GL_TEXTURE_COORD_ARRAY);
                } else {
                        glx_stats_draw();
                        glCallList(x->legacy);
                }
        } else {
#endif
                size_t len_vertex = ((type == GLX_DISPLAYLIST_NORMAL) ? sizeof(GLshort) : sizeof(GLfloat)) * 3;
                size_t len_color = x->has_color ? (sizeof(GLubyte) * 4) : 0;
                size_t len_normal = x->has_normal ? (sizeof(GLbyte) * 3) : 0;

#if defined(GLX_PROGRAMMABLE)
                bool use_explicit_attributes = glx_programmable_active() && default_shader;
                if(use_explicit_attributes && !glx_current_program()) {
                        glx_use_default_shader();
                        matrix_upload();
                }
#else
                bool use_explicit_attributes = explicit_vertex_attributes;
#endif
                if(use_explicit_attributes) {
                        /* Programmable path: use fixed attribute locations 0..3. */
                        glBindBuffer(GL_ARRAY_BUFFER, x->modern);

                        /* a_Position (location 0) — tightly packed, offset 0 */
                        glVertexAttribPointer(0, 3,
                                (type == GLX_DISPLAYLIST_NORMAL) ? GL_SHORT : GL_FLOAT,
                                GL_FALSE, 0, (void*)0);
                        glEnableVertexAttribArray(0);
                        glx_stats.attrib_calls += 2;

                        /* a_Color (location 1) — tightly packed after vertex block */
                        if(x->has_color) {
                                glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, 0,
                                        (void*)(x->size * len_vertex));
                                glEnableVertexAttribArray(1);
                                glx_stats.attrib_calls += 2;
                        } else {
                                glDisableVertexAttribArray(1);
                                glx_stats_attrib();
                                glVertexAttrib4f(1, 1.0F, 1.0F, 1.0F, 1.0F);
                        }
#ifdef GLX_PROGRAMMABLE
                        /* No vertex colour data for this mesh: the shader must
                           sample the current colour, not a stale uniform left
                           over from the previously drawn mesh. */
                        if(glx_current_program() == (GLint)default_shader) {
                                glUniform4fv(loc_u_Color, 1, gles_current_color);
                        }
#endif
#ifdef GLX_PROGRAMMABLE
                        /* Only the programmable default shader owns this uniform. */
                        GLint cur_prog;
                        cur_prog = (GLint)glx_current_program();
                        if(cur_prog == (GLint)default_shader)
                                glUniform1f(loc_u_HasVertexColor, x->has_color ? 1.0F : 0.0F);
#endif

                        /* a_TexCoord (location 2) — tightly packed after vertex+color+normal */
                        if(x->has_texcoord) {
                                glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, 0,
                                        (void*)(x->size * (len_vertex + len_color + len_normal)));
                                glEnableVertexAttribArray(2);
                                glx_stats.attrib_calls += 2;
                        } else {
                                glDisableVertexAttribArray(2);
                                glx_stats_attrib();
                                glVertexAttrib2f(2, 0.0F, 0.0F);
                        }
#ifdef GLX_PROGRAMMABLE
                        if(cur_prog == (GLint)default_shader) {
                                glUniform1f(loc_u_TextureEnabled, x->has_texcoord ? 1.0F : 0.0F);
                                /* Font rendering can change this on the default shader. */
                                glUniform1f(loc_u_TexCoordScale, 1.0F);
                        }
#endif

                        /* a_Normal (location 3) — for KV6 shader lighting */
                        if(x->has_normal) {
                                glVertexAttribPointer(3, 3, GL_BYTE, GL_TRUE, 0,
                                        (void*)(x->size * (len_vertex + len_color)));
                                glEnableVertexAttribArray(3);
                                glx_stats.attrib_calls += 2;
                        } else {
                                glDisableVertexAttribArray(3);
                                glx_stats_attrib();
                                glVertexAttrib3f(3, 0.0F, 1.0F, 0.0F);
                        }
#ifdef GLX_PROGRAMMABLE
                        if(cur_prog == (GLint)default_shader) {
#ifdef OPENGL_CORE
                                glUniform1f(loc_u_LightingEnabled, x->has_normal ? 1.0F : 0.0F);
#else
                                glUniform1f(loc_u_LightingEnabled,
                                            x->has_normal && settings.dynamic_lights ? 1.0F : 0.0F);
#endif
                        }
#endif

#ifdef GLX_PROGRAMMABLE
                        GLenum draw_mode = (type == GLX_DISPLAYLIST_POINTS) ? GL_POINTS : GL_TRIANGLES;
#else
                        GLenum draw_mode = (type == GLX_DISPLAYLIST_POINTS) ? GL_POINTS : GL_QUADS;
#endif
                        glx_stats_draw();
                        glDrawArrays(draw_mode, 0, x->size);

                        glx_stats.attrib_calls += 1 + (unsigned)x->has_color + (unsigned)x->has_texcoord + (unsigned)x->has_normal;
                        glDisableVertexAttribArray(0);
                        if(x->has_color) glDisableVertexAttribArray(1);
                        if(x->has_texcoord) glDisableVertexAttribArray(2);
                        if(x->has_normal) glDisableVertexAttribArray(3);
                        glBindBuffer(GL_ARRAY_BUFFER, 0);
#ifndef OPENGL_CORE
                } else {
                        /* Client-state path: no explicit-attribute shader is
                           in use, so the mesh is drawn straight from its
                           buffer. Inside a scope the arrays and the binding
                           survive between meshes; outside one they are
                           released after every draw. */
                        bool scoped = cs_trusted;

                        cs_bind(x, type, len_vertex, len_color, len_normal);
                        glx_stats_draw();
#ifdef GLX_PROGRAMMABLE
                        glDrawArrays((type == GLX_DISPLAYLIST_POINTS) ? GL_POINTS : GL_TRIANGLES, 0, x->size);
#else
                        glDrawArrays((type == GLX_DISPLAYLIST_POINTS) ? GL_POINTS : GL_QUADS, 0, x->size);
#endif
                        if(!scoped)
                                cs_release();
                }
#else
                } /* core profile: there is no client-state path to fall back to */
#endif
#ifndef GLX_PROGRAMMABLE
        }
#endif
}


/* ── Programmable helper draw functions ────────────────────────────────────────── */

#ifdef GLX_PROGRAMMABLE
static void glx_shader_setters_apply(void) {
        if(default_shader && glx_current_program() == (GLuint)default_shader) {
                glUniform1f(loc_u_TexCoordScale, glx_shader_texcoord_scale);
                glUniform1f(loc_u_AlphaCutoff, glx_shader_alpha_cutoff);
                glUniform1f(loc_u_LightScale, glx_shader_light_scale);
                glx_shader_setters_applied_to = (GLuint)default_shader;
        }
}

void glx_use_default_shader(void) {
        if(!default_shader)
                return;
        glx_use_program(default_shader);
        /* Values requested while a custom program was bound only exist on the
           default shader after this point, so push them here — once. */
        if(glx_shader_setters_applied_to != (GLuint)default_shader)
                glx_shader_setters_apply();
}

int glx_default_shader_program(void) {
        return default_shader;
}

void glx_default_shader_set_draw_state(int with_vertex_color, int texture_enabled, int lighting_enabled) {
        if(glx_programmable_active() && default_shader) {
                glx_use_default_shader();
                glUniform4fv(loc_u_Color, 1, gles_current_color);
                glUniform1f(loc_u_HasVertexColor, with_vertex_color ? 1.0F : 0.0F);
                glUniform1f(loc_u_TextureEnabled, texture_enabled ? 1.0F : 0.0F);
                glUniform1f(loc_u_LightingEnabled, lighting_enabled ? 1.0F : 0.0F);
                if(texture_enabled)
                        glUniform1f(loc_u_TexCoordScale, 1.0F);
        }
}

void glx_default_shader_set_texcoord_scale(float scale) {
        glx_shader_texcoord_scale = scale;
        if(glx_programmable_active() && default_shader) {
                if(glx_current_program() == (GLuint)default_shader) {
                        glUniform1f(loc_u_TexCoordScale, scale);
                        glx_shader_setters_applied_to = (GLuint)default_shader;
                } else {
                        glx_shader_setters_applied_to = 0;
                }
        }
}

void glx_default_shader_set_alpha_cutoff(float threshold) {
        glx_shader_alpha_cutoff = fmaxf(threshold, 0.0F);
        if(glx_programmable_active() && default_shader) {
                if(glx_current_program() == (GLuint)default_shader) {
                        glUniform1f(loc_u_AlphaCutoff, glx_shader_alpha_cutoff);
                        glx_shader_setters_applied_to = (GLuint)default_shader;
                } else {
                        glx_shader_setters_applied_to = 0;
                }
        }
}

void glx_default_shader_set_light_scale(float scale) {
        glx_shader_light_scale = fmaxf(scale, 0.0F);
        if(glx_programmable_active() && default_shader) {
                if(glx_current_program() == (GLuint)default_shader) {
                        glUniform1f(loc_u_LightScale, glx_shader_light_scale);
                        glx_shader_setters_applied_to = (GLuint)default_shader;
                } else {
                        glx_shader_setters_applied_to = 0;
                }
        }
}

static void glx_ensure_quad_vbo(void) {
#ifdef OPENGL_CORE
        if(quad_vbo && quad_vao)
                return;
#else
        if(quad_vbo)
                return;
#endif
        /* Clip-space fullscreen quad with texcoords */
        static const float quad_verts[] = {
                -1.0f, -1.0f,  0.0f,  0.0f,
                 1.0f, -1.0f,  1.0f,  0.0f,
                 1.0f,  1.0f,  1.0f,  1.0f,
                -1.0f, -1.0f,  0.0f,  0.0f,
                 1.0f,  1.0f,  1.0f,  1.0f,
                -1.0f,  1.0f,  0.0f,  1.0f,
        };
#ifdef OPENGL_CORE
        GLint previous_vao = 0;
        GLint previous_array_buffer = 0;
        glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &previous_vao);
        glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &previous_array_buffer);
        if(quad_vbo)
                glDeleteBuffers(1, &quad_vbo);
        if(quad_vao)
                glDeleteVertexArrays(1, &quad_vao);
        quad_vbo = 0;
        quad_vao = 0;
        glGenVertexArrays(1, &quad_vao);
        if(!quad_vao)
                return;
        glBindVertexArray(quad_vao);
#endif
        glGenBuffers(1, &quad_vbo);
        if(!quad_vbo) {
#ifdef OPENGL_CORE
                glBindVertexArray((GLuint)previous_vao);
                glBindBuffer(GL_ARRAY_BUFFER, (GLuint)previous_array_buffer);
                glDeleteVertexArrays(1, &quad_vao);
                quad_vao = 0;
#endif
                return;
        }
        glBindBuffer(GL_ARRAY_BUFFER, quad_vbo);
        glBufferData(GL_ARRAY_BUFFER, sizeof(quad_verts), quad_verts, GL_STATIC_DRAW);
#ifdef OPENGL_CORE
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (void*)0);
        glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (void*)(2 * sizeof(float)));
        glEnableVertexAttribArray(0);
        glEnableVertexAttribArray(2);
        glBindVertexArray((GLuint)previous_vao);
        glBindBuffer(GL_ARRAY_BUFFER, (GLuint)previous_array_buffer);
#else
        glBindBuffer(GL_ARRAY_BUFFER, 0);
#endif
}

static void glx_ensure_line_quad_vbo(void) {
        if(line_quad_vbo)
                return;
        glGenBuffers(1, &line_quad_vbo);
}

#ifdef OPENGL_CORE
/* The fullscreen quad lives in its own VAO, but the binding it replaces must
   be restored: every later mesh/line/helper draw sets vertex-attrib pointers
   on whatever VAO is current, so leaving quad_vao bound would corrupt the
   caller's VAO (and the next screen quad along with it). */
static void glx_draw_screen_quad_vao(GLuint vao) {
        GLint previous_vao = 0;
        GLint previous_array_buffer = 0;
        glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &previous_vao);
        glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &previous_array_buffer);
        glBindVertexArray(vao);
        glx_stats_draw();
        glDrawArrays(GL_TRIANGLES, 0, 6);
        glBindVertexArray((GLuint)previous_vao);
        glBindBuffer(GL_ARRAY_BUFFER, (GLuint)previous_array_buffer);
}
#endif

void glx_draw_screen_quad(void) {
	glx_client_state_invalidate();
	glx_batch2d_flush();
#if defined(GLX_PROGRAMMABLE)
        if(!glx_current_program())
                return;
        glx_ensure_quad_vbo();
        if(!quad_vbo)
                return;
#ifdef OPENGL_CORE
        if(!quad_vbo || !quad_vao)
                return;
        glx_draw_screen_quad_vao(quad_vao);
#else
        glBindBuffer(GL_ARRAY_BUFFER, quad_vbo);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (void*)0);
        glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (void*)(2 * sizeof(float)));
        glEnableVertexAttribArray(0);
        glEnableVertexAttribArray(2);
        glx_stats_draw();
        glDrawArrays(GL_TRIANGLES, 0, 6);
        glDisableVertexAttribArray(0);
        glDisableVertexAttribArray(2);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
#endif
#endif
}

#endif /* GLX_PROGRAMMABLE */

void glx_set_alpha_test(bool enabled, float threshold) {
#ifdef GLX_PROGRAMMABLE
        if(glx_programmable_active() && default_shader) {
                glx_shader_alpha_test_enabled = enabled;
                glx_shader_alpha_test_threshold = threshold;
                glx_default_shader_set_alpha_cutoff(enabled ? threshold : 0.0F);
                return;
        }
#endif
#ifndef OPENGL_CORE
        if(enabled) {
                glEnable(GL_ALPHA_TEST);
                glAlphaFunc(GL_GREATER, threshold);
        } else {
                glDisable(GL_ALPHA_TEST);
        }
#else
        (void)enabled;
        (void)threshold;
#endif
}

void glx_draw_vertices_3d(const float* vertices, size_t count, unsigned int mode) {
	glx_client_state_invalidate();
	glx_batch2d_flush();
        if(!vertices || count == 0)
                return;
#if defined(GLX_PROGRAMMABLE)
        if(default_shader) {
                glx_use_default_shader();
                glx_default_shader_set_draw_state(0, 0, 0);
                glx_ensure_line_quad_vbo();
                if(!line_quad_vbo)
                        return;
                glBindBuffer(GL_ARRAY_BUFFER, line_quad_vbo);
                glBufferData(GL_ARRAY_BUFFER, count * 3 * sizeof(float), vertices, GL_STREAM_DRAW);
                glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, (void*)0);
                glEnableVertexAttribArray(0);
                glx_stats_draw();
                glDrawArrays((GLenum)mode, 0, (GLsizei)count);
                glDisableVertexAttribArray(0);
                glBindBuffer(GL_ARRAY_BUFFER, 0);
                return;
        }
#endif
#ifndef OPENGL_CORE
        /* This helper owns the client-array state, so neutralise every array
           the other fixed-function helpers also clear before drawing. */
        glDisableClientState(GL_TEXTURE_COORD_ARRAY);
        glDisableClientState(GL_COLOR_ARRAY);
        glDisableClientState(GL_NORMAL_ARRAY);
        if(count > (size_t)INT_MAX) {
                log_warn("glx_draw_vertices_3d: vertex count %zu exceeds the GL vertex limit", count);
                return;
        }
        glEnableClientState(GL_VERTEX_ARRAY);
        if(glx_version) glBindBuffer(GL_ARRAY_BUFFER, 0);
        glVertexPointer(3, GL_FLOAT, 0, vertices);
        glx_stats_draw();
        glDrawArrays((GLenum)mode, 0, (GLsizei)count);
        glDisableClientState(GL_VERTEX_ARRAY);
#else
        (void)vertices;
        (void)count;
        (void)mode;
#endif
}

void glx_draw_line_2d(float x1, float y1, float x2, float y2) {
	glx_client_state_invalidate();
	glx_batch2d_flush();
#if defined(GLX_PROGRAMMABLE)
        if(default_shader) {
                float thin_vertices[] = {x1, y1, 0.0F, x2, y2, 0.0F};
                const float* vertices = thin_vertices;
                size_t vertex_count = 2;
                GLenum draw_mode = GL_LINES;
#ifdef OPENGL_CORE
                float wide_vertices[18];
                float dx = x2 - x1;
                float dy = y2 - y1;
                /* hypotf overflows to inf for large finite coordinates, which
                   would poison the expansion; sqrtf(dx*dx + dy*dy) does not. */
                float length = hypotf(dx, dy);
                if(requested_line_width > 1.0F && length > 0.0001F) {
                        float px = -dy / length * requested_line_width * 0.5F;
                        float py = dx / length * requested_line_width * 0.5F;
                        const float expanded[] = {
                                x1 + px, y1 + py, 0.0F, x1 - px, y1 - py, 0.0F, x2 - px, y2 - py, 0.0F,
                                x1 + px, y1 + py, 0.0F, x2 - px, y2 - py, 0.0F, x2 + px, y2 + py, 0.0F,
                        };
                        memcpy(wide_vertices, expanded, sizeof(expanded));
                        vertices = wide_vertices;
                        vertex_count = 6;
                        draw_mode = GL_TRIANGLES;
                }
#endif
                glx_use_default_shader();
                glx_ensure_line_quad_vbo();
                if(!line_quad_vbo)
                        return;
                glBindBuffer(GL_ARRAY_BUFFER, line_quad_vbo);
                glBufferData(GL_ARRAY_BUFFER, vertex_count * 3 * sizeof(float), vertices, GL_STREAM_DRAW);
                GLint cur_prog;
                cur_prog = (GLint)glx_current_program();
                if(cur_prog == (GLint)default_shader) {
                        glUniform1f(loc_u_HasVertexColor, 0.0F);
                        glUniform4fv(loc_u_Color, 1, gles_current_color);
                        glUniform1f(loc_u_TextureEnabled, 0.0F);
                        glUniform1f(loc_u_LightingEnabled, 0.0F);
                        glUniform1f(loc_u_TexCoordScale, 1.0F);
                }
                glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, (void*)0);
                glEnableVertexAttribArray(0);
                glx_stats_draw();
                glDrawArrays(draw_mode, 0, (GLsizei)vertex_count);
                glDisableVertexAttribArray(0);
                glBindBuffer(GL_ARRAY_BUFFER, 0);
                return;
        }
#ifndef OPENGL_CORE
        {
                float verts[] = {x1, y1, x2, y2};
                glBindBuffer(GL_ARRAY_BUFFER, 0);
                GLboolean texture_was_enabled = glIsEnabled(GL_TEXTURE_2D);
                glDisable(GL_TEXTURE_2D);
                glDisableClientState(GL_TEXTURE_COORD_ARRAY);
                glDisableClientState(GL_COLOR_ARRAY);
                glDisableClientState(GL_NORMAL_ARRAY);
                glEnableClientState(GL_VERTEX_ARRAY);
                glVertexPointer(2, GL_FLOAT, 0, verts);
                glx_stats_draw();
                glDrawArrays(GL_LINES, 0, 2);
                glDisableClientState(GL_VERTEX_ARRAY);
                if(texture_was_enabled)
                        glEnable(GL_TEXTURE_2D);
        }
#endif
#else
        glx_stats_draw();
        glBegin(GL_LINES);
        glVertex2f(x1, y1);
        glVertex2f(x2, y2);
        glEnd();
#endif
}

void glx_draw_ring_segment_2d(float cx, float cy, float inner_radius, float outer_radius,
                              float start_angle, float end_angle, int steps) {
        if(!isfinite(cx) || !isfinite(cy)
           || !isfinite(inner_radius) || !isfinite(outer_radius)
           || !isfinite(start_angle) || !isfinite(end_angle)
           || inner_radius < 0.0F || outer_radius <= 0.0F
           || outer_radius <= inner_radius || end_angle <= start_angle || steps < 1)
                return;
        /* The samples are written into a fixed buffer, so their count is
           capped: a caller that asks for more than the buffer holds gets
           the most it can take, and the ring is drawn a little coarser
           rather than overrunning the buffer. */
        if(steps > 1024)
                steps = 1024;
        /* A bounded static buffer is portable and cannot exhaust the stack.
           The render context is single-threaded (main thread only), so a
           static buffer is safe here. It is only read by the streaming paths
           below; the immediate-mode branch recomputes each sample. */
#if defined(GLX_PROGRAMMABLE)
        static float verts[(1024 + 1) * 6];
#endif
        glx_client_state_invalidate();
        glx_batch2d_flush();
        glx_stats_draw();

#if defined(GLX_PROGRAMMABLE)
        /* Two vertices (outer, inner) per angular sample, xyz each. A triangle
           strip produces a solid annular sector with identical geometry at
           every rotation, unlike thick GL lines whose rasterized width varied
           visibly by screen angle. */
        for(int i = 0; i <= steps; i++) {
                float a = start_angle + (end_angle - start_angle) * i / steps;
                int o = i * 6;
                verts[o + 0] = cx + sinf(a) * outer_radius;
                verts[o + 1] = cy + cosf(a) * outer_radius;
                verts[o + 2] = 0.0F;
                verts[o + 3] = cx + sinf(a) * inner_radius;
                verts[o + 4] = cy + cosf(a) * inner_radius;
                verts[o + 5] = 0.0F;
        }
        if(default_shader) {
                glx_use_default_shader();
                glx_ensure_line_quad_vbo();
                if(!line_quad_vbo)
                        return;
                glBindBuffer(GL_ARRAY_BUFFER, line_quad_vbo);
                glBufferData(GL_ARRAY_BUFFER, (size_t)(steps + 1) * 6 * sizeof(float), verts, GL_STREAM_DRAW);
                GLint cur_prog;
                cur_prog = (GLint)glx_current_program();
                if(cur_prog == (GLint)default_shader) {
                        glUniform1f(loc_u_HasVertexColor, 0.0F);
                        glUniform4fv(loc_u_Color, 1, gles_current_color);
                        glUniform1f(loc_u_TextureEnabled, 0.0F);
                        glUniform1f(loc_u_LightingEnabled, 0.0F);
                        glUniform1f(loc_u_TexCoordScale, 1.0F);
                }
                glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, (void*)0);
                glEnableVertexAttribArray(0);
                glDrawArrays(GL_TRIANGLE_STRIP, 0, (steps + 1) * 2);
                glDisableVertexAttribArray(0);
                glBindBuffer(GL_ARRAY_BUFFER, 0);
                return;
        }
#ifndef OPENGL_CORE
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        GLboolean texture_was_enabled = glIsEnabled(GL_TEXTURE_2D);
        glDisable(GL_TEXTURE_2D);
        glDisableClientState(GL_TEXTURE_COORD_ARRAY);
        glDisableClientState(GL_COLOR_ARRAY);
        glDisableClientState(GL_NORMAL_ARRAY);
        glEnableClientState(GL_VERTEX_ARRAY);
        glVertexPointer(3, GL_FLOAT, 0, verts);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, (steps + 1) * 2);
        glDisableClientState(GL_VERTEX_ARRAY);
        if(texture_was_enabled)
                glEnable(GL_TEXTURE_2D);
#endif
#else
        glBegin(GL_TRIANGLE_STRIP);
        for(int i = 0; i <= steps; i++) {
                float a = start_angle + (end_angle - start_angle) * i / steps;
                glVertex2f(cx + sinf(a) * outer_radius, cy + cosf(a) * outer_radius);
                glVertex2f(cx + sinf(a) * inner_radius, cy + cosf(a) * inner_radius);
        }
        glEnd();
#endif
}

/* ── Batched solid 2D quads (see glx.h) ───────────────────────────────────── */



bool glx_batch2d_enabled(void) {
        return batch2d_enabled;
}

void glx_batch2d_flush(void) {
        if(batch2d_verts <= 0 || batch2d_flushing)
                return;

        batch2d_flushing = true;
        int n = batch2d_verts;
        batch2d_verts = 0;

#if defined(GLX_PROGRAMMABLE)
        if(glx_programmable_active() && default_shader) {
                GLuint previous_program = (GLuint)glx_current_program();
                if(!batch2d_vbo)
                        glGenBuffers(1, &batch2d_vbo);
                if(!batch2d_vbo) {
                        /* Cannot draw the queued batch; do not issue invalid GL calls. */
                        batch2d_flushing = false;
                        return;
                }
                glx_use_default_shader();
                /* Per-vertex colour, no texture, no lighting: exactly what a
                   solid quad needs, so the whole run shares one uniform set. */
                glx_default_shader_set_draw_state(1, 0, 0);
                /* HUD colours must not inherit a model's team tint. Restore
                   the default shader's previous tint after the batched draw. */
                glUniform4f(loc_u_TeamColor, 1.0F, 1.0F, 1.0F, 1.0F);

                size_t pos_bytes = (size_t)n * 3 * sizeof(float);
                size_t col_bytes = (size_t)n * 4;

                glBindBuffer(GL_ARRAY_BUFFER, batch2d_vbo);
                glBufferData(GL_ARRAY_BUFFER, pos_bytes + col_bytes, NULL, GL_STREAM_DRAW);
                glBufferSubData(GL_ARRAY_BUFFER, 0, pos_bytes, batch2d_pos);
                glBufferSubData(GL_ARRAY_BUFFER, pos_bytes, col_bytes, batch2d_col);
                glx_stats.buffer_uploads += 3;
                glx_stats.buffer_bytes += (unsigned long)(pos_bytes + col_bytes);
                glx_stats.attrib_calls += 6; /* two pointers, two enables, two disables */

                glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, (void*)0);
                glEnableVertexAttribArray(0);
                glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, 0, (void*)pos_bytes);
                glEnableVertexAttribArray(1);

                glx_stats_draw();
                glDrawArrays(GL_TRIANGLES, 0, n);
                glUniform4f(loc_u_TeamColor, default_team_color[0], default_team_color[1], default_team_color[2], 1.0F);

                glDisableVertexAttribArray(0);
                glDisableVertexAttribArray(1);
                glBindBuffer(GL_ARRAY_BUFFER, 0);
                /* Keep the re-entry guard set while restoring: the caller may
                   already be in glx_use_program() or a custom shader pass. */
                glx_use_program(previous_program);
                batch2d_flushing = false;
                return;
        }
#endif
        {
                /* Fixed function: a colour array multiplies the current colour,
                   so neutralise it, draw, then restore the caller's colour. */
                float saved[4];
                glx_get_current_color(saved);
                glColor4f(1.0F, 1.0F, 1.0F, 1.0F);
#ifndef OPENGL_CORE
                /* Restore texturing afterwards: callers that draw solid quads
                   between textured ones expect the previous enable state. */
                GLboolean texture_was_enabled = glIsEnabled(GL_TEXTURE_2D);
#ifndef OPENGL_ES
                /* Preserve enables, pointers and their buffer bindings, not
                   just the texture-coordinate enable bit. */
                glPushClientAttrib(GL_CLIENT_VERTEX_ARRAY_BIT);
#endif
                if(texture_was_enabled)
                        glDisable(GL_TEXTURE_2D);
                glDisableClientState(GL_TEXTURE_COORD_ARRAY);
                glDisableClientState(GL_NORMAL_ARRAY);
                glEnableClientState(GL_VERTEX_ARRAY);
                glEnableClientState(GL_COLOR_ARRAY);
                /* The pointers below are client memory, so no buffer may be
                   bound: a display list can leave its own VBO bound when this
                   flush happens inside a chunk draw scope. */
#ifdef OPENGL_ES
                glBindBuffer(GL_ARRAY_BUFFER, 0); /* VBOs are core in ES 1.1. */
#else
                if(glx_version)
                        glBindBuffer(GL_ARRAY_BUFFER, 0);
#endif
                glVertexPointer(3, GL_FLOAT, 0, batch2d_pos);
                glColorPointer(4, GL_UNSIGNED_BYTE, 0, batch2d_col);
                glx_stats_draw();
                glDrawArrays(GL_TRIANGLES, 0, n);
                glDisableClientState(GL_COLOR_ARRAY);
                glDisableClientState(GL_VERTEX_ARRAY);
#ifndef OPENGL_ES
                glPopClientAttrib();
#endif
                if(texture_was_enabled)
                        glEnable(GL_TEXTURE_2D);
#endif
                glColor4f(saved[0], saved[1], saved[2], saved[3]);
        }

        /* The fixed-function path above enables and disables client arrays. */
        glx_client_state_invalidate();
        batch2d_flushing = false;
}

void glx_batch2d_enable(bool on) {
        if(!on)
                glx_batch2d_flush();
        batch2d_enabled = on;
}

static unsigned char glx_color_byte(float value) {
        /* fmaxf also maps NaN to zero. Match GL's clamped colour semantics. */
        return (unsigned char)(fminf(fmaxf(value, 0.0F), 1.0F) * 255.0F + 0.5F);
}

/* Appends one axis-aligned quad in the current colour. */
static void batch2d_add_quad(float x, float y, float w, float h) {
        if(batch2d_verts + 6 > GLX_BATCH2D_MAX_VERTS)
                glx_batch2d_flush();

        unsigned char r = glx_color_byte(gles_current_color[0]);
        unsigned char g = glx_color_byte(gles_current_color[1]);
        unsigned char b = glx_color_byte(gles_current_color[2]);
        unsigned char a = glx_color_byte(gles_current_color[3]);

        const float xs[2] = {x, x + w};
        const float ys[2] = {y, y - h};
        /* Two triangles: (0,0) (0,1) (1,1)  and  (0,0) (1,1) (1,0). */
        const int order[6][2] = {{0, 0}, {0, 1}, {1, 1}, {0, 0}, {1, 1}, {1, 0}};

        for(int i = 0; i < 6; i++) {
                int v = batch2d_verts + i;
                batch2d_pos[v * 3 + 0] = xs[order[i][0]];
                batch2d_pos[v * 3 + 1] = ys[order[i][1]];
                batch2d_pos[v * 3 + 2] = 0.0F;
                batch2d_col[v * 4 + 0] = r;
                batch2d_col[v * 4 + 1] = g;
                batch2d_col[v * 4 + 2] = b;
                batch2d_col[v * 4 + 3] = a;
        }
        batch2d_verts += 6;
}

void glx_draw_quad_2d(float x, float y, float w, float h) {
        if(batch2d_enabled) {
                batch2d_add_quad(x, y, w, h);
                return;
        }
        glx_client_state_invalidate();
        glx_stats_draw();
#if defined(GLX_PROGRAMMABLE)
        if(default_shader) {
                float verts[] = {
                        x, y, 0.0f,     x, y - h, 0.0f,   x + w, y - h, 0.0f,
                        x, y, 0.0f,     x + w, y - h, 0.0f, x + w, y, 0.0f,
                };
                glx_use_default_shader();
                glx_ensure_line_quad_vbo();
                if(!line_quad_vbo)
                        return;
                glBindBuffer(GL_ARRAY_BUFFER, line_quad_vbo);
                glBufferData(GL_ARRAY_BUFFER, sizeof(verts), verts, GL_STREAM_DRAW);
                GLint cur_prog;
                cur_prog = (GLint)glx_current_program();
                if(cur_prog == (GLint)default_shader) {
                        glUniform1f(loc_u_HasVertexColor, 0.0F);
                        glUniform4fv(loc_u_Color, 1, gles_current_color);
                        glUniform1f(loc_u_TextureEnabled, 0.0F);
                        glUniform1f(loc_u_LightingEnabled, 0.0F);
                        glUniform1f(loc_u_TexCoordScale, 1.0F);
                }
                glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, (void*)0);
                glEnableVertexAttribArray(0);
                glDrawArrays(GL_TRIANGLES, 0, 6);
                glDisableVertexAttribArray(0);
                glBindBuffer(GL_ARRAY_BUFFER, 0);
                return;
        }
#ifndef OPENGL_CORE
        {
                float verts[] = {
                        x, y,        x, y - h,     x + w, y - h,
                        x, y,        x + w, y - h, x + w, y,
                };
                glBindBuffer(GL_ARRAY_BUFFER, 0);
                GLboolean texture_was_enabled = glIsEnabled(GL_TEXTURE_2D);
                glDisable(GL_TEXTURE_2D);
                glDisableClientState(GL_TEXTURE_COORD_ARRAY);
                glDisableClientState(GL_COLOR_ARRAY);
                glDisableClientState(GL_NORMAL_ARRAY);
                glEnableClientState(GL_VERTEX_ARRAY);
                glVertexPointer(2, GL_FLOAT, 0, verts);
                glDrawArrays(GL_TRIANGLES, 0, 6);
                glDisableClientState(GL_VERTEX_ARRAY);
                if(texture_was_enabled)
                        glEnable(GL_TEXTURE_2D);
        }
#endif
#else
        /* Match the batched and GLES triangles: positive-size HUD quads
           must be CCW even when the world pass leaves back-face culling on. */
        GLboolean texture_was_enabled = glIsEnabled(GL_TEXTURE_2D);
        if(texture_was_enabled)
                glDisable(GL_TEXTURE_2D);
        glBegin(GL_QUADS);
        glVertex2f(x, y);
        glVertex2f(x, y - h);
        glVertex2f(x + w, y - h);
        glVertex2f(x + w, y);
        glEnd();
        if(texture_was_enabled)
                glEnable(GL_TEXTURE_2D);
#endif
}

/* Vertical gradient quad — needed because GLES has no glBegin/glVertex2f
 * (immediate mode never existed in any GLES spec, ES 1.1 included), so a
 * plain glBegin(GL_QUADS) two-color quad has to become a 4-vertex
 * GL_TRIANGLE_STRIP with per-vertex color everywhere but classic desktop GL. */
void glx_draw_gradient_quad_2d(float x, float y, float w, float h, float r1, float g1, float b1, float r2, float g2,
                                                                float b2) {
        glx_client_state_invalidate();
        glx_batch2d_flush();
        glx_stats_draw();
#if defined(GLX_PROGRAMMABLE)
        /* Strip order top-left, bottom-left, top-right, bottom-right. */
        float pos[] = {
                x,     y,     0.0f,
                x,     y - h, 0.0f,
                x + w, y,     0.0f,
                x + w, y - h, 0.0f,
        };
        unsigned char col[] = {
                glx_color_byte(r1), glx_color_byte(g1), glx_color_byte(b1), 255,
                glx_color_byte(r2), glx_color_byte(g2), glx_color_byte(b2), 255,
                glx_color_byte(r1), glx_color_byte(g1), glx_color_byte(b1), 255,
                glx_color_byte(r2), glx_color_byte(g2), glx_color_byte(b2), 255,
        };

        if(glx_programmable_active() && default_shader) {
                glx_use_default_shader();
                unsigned char buf[4 * (3 * sizeof(float) + 4)];
                size_t voff = 4 * 3 * sizeof(float);
                memcpy(buf, pos, voff);
                memcpy(buf + voff, col, sizeof(col));

                glx_ensure_line_quad_vbo();
                if(!line_quad_vbo)
                        return;
                glBindBuffer(GL_ARRAY_BUFFER, line_quad_vbo);
                glBufferData(GL_ARRAY_BUFFER, sizeof(buf), buf, GL_STREAM_DRAW);

                glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, (void*)0);
                glEnableVertexAttribArray(0);
                glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, 0, (void*)voff);
                glEnableVertexAttribArray(1);

                GLint cur_prog;
                cur_prog = (GLint)glx_current_program();
                if(cur_prog == (GLint)default_shader) {
                        glUniform1f(loc_u_HasVertexColor, 1.0F);
                        glUniform1f(loc_u_TextureEnabled, 0.0F);
                        glUniform1f(loc_u_LightingEnabled, 0.0F);
                }

                glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

                glDisableVertexAttribArray(0);
                glDisableVertexAttribArray(1);
                glBindBuffer(GL_ARRAY_BUFFER, 0);

                if(cur_prog == (GLint)default_shader)
                        glUniform1f(loc_u_HasVertexColor, 0.0F);
                return;
        }

#ifndef OPENGL_CORE
        /* ES 1.1 fixed-function fallback */
        float posf[] = {x, y, x, y - h, x + w, y, x + w, y - h};
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        GLboolean texture_was_enabled = glIsEnabled(GL_TEXTURE_2D);
        glDisable(GL_TEXTURE_2D);
        glDisableClientState(GL_TEXTURE_COORD_ARRAY);
        glDisableClientState(GL_NORMAL_ARRAY);
        glEnableClientState(GL_VERTEX_ARRAY);
        glEnableClientState(GL_COLOR_ARRAY);
        glVertexPointer(2, GL_FLOAT, 0, posf);
        glColorPointer(4, GL_UNSIGNED_BYTE, 0, col);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glDisableClientState(GL_VERTEX_ARRAY);
        glDisableClientState(GL_COLOR_ARRAY);
        if(texture_was_enabled)
                glEnable(GL_TEXTURE_2D);
#endif
#else
        /* Same winding and texturing convention as glx_draw_quad_2d(): top-left,
           bottom-left, bottom-right, top-right keeps the quad front-facing under
           GL_CULL_FACE. */
        GLboolean texture_was_enabled = glIsEnabled(GL_TEXTURE_2D);
        if(texture_was_enabled)
                glDisable(GL_TEXTURE_2D);
        glBegin(GL_QUADS);
        glColor3f(r1, g1, b1);
        glVertex2f(x, y);
        glColor3f(r2, g2, b2);
        glVertex2f(x, y - h);
        glColor3f(r2, g2, b2);
        glVertex2f(x + w, y - h);
        glColor3f(r1, g1, b1);
        glVertex2f(x + w, y);
        glEnd();
        if(texture_was_enabled)
                glEnable(GL_TEXTURE_2D);
#endif
}

/* ── Spherical fog ───────────────────────────────────────────────────────── */

/* Which fog mode glx_enable_sphericalfog() actually installed. The teardown
   must undo what was set up, not what the *current* settings say: flipping
   settings.smooth_fog between enable and disable used to leave texture
   generation or lighting fog switched on for the rest of the session. */
enum glx_fog_mode {
        GLX_FOG_MODE_NONE = 0,
        GLX_FOG_MODE_TEXGEN,
        GLX_FOG_MODE_LIGHTING,
        GLX_FOG_MODE_ES_FIXED,
        GLX_FOG_MODE_SHADER,
};
static enum glx_fog_mode glx_fog_mode_installed = GLX_FOG_MODE_NONE;
static bool glx_fog_distance_warned = false;

void glx_enable_sphericalfog() {
        glx_fog_mode_installed = GLX_FOG_MODE_NONE;
        /* Effective render-time fog color. */
        float fc[3];
        fog_color_render(fc);
        /* Every fog variant divides by the render distance. A zero, negative or
           non-finite value produced infinities that reached the GL as a bogus
           uniform; leave the shader fog distance at 0 instead, once. */
        bool have_distance = isfinite(settings.render_distance) && settings.render_distance > 0.0F;
#if !defined(OPENGL_CORE)
        bool have_map_height = have_distance && map_size_y > 0.0F;
#endif
        if(!have_distance && !glx_fog_distance_warned) {
                /* Runs every frame, so say it once per session, not once per frame. */
                glx_fog_distance_warned = true;
                log_warn("Spherical fog skipped: render distance %f is not a finite positive value",
                         settings.render_distance);
        }
#ifdef OPENGL_CORE
        if(default_shader) {
                glx_use_default_shader();
                /* An unusable render distance leaves the fog distance at 0
                   instead of turning it into an infinity. */
                glUniform1f(loc_u_FogDist, have_distance ? 1.0F / settings.render_distance : 0.0F);
                glUniform3f(loc_u_FogColor, fc[0], fc[1], fc[2]);
                glUniform3f(loc_u_Camera, camera_x, camera_y, camera_z);
                if(have_distance)
                        glx_fog_mode_installed = GLX_FOG_MODE_SHADER;
        }
#elif !defined(OPENGL_ES)
#ifdef GLX_PROGRAMMABLE
        if(glx_programmable_active() && default_shader) {
                glx_use_default_shader();
                glUniform1f(loc_u_FogDist, have_distance ? 1.0F / settings.render_distance : 0.0F);
                glUniform3f(loc_u_FogColor, fc[0], fc[1], fc[2]);
                glUniform3f(loc_u_Camera, camera_x, camera_y, camera_z);
                if(have_distance)
                        glx_fog_mode_installed = GLX_FOG_MODE_SHADER;
        } else
#endif
        if(!settings.smooth_fog && have_distance) {
                /* Fixed-function GL has its own global model ambient, in
                   addition to GL_LIGHT0's ambient contribution. */
                float ambient = 0.2F * lighting_sunlight_scale();
                glLightModelfv(GL_LIGHT_MODEL_AMBIENT,
                               (float[]) {ambient, ambient, ambient, 1.0F});
                glActiveTexture(GL_TEXTURE1);
                glEnable(GL_TEXTURE_2D);
                glTexEnvfv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, (float[]) {fc[0], fc[1], fc[2], 1.0F});
                glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_BLEND);
                glBindTexture(GL_TEXTURE_2D, texture_gradient.texture_id);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                glTexGeni(GL_T, GL_TEXTURE_GEN_MODE, GL_EYE_LINEAR);
                glTexGeni(GL_S, GL_TEXTURE_GEN_MODE, GL_EYE_LINEAR);
                glTexGenfv(GL_T, GL_EYE_PLANE,
                                   (float[]) {1.0F / settings.render_distance / 2.0F, 0.0F, 0.0F,
                                                          -camera_x / settings.render_distance / 2.0F + 0.5F});
                glTexGenfv(GL_S, GL_EYE_PLANE,
                                   (float[]) {0.0F, 0.0F, 1.0F / settings.render_distance / 2.0F,
                                                          -camera_z / settings.render_distance / 2.0F + 0.5F});
                glEnable(GL_TEXTURE_GEN_T);
                glEnable(GL_TEXTURE_GEN_S);
                glActiveTexture(GL_TEXTURE0);
                glx_fog_mode_installed = GLX_FOG_MODE_TEXGEN;
        } else if(have_map_height) {
                matrix_push(matrix_model);
                matrix_identity(matrix_model);
                matrix_upload();
                matrix_pop(matrix_model);
                /* Re-upload after pop so GL_MODELVIEW is not left at identity. */
                matrix_upload();

                glEnable(GL_LIGHTING);
                glEnable(GL_LIGHT1);
                glEnable(GL_COLOR_MATERIAL);
                glColorMaterial(GL_FRONT, GL_DIFFUSE);
                glLightModelfv(GL_LIGHT_MODEL_AMBIENT, (float[]) {fc[0], fc[1], fc[2], 1.0F});

glLightfv(GL_LIGHT1, GL_POSITION,
                                   (float[]) {camera_x, (settings.render_distance * map_size_y) / 16.0F, camera_z, 1.0F});
                 glLightfv(GL_LIGHT1, GL_SPOT_DIRECTION, (float[]) {0.0F, -1.0F, 0.0F});
                 float sun = lighting_sunlight_scale();
                 glLightfv(GL_LIGHT1, GL_DIFFUSE, (float[]) {sun, sun, sun, 1.0F});
                 glLightfv(GL_LIGHT1, GL_AMBIENT, (float[]) {-fc[0], -fc[1], -fc[2], 1.0F});
                 glLightf(GL_LIGHT1, GL_SPOT_CUTOFF, atanf(16.0F / map_size_y) / PI * 180.0F);
                 glLightf(GL_LIGHT1, GL_SPOT_EXPONENT, 128.0F);
                 glNormal3f(0.0F, 1.0F, 0.0F);
                glx_fog_mode_installed = GLX_FOG_MODE_LIGHTING;
        }
#elif defined(OPENGL_ES)
        if(gles_version < 2 && have_map_height) {
                /* ES 1.1: use fixed-function fog/lighting */
                matrix_push(matrix_model);
                matrix_identity(matrix_model);
                matrix_upload();
                matrix_pop(matrix_model);
                /* Re-upload after pop so GL_MODELVIEW is not left at identity. */
                matrix_upload();

                glEnable(GL_LIGHTING);
                glEnable(GL_LIGHT1);
                glEnable(GL_COLOR_MATERIAL);
                float amb[4] = {0.0F, 0.0F, 0.0F, 1.0F};
                glLightModelfv(GL_LIGHT_MODEL_AMBIENT, amb);

float lpos[4] = {camera_x, (settings.render_distance * map_size_y) / 16.0F, camera_z, 1.0F};
                 glLightfv(GL_LIGHT1, GL_POSITION, lpos);
                 float dir[3] = {0.0F, -1.0F, 0.0F};
                 glLightfv(GL_LIGHT1, GL_SPOT_DIRECTION, dir);
                 float dif[4] = {0.0F, 0.0F, 0.0F, 1.0F};
                 glLightfv(GL_LIGHT1, GL_DIFFUSE, dif);
                 float sun = lighting_sunlight_scale();
                 float amb2[4] = {sun, sun, sun, 1.0F};
                 glLightfv(GL_LIGHT1, GL_AMBIENT, amb2);
                 glLightf(GL_LIGHT1, GL_SPOT_CUTOFF, atanf(16.0F / map_size_y) / PI * 180.0F);
                 glLightf(GL_LIGHT1, GL_SPOT_EXPONENT, 128.0F);
                 glNormal3f(0.0F, 1.0F, 0.0F);
                glEnable(GL_FOG);
                glFogf(GL_FOG_MODE, GL_LINEAR);
                glFogf(GL_FOG_START, 0.0F);
                glFogf(GL_FOG_END, settings.render_distance);
                glFogfv(GL_FOG_COLOR, (float[]) {fc[0], fc[1], fc[2], 1.0F});
                glx_fog_mode_installed = GLX_FOG_MODE_ES_FIXED;
        }
        if(glx_programmable_active() && default_shader) {
                glx_use_default_shader();
                glUniform1f(loc_u_FogDist, have_distance ? 1.0F / settings.render_distance : 0.0F);
                glUniform3f(loc_u_FogColor, fc[0], fc[1], fc[2]);
                glUniform3f(loc_u_Camera, camera_x, camera_y, camera_z);
                if(have_distance)
                        glx_fog_mode_installed = GLX_FOG_MODE_SHADER;
        }
#endif
        glx_fog = 1;
}

void glx_disable_sphericalfog() {
#ifdef OPENGL_CORE
        if(default_shader) {
                glx_use_default_shader();
                glUniform1f(loc_u_FogDist, 0.0F);
        }
#elif !defined(OPENGL_ES)
#ifdef GLX_PROGRAMMABLE
        if(glx_programmable_active() && default_shader) {
                glx_use_default_shader();
                glUniform1f(loc_u_FogDist, 0.0F);
        } else
#endif
        if(glx_fog_mode_installed == GLX_FOG_MODE_TEXGEN) {
                glLightModelfv(GL_LIGHT_MODEL_AMBIENT,
                               (float[]) {0.2F, 0.2F, 0.2F, 1.0F});
                glActiveTexture(GL_TEXTURE1);
                glDisable(GL_TEXTURE_GEN_T);
                glDisable(GL_TEXTURE_GEN_S);
                glBindTexture(GL_TEXTURE_2D, 0);
                glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
                glDisable(GL_TEXTURE_2D);
                glActiveTexture(GL_TEXTURE0);
        } else if(glx_fog_mode_installed == GLX_FOG_MODE_LIGHTING) {
                glDisable(GL_COLOR_MATERIAL);
                glDisable(GL_LIGHT1);
                glDisable(GL_LIGHTING);
                float a[4] = {0.2F, 0.2F, 0.2F, 1.0F};
                glLightModelfv(GL_LIGHT_MODEL_AMBIENT, a);
        }
#elif defined(OPENGL_ES)
        if(glx_fog_mode_installed == GLX_FOG_MODE_ES_FIXED) {
                /* Undo what the matching enable branch installed. */
                glDisable(GL_FOG);
                glDisable(GL_COLOR_MATERIAL);
                glDisable(GL_LIGHT1);
                glDisable(GL_LIGHTING);
                float a[4] = {0.2F, 0.2F, 0.2F, 1.0F};
                glLightModelfv(GL_LIGHT_MODEL_AMBIENT, a);
        }
        if(glx_programmable_active() && default_shader) {
                glx_use_default_shader();
                glUniform1f(loc_u_FogDist, 0.0F);
        }
#endif
        glx_fog = 0;
}
