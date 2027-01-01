/*
 * Forward terrain/model lighting.
 *
 * Strict GLSL 330 is used by the Core renderer, with desktop GLSL 120 and
 * OpenGL ES 2.0 variants retained for fallback builds. Up to four short-lived
 * point lights are selected per frame; OpenGL 1.x disables this subsystem.
 */

#include <math.h>
#include <string.h>

#include "common.h"
#include "camera.h"
#include "chunk.h"
#include "config.h"
#include "glx.h"
#include "lighting.h"
#include "map.h"
#include "matrix.h"
#include "network.h"
#include "daytime_weather.h"
#include "flashlight_ext.h"
#include "player.h"
#include "shadow.h"
#include "texture.h"
#include "window.h"
#include "sky.h"
#include "daytime_weather.h"

/* A single atomic byte avoids a worker-thread race on fog_color[] while
 * meshing. GPU-lit geometry reads the new level each frame without a rebuild. */
static unsigned int sky_level = 255U;
static unsigned int last_baked_level = 255U;
static double last_sky_remesh = -1000.0;

float lighting_sunlight_scale(void) {
        unsigned int level = __atomic_load_n(&sky_level, __ATOMIC_RELAXED);
        /* Daytime and Weather: at night the sun casts no light and no shadow.
           Dynamic lights are added separately in the shaders and do not read
           this, so they stay as bright as by day. */
        float daylight = settings.sunlight_intensity * 0.01F * ((float)level / 255.0F)
               * daytime_weather_sunlight();
        return daylight + lightning_flash_intensity() * 0.85F;
}

void lighting_update_sky_color(float r, float g, float b) {
        unsigned int level = lighting_sky_level(r, g, b);
        __atomic_store_n(&sky_level, level, __ATOMIC_RELAXED);
        /* Only fallback meshes bake daylight. Throttle their rebuilds during
         * gradual night/day transitions; Core/programmable paths are live. */
        if(!lighting_world_supported() && network_connected && !network_map_transfer
           && (level > last_baked_level ? level - last_baked_level : last_baked_level - level) >= 20U) {
                double now = window_time();
                if(now - last_sky_remesh >= 5.0) {
                        last_baked_level = level;
                        last_sky_remesh = now;
                        chunk_rebuild_all();
                }
        } else if(lighting_world_supported()) {
                last_baked_level = level;
        }
}

#define LIGHTING_FLASH_CAPACITY 32
/* Tracers and the nearest session-glowing blocks share this transient queue;
 * the shader still receives only the four most relevant final lights. */
#define LIGHTING_SUBMISSION_CAPACITY 64

struct lighting_flash {
        float position[3];
        float color[3];
        float radius;
        float intensity;
        float duration;
        double started;
        unsigned int generation;
        bool active;
};

struct lighting_frame_light {
        float position[3];
        float color[3];
        float radius;
        float intensity;
        float score;
        /* A remote spotlight uses a negative radius as a type tag and its
           light RGB slots for direction. The compact spot color/cone array
           carries the server-defined beam parameters separately. */
        float direction[3];
        float spot_color[3];
        float cone_cos;
        bool spotlight;
};

struct lighting_flashlight {
        float position[3];
        float direction[3];
        double turned_on;
        bool enabled;
        bool frame_active;
        bool direction_initialized;
};

static struct lighting_flash flashes[LIGHTING_FLASH_CAPACITY];
static struct lighting_frame_light submitted_lights[LIGHTING_SUBMISSION_CAPACITY];
static struct lighting_frame_light frame_lights[LIGHTING_SHADER_LIGHTS];
static int submitted_light_count;
static int frame_light_count;
static unsigned int flash_generation;
static struct lighting_flashlight flashlight;

struct lighting_uniform_frame {
        float position_radius[LIGHTING_SHADER_LIGHTS * 4];
        float color_intensity[LIGHTING_SHADER_LIGHTS * 4];
        float flashlight_direction[4];
        float spot_color_cone[LIGHTING_SHADER_LIGHTS * 4];
};
static struct lighting_uniform_frame frame_uniforms;
static bool frame_uniforms_valid;
/* Cached per-frame constants of lighting_particle_light(); see below. */
static bool particle_frame_valid;
static float normalized_sun[3], last_sun[3];
static bool normalized_sun_valid;

/* Cached by input values, not merely by frame: callers that update sun_dir
   between render passes still receive the current direction. */
static const float* lighting_normalized_sun(void) {
        if(!normalized_sun_valid || sun_dir[0] != last_sun[0]
           || sun_dir[1] != last_sun[1] || sun_dir[2] != last_sun[2]) {
                memcpy(last_sun, sun_dir, sizeof(last_sun));
                float length = sqrtf(sun_dir[0] * sun_dir[0] + sun_dir[1] * sun_dir[1] + sun_dir[2] * sun_dir[2]);
                if(length < 0.0001F) length = 1.0F;
                for(int i = 0; i < 3; i++) normalized_sun[i] = sun_dir[i] / length;
                normalized_sun_valid = true;
        }
        return normalized_sun;
}
/* Keep an emissive lamp tip for every remote player, including those whose
 * projected illumination did not fit in this frame's four shader slots. */
static struct {
        bool active;
        float position[3];
} remote_flashlights[PLAYERS_MAX];

static GLuint world_program;
static GLint previous_program;
static bool world_shader_active;
static bool world_uses_explicit_attributes;
static bool previous_explicit_attributes;
static bool world_normal_map_bound;
static GLint previous_active_texture = GL_TEXTURE0;
static GLint previous_texture1;

static GLint uniform_mvp = -1;
static GLint uniform_model = -1;
static GLint uniform_texture = -1;
static GLint uniform_texture_enabled = -1;
static GLint uniform_normal_map = -1;
static GLint uniform_normal_map_enabled = -1;
static GLint uniform_sun_direction = -1;
static GLint uniform_sun_color = -1;
static GLint uniform_camera = -1;
static GLint uniform_fog_distance = -1;
static GLint uniform_fog_color = -1;
static GLint uniform_light_position_radius = -1;
static GLint uniform_light_color_intensity = -1;
static GLint uniform_flashlight_direction = -1;
static GLint uniform_spot_color_cone = -1;

#ifndef GLX_PROGRAMMABLE
/* Desktop compatibility meshes use legacy glVertex/glNormal/glColor arrays, so
 * neither the Core/ES default shader nor the GLSL 330 terrain shader can draw
 * them. Keep their small GLSL 120 light consumer separate from the terrain pass. */
static GLuint model_program;
static GLuint model_previous_program;
static bool model_shader_failed;
static const char* model_vertex_shader =
        "#version 120\n"
        "uniform mat4 u_Model;\n"
        "varying vec3 v_WorldPosition;\n"
        "varying vec3 v_WorldNormal;\n"
        "varying vec4 v_Color;\n"
        "void main() {\n"
        "    v_WorldPosition = (u_Model * gl_Vertex).xyz;\n"
        "    v_WorldNormal = normalize((u_Model * vec4(gl_Normal, 0.0)).xyz);\n"
        "    v_Color = gl_Color;\n"
        "    gl_Position = gl_ModelViewProjectionMatrix * gl_Vertex;\n"
        "}\n";
static const char* model_fragment_shader =
        "#version 120\n"
        "uniform vec3 u_Tint;\n"
        "uniform vec3 u_SunDirection;\n"
        "uniform float u_SunIntensity;\n"
        "uniform float u_LightScale;\n"
        "uniform vec4 u_LightPositionRadius[4];\n"
        "uniform vec4 u_LightColorIntensity[4];\n"
        "uniform vec4 u_SpotColorCone[4];\n"
        "uniform vec4 u_FlashlightDirection;\n"
        "uniform vec3 u_Camera;\n"
        "uniform float u_FogDistance;\n"
        "uniform vec3 u_FogColor;\n"
        "varying vec3 v_WorldPosition;\n"
        "varying vec3 v_WorldNormal;\n"
        "varying vec4 v_Color;\n"
        "void main() {\n"
        "    vec3 normal = normalize(v_WorldNormal);\n"
        "    float diffuse_sun = max(dot(normal, normalize(u_SunDirection)), 0.0);\n"
        "    vec3 light = vec3((0.5 + 0.5 * diffuse_sun) * u_SunIntensity * u_LightScale);\n"
        "    bool flashlight_active = u_FlashlightDirection.w >= 0.0;\n"
        "    for(int i = 0; i < 4; ++i) {\n"
        "        vec4 pr = u_LightPositionRadius[i];\n"
        "        vec4 ci = u_LightColorIntensity[i];\n"
        "        if(ci.a > 0.0 && (i != 3 || !flashlight_active)) {\n"
        "            vec3 delta = pr.xyz - v_WorldPosition;\n"
        "            float distance_to_light = length(delta);\n"
        "            float ratio = distance_to_light / max(abs(pr.w), 0.0001);\n"
        "            float attenuation = clamp(1.0 - ratio, 0.0, 1.0);\n"
        "            attenuation *= attenuation;\n"
        "            vec3 direction = delta / max(distance_to_light, 0.0001);\n"
        "            float facing = 0.18 + 0.82 * max(dot(normal, direction), 0.0);\n"
        "            if(pr.w < 0.0) {\n"
        "                float cone = smoothstep(u_SpotColorCone[i].w, mix(u_SpotColorCone[i].w, 1.0, 0.15),\n"
        "                                        dot(-direction, normalize(ci.rgb)));\n"
        "                float fill = clamp(1.0 - distance_to_light / 10.0, 0.0, 1.0);\n"
        "                fill = 0.30 * fill * fill * attenuation;\n"
        "                light += u_SpotColorCone[i].rgb * ci.a * (cone * (attenuation + fill) + 0.5 * fill) * facing;\n"
        "            } else {\n"
        "                light += ci.rgb * ci.a * attenuation * facing;\n"
        "            }\n"
        "        }\n"
        "    }\n"
        "    if(flashlight_active) {\n"
        "        vec4 pr = u_LightPositionRadius[3];\n"
        "        vec4 ci = u_LightColorIntensity[3];\n"
        "        vec3 from_light = v_WorldPosition - pr.xyz;\n"
        "        float distance_to_light = length(from_light);\n"
        "        vec3 direction = from_light / max(distance_to_light, 0.0001);\n"
        "        float cone = smoothstep(u_SpotColorCone[3].w, mix(u_SpotColorCone[3].w, 1.0, 0.15),\n"
        "                                dot(direction, normalize(u_FlashlightDirection.xyz)));\n"
        "        float range = clamp(1.0 - distance_to_light / max(pr.w, 0.0001), 0.0, 1.0);\n"
        "        range *= range;\n"
        "        float diffuse = max(dot(normal, -direction), 0.0);\n"
        "        float fill = clamp(1.0 - distance_to_light / 10.0, 0.0, 1.0);\n"
        "        fill = 0.30 * fill * fill * range;\n"
        "        light += u_SpotColorCone[3].rgb * ci.a * (cone * (range + fill) + 0.5 * fill) * (0.18 + 0.82 * diffuse);\n"
        "    }\n"
        "    vec3 color = v_Color.rgb * u_Tint * light;\n"
        "    float distance_fog = clamp(length(v_WorldPosition.xz - u_Camera.xz) * u_FogDistance, 0.0, 1.0);\n"
        "    float fog = distance_fog * distance_fog * (3.0 - 2.0 * distance_fog);\n"
        "    gl_FragColor = vec4(mix(color, u_FogColor, fog), 1.0);\n"
        "}\n";
#endif

#if defined(OPENGL_ES) || defined(OPENGL_CORE)
static const char* world_vertex_shader =
#ifdef OPENGL_CORE
        "#version 120\n"
#endif
        "attribute vec4 a_Position;\n"
        "attribute vec4 a_Color;\n"
        "attribute vec2 a_TexCoord;\n"
        "attribute vec3 a_Normal;\n"
        "uniform mat4 u_MVP;\n"
        "uniform mat4 u_Model;\n"
        "varying vec4 v_Color;\n"
        "varying vec2 v_TexCoord;\n"
        "varying vec3 v_WorldPosition;\n"
        "varying vec3 v_WorldNormal;\n"
        "void main(void) {\n"
        "    vec4 world = u_Model * a_Position;\n"
        "    v_Color = a_Color;\n"
        "    v_TexCoord = a_TexCoord;\n"
        "    v_WorldPosition = world.xyz;\n"
        "    v_WorldNormal = normalize((u_Model * vec4(a_Normal, 0.0)).xyz);\n"
        "    gl_Position = u_MVP * a_Position;\n"
        "}\n";
#else
/* Compatibility built-ins let this shader consume the renderer's existing
 * glVertexPointer/glColorPointer/glNormalPointer arrays.  That is intentional:
 * replacing those arrays with VAOs is a later, independently testable step. */
static const char* world_vertex_shader =
        "#version 120\n"
        "uniform mat4 u_MVP;\n"
        "uniform mat4 u_Model;\n"
        "varying vec4 v_Color;\n"
        "varying vec2 v_TexCoord;\n"
        "varying vec3 v_WorldPosition;\n"
        "varying vec3 v_WorldNormal;\n"
        "void main(void) {\n"
        "    vec4 world = u_Model * gl_Vertex;\n"
        "    v_Color = gl_Color;\n"
        "    v_TexCoord = gl_MultiTexCoord0.xy;\n"
        "    v_WorldPosition = world.xyz;\n"
        "    v_WorldNormal = normalize((u_Model * vec4(gl_Normal, 0.0)).xyz);\n"
        "    gl_Position = u_MVP * gl_Vertex;\n"
        "}\n";
#endif

static const char* world_fragment_shader =
#ifdef OPENGL_ES
        "precision mediump float;\n"
#else
        "#version 120\n"
#endif
        "uniform sampler2D u_Texture;\n"
        "uniform float u_TextureEnabled;\n"
        "uniform sampler2D u_NormalMap;\n"
        "uniform float u_NormalMapEnabled;\n"
        "uniform vec3 u_SunDirection;\n"
        /* u_SunColor.r is the daylight percentage (original red = 1).
           Reuse it for ambient terrain light rather than spend another ES2 uniform. */
        "uniform vec3 u_SunColor;\n"
        "uniform vec3 u_Camera;\n"
        "uniform float u_FogDistance;\n"
        "uniform vec3 u_FogColor;\n"
        "uniform vec4 u_LightPositionRadius[4];\n"
        "uniform vec4 u_LightColorIntensity[4];\n"
        "uniform vec4 u_SpotColorCone[4];\n"
        "uniform vec4 u_FlashlightDirection;\n"
        "varying vec4 v_Color;\n"
        "varying vec2 v_TexCoord;\n"
        "varying vec3 v_WorldPosition;\n"
        "varying vec3 v_WorldNormal;\n"
        "void main(void) {\n"
        "    vec4 base = v_Color;\n"
        "    if(u_TextureEnabled > 0.5)\n"
        "        base *= texture2D(u_Texture, v_TexCoord);\n"
        "    vec3 normal = normalize(v_WorldNormal);\n"
        "    if(u_NormalMapEnabled > 0.5) {\n"
        "        vec3 mapped = texture2D(u_NormalMap, v_TexCoord).xyz * 2.0 - 1.0;\n"
        /* Approximate basis from the geometric normal, not UV tangents;
           directional normal-map details may rotate across voxel faces. */
        "        vec3 tangent = abs(normal.y) < 0.9 ? normalize(cross(vec3(0.0, 1.0, 0.0), normal)) : vec3(1.0, 0.0, 0.0);\n"
        "        vec3 bitangent = normalize(cross(normal, tangent));\n"
        "        normal = normalize(tangent * mapped.x + bitangent * mapped.y + normal * mapped.z);\n"
        "    }\n"
        "    vec3 added = vec3(0.0);\n"
        "    bool flashlight_active = u_FlashlightDirection.w >= 0.0;\n"
        "    for(int i = 0; i < 4; ++i) {\n"
        "        vec4 position_radius = u_LightPositionRadius[i];\n"
        "        vec4 color_intensity = u_LightColorIntensity[i];\n"
        "        if(color_intensity.a > 0.0 && (i != 3 || !flashlight_active)) {\n"
        "            vec3 to_light = position_radius.xyz - v_WorldPosition;\n"
        "            float radius = max(abs(position_radius.w), 0.0001);\n"
        "            vec3 scaled_to_light = to_light / radius;\n"
        "            float distance_ratio = length(scaled_to_light);\n"
        "            float attenuation = clamp(1.0 - distance_ratio, 0.0, 1.0);\n"
        "            attenuation *= attenuation;\n"
        "            vec3 light_direction = scaled_to_light / max(distance_ratio, 0.0001);\n"
        "            float diffuse = max(dot(normal, light_direction), 0.0);\n"
        "            float facing = 0.18 + 0.82 * diffuse;\n"
        "            if(position_radius.w < 0.0) {\n"
        "                float cone = smoothstep(u_SpotColorCone[i].w, mix(u_SpotColorCone[i].w, 1.0, 0.15),\n"
        "                                        dot(-light_direction, normalize(color_intensity.rgb)));\n"
        "                float fill = clamp(1.0 - distance_ratio * radius / 10.0, 0.0, 1.0);\n"
        "                fill = 0.30 * fill * fill * attenuation;\n"
        "                added += u_SpotColorCone[i].rgb * color_intensity.a\n"
        "                         * (cone * (attenuation + fill) + 0.5 * fill) * facing;\n"
        "            } else {\n"
        "                added += color_intensity.rgb * color_intensity.a * attenuation * facing;\n"
        "            }\n"
        "        }\n"
        "    }\n"
        "    if(flashlight_active) {\n"
        "        vec4 pr = u_LightPositionRadius[3];\n"
        "        vec4 ci = u_LightColorIntensity[3];\n"
        "        vec3 from_light = v_WorldPosition - pr.xyz;\n"
        "        float light_distance = length(from_light);\n"
        "        vec3 ray_direction = from_light / max(light_distance, 0.0001);\n"
        "        float cone = smoothstep(u_SpotColorCone[3].w, mix(u_SpotColorCone[3].w, 1.0, 0.15),\n"
        "                                dot(ray_direction, normalize(u_FlashlightDirection.xyz)));\n"
        "        float range = clamp(1.0 - light_distance / max(pr.w, 0.0001), 0.0, 1.0);\n"
        "        range *= range;\n"
        "        float diffuse = max(dot(normal, -ray_direction), 0.0);\n"
        "        float fill = clamp(1.0 - light_distance / 10.0, 0.0, 1.0);\n"
        "        fill = 0.30 * fill * fill * range;\n"
        "        added += u_SpotColorCone[3].rgb * ci.a * (cone * (range + fill) + 0.5 * fill) * (0.18 + 0.82 * diffuse);\n"
        "    }\n"
        "    vec3 sun_direction = normalize(u_SunDirection);\n"
        "    float sun_diffuse = max(dot(normal, sun_direction), 0.0);\n"
        "    vec3 lit = (0.86 + 0.14 * sun_diffuse) * u_SunColor.r + added;\n"
        /* Emission is keyed to vertex alpha, not texture-multiplied base
           alpha: texture transparency does not change the marker. A glowing
           surface remains bright even when the sun or point lights are dim. */
        "    float emissive = 1.0 - step(0.9995, v_Color.a);\n"
        "    base.rgb *= mix(lit, vec3(1.25), emissive);\n"
        "    float fog_distance = clamp(length((v_WorldPosition.xz - u_Camera.xz) * u_FogDistance), 0.0, 1.0);\n"
        "    float fog = fog_distance * fog_distance * (3.0 - 2.0 * fog_distance);\n"
        "    gl_FragColor = vec4(mix(base.rgb, u_FogColor, fog), base.a);\n"
        "}\n";

#ifndef OPENGL_ES
/* Dedicated GLSL 330 terrain shaders for the strict desktop Core path. */
static const char* world_vertex_shader_330 =
        "#version 330 core\n"
        "layout(location = 0) in vec4 a_Position;\n"
        "layout(location = 1) in vec4 a_Color;\n"
        "layout(location = 2) in vec2 a_TexCoord;\n"
        "layout(location = 3) in vec3 a_Normal;\n"
        "uniform mat4 u_MVP;\n"
        "uniform mat4 u_Model;\n"
        "out vec4 v_Color;\n"
        "out vec2 v_TexCoord;\n"
        "out vec3 v_WorldPosition;\n"
        "out vec3 v_WorldNormal;\n"
        "void main(void) {\n"
        "    vec4 world = u_Model * a_Position;\n"
        "    v_Color = a_Color;\n"
        "    v_TexCoord = a_TexCoord;\n"
        "    v_WorldPosition = world.xyz;\n"
        "    v_WorldNormal = normalize((u_Model * vec4(a_Normal, 0.0)).xyz);\n"
        "    gl_Position = u_MVP * a_Position;\n"
        "}\n";

static const char* world_fragment_shader_330 =
        "#version 330 core\n"
        "uniform sampler2D u_Texture;\n"
        "uniform float u_TextureEnabled;\n"
        "uniform sampler2D u_NormalMap;\n"
        "uniform float u_NormalMapEnabled;\n"
        "uniform vec3 u_SunDirection;\n"
        "uniform vec3 u_SunColor;\n"
        "uniform vec3 u_Camera;\n"
        "uniform float u_FogDistance;\n"
        "uniform vec3 u_FogColor;\n"
        "uniform vec4 u_LightPositionRadius[4];\n"
        "uniform vec4 u_LightColorIntensity[4];\n"
        "uniform vec4 u_SpotColorCone[4];\n"
        "uniform vec4 u_FlashlightDirection;\n"
        "uniform sampler2D u_ShadowMap;\n"
        "uniform mat4 u_ShadowMatrix;\n"
        "uniform float u_ShadowTexel;\n"
        "uniform float u_ShadowIntensity;\n"
        "uniform float u_ShadowEnabled;\n"
        "in vec4 v_Color;\n"
        "in vec2 v_TexCoord;\n"
        "in vec3 v_WorldPosition;\n"
        "in vec3 v_WorldNormal;\n"
        "layout(location = 0) out vec4 out_Color;\n"
        "float terrain_shadow(vec3 world_position, vec3 geometric_normal, vec3 sun_direction) {\n"
        "    if(u_ShadowEnabled < 0.5) return 1.0;\n"
        "    vec4 light_clip = u_ShadowMatrix * vec4(world_position, 1.0);\n"
        "    if(abs(light_clip.w) < 0.0001) return 1.0;\n"
        "    vec3 projected = light_clip.xyz / light_clip.w * 0.5 + 0.5;\n"
        "    if(any(lessThan(projected, vec3(0.0))) || any(greaterThan(projected, vec3(1.0)))) return 1.0;\n"
        "    float slope = 1.0 - max(dot(geometric_normal, sun_direction), 0.0);\n"
        "    float bias = max(0.00018, 0.0012 * slope);\n"
        "    float visible = 0.0;\n"
        "    for(int y = -1; y <= 1; ++y) {\n"
        "        for(int x = -1; x <= 1; ++x) {\n"
        "            vec2 offset = vec2(float(x), float(y)) * u_ShadowTexel;\n"
        "            float closest = texture(u_ShadowMap, projected.xy + offset).r;\n"
        "            visible += projected.z - bias <= closest ? 1.0 : 0.0;\n"
        "        }\n"
        "    }\n"
        "    float pcf = visible / 9.0;\n"
        "    float edge = max(abs(projected.x - 0.5), abs(projected.y - 0.5)) * 2.0;\n"
        "    pcf = mix(pcf, 1.0, smoothstep(0.86, 1.0, edge));\n"
        "    return mix(1.0, pcf, clamp(u_ShadowIntensity, 0.0, 1.0));\n"
        "}\n"
        "void main(void) {\n"
        "    vec4 base = v_Color;\n"
        "    if(u_TextureEnabled > 0.5)\n"
        "        base *= texture(u_Texture, v_TexCoord);\n"
        "    vec3 geometric_normal = normalize(v_WorldNormal);\n"
        "    vec3 normal = geometric_normal;\n"
        "    if(u_NormalMapEnabled > 0.5) {\n"
        "        vec3 mapped = texture(u_NormalMap, v_TexCoord).xyz * 2.0 - 1.0;\n"
        /* Approximate basis from the geometric normal, not UV tangents;
           directional normal-map details may rotate across voxel faces. */
        "        vec3 tangent = abs(normal.y) < 0.9 ? normalize(cross(vec3(0.0, 1.0, 0.0), normal)) : vec3(1.0, 0.0, 0.0);\n"
        "        vec3 bitangent = normalize(cross(normal, tangent));\n"
        "        normal = normalize(tangent * mapped.x + bitangent * mapped.y + normal * mapped.z);\n"
        "    }\n"
        "    vec3 added = vec3(0.0);\n"
        "    bool flashlight_active = u_FlashlightDirection.w >= 0.0;\n"
        "    for(int i = 0; i < 4; ++i) {\n"
        "        vec4 position_radius = u_LightPositionRadius[i];\n"
        "        vec4 color_intensity = u_LightColorIntensity[i];\n"
        "        if(color_intensity.a > 0.0 && (i != 3 || !flashlight_active)) {\n"
        "            vec3 to_light = position_radius.xyz - v_WorldPosition;\n"
        "            float radius = max(abs(position_radius.w), 0.0001);\n"
        "            vec3 scaled_to_light = to_light / radius;\n"
        "            float distance_ratio = length(scaled_to_light);\n"
        "            float attenuation = 1.0 - smoothstep(0.0, 1.0, distance_ratio);\n"
        "            attenuation *= attenuation;\n"
        "            vec3 light_direction = scaled_to_light / max(distance_ratio, 0.0001);\n"
        "            float diffuse = max(dot(normal, light_direction), 0.0);\n"
        "            float facing = 0.18 + 0.82 * diffuse;\n"
        "            if(position_radius.w < 0.0) {\n"
        "                float cone = smoothstep(u_SpotColorCone[i].w, mix(u_SpotColorCone[i].w, 1.0, 0.15),\n"
        "                                        dot(-light_direction, normalize(color_intensity.rgb)));\n"
        "                float fill = clamp(1.0 - distance_ratio * radius / 10.0, 0.0, 1.0);\n"
        "                fill = 0.30 * fill * fill * attenuation;\n"
        "                added += u_SpotColorCone[i].rgb * color_intensity.a\n"
        "                         * (cone * (attenuation + fill) + 0.5 * fill) * facing;\n"
        "            } else {\n"
        "                added += color_intensity.rgb * color_intensity.a * attenuation * facing;\n"
        "            }\n"
        "        }\n"
        "    }\n"
        "    if(flashlight_active) {\n"
        "        vec4 pr = u_LightPositionRadius[3];\n"
        "        vec4 ci = u_LightColorIntensity[3];\n"
        "        vec3 from_light = v_WorldPosition - pr.xyz;\n"
        "        float light_distance = length(from_light);\n"
        "        vec3 ray_direction = from_light / max(light_distance, 0.0001);\n"
        "        float cone = smoothstep(u_SpotColorCone[3].w, mix(u_SpotColorCone[3].w, 1.0, 0.15),\n"
        "                                dot(ray_direction, normalize(u_FlashlightDirection.xyz)));\n"
        "        float range = 1.0 - smoothstep(0.0, 1.0, light_distance / max(pr.w, 0.0001));\n"
        "        range *= range;\n"
        "        float diffuse = max(dot(normal, -ray_direction), 0.0);\n"
        "        float fill = clamp(1.0 - light_distance / 10.0, 0.0, 1.0);\n"
        "        fill = 0.30 * fill * fill * range;\n"
        "        added += u_SpotColorCone[3].rgb * ci.a * (cone * (range + fill) + 0.5 * fill) * (0.18 + 0.82 * diffuse);\n"
        "    }\n"
        "    vec3 sun_direction = normalize(u_SunDirection);\n"
        "    float sun_diffuse = max(dot(normal, sun_direction), 0.0);\n"
        "    float shadow_visibility = terrain_shadow(v_WorldPosition, geometric_normal, sun_direction);\n"
        "    vec3 albedo = base.rgb;\n"
        "    vec3 lit = (0.86 + 0.14 * sun_diffuse) * shadow_visibility * u_SunColor.r + added;\n"
        /* See the GLSL 120 shader: the marker alpha means "this surface is the
           light", including when the sun is down or the world is in shadow. */
        "    float emissive = 1.0 - step(0.9995, v_Color.a);\n"
        "    base.rgb = albedo * mix(lit, vec3(1.25), emissive);\n"
        "    float fog_distance = clamp(length((v_WorldPosition.xz - u_Camera.xz) * u_FogDistance), 0.0, 1.0);\n"
        "    float fog = fog_distance * fog_distance * (3.0 - 2.0 * fog_distance);\n"
        "    out_Color = vec4(mix(base.rgb, u_FogColor, fog), base.a);\n"
        "}\n";
#endif

static void lighting_cache_uniforms(void) {
        uniform_mvp = glx_uniform_location(world_program, "u_MVP");
        uniform_model = glx_uniform_location(world_program, "u_Model");
        uniform_texture = glx_uniform_location(world_program, "u_Texture");
        uniform_texture_enabled = glx_uniform_location(world_program, "u_TextureEnabled");
        uniform_normal_map = glx_uniform_location(world_program, "u_NormalMap");
        uniform_normal_map_enabled = glx_uniform_location(world_program, "u_NormalMapEnabled");
        uniform_sun_direction = glx_uniform_location(world_program, "u_SunDirection");
        uniform_sun_color = glx_uniform_location(world_program, "u_SunColor");
        uniform_camera = glx_uniform_location(world_program, "u_Camera");
        uniform_fog_distance = glx_uniform_location(world_program, "u_FogDistance");
        uniform_fog_color = glx_uniform_location(world_program, "u_FogColor");
        uniform_light_position_radius = glx_uniform_location(world_program, "u_LightPositionRadius[0]");
        uniform_light_color_intensity = glx_uniform_location(world_program, "u_LightColorIntensity[0]");
        uniform_flashlight_direction = glx_uniform_location(world_program, "u_FlashlightDirection");
        uniform_spot_color_cone = glx_uniform_location(world_program, "u_SpotColorCone[0]");
}

static bool lighting_world_program_required(void) {
        if(settings.dynamic_lights)
                return true;
#ifdef OPENGL_CORE
        /* Live sun shadows share the terrain shader, but are an independent
           visual setting: turning point lights off must not silently replace
           them with baked terrain-only shading. */
        return settings.shadow_quality && settings.shadow_intensity > 0.0F;
#else
        return false;
#endif
}

bool lighting_init(void) {
        memset(flashes, 0, sizeof(flashes));
        memset(remote_flashlights, 0, sizeof(remote_flashlights));
        memset(&flashlight, 0, sizeof(flashlight));
        submitted_light_count = 0;
        frame_light_count = 0;
        flash_generation = 0;

        bool dynamic_enabled = settings.dynamic_lights != 0;
        bool ready = lighting_set_enabled(dynamic_enabled);
        if(!dynamic_enabled)
                log_info("Dynamic point lights disabled by configuration");
        return ready;
}

bool lighting_set_enabled(bool enabled) {
        frame_uniforms_valid = false;
        particle_frame_valid = false;
        settings.dynamic_lights = enabled ? 1 : 0;
        if(!enabled) {
                memset(flashes, 0, sizeof(flashes));
                memset(remote_flashlights, 0, sizeof(remote_flashlights));
                submitted_light_count = 0;
                frame_light_count = 0;
                flash_generation = 0;
                lighting_flashlight_reset();
        }

        if(!lighting_world_program_required()) {
                if(world_shader_active)
                        lighting_world_end();
                if(world_program) {
                        glx_delete_program(world_program);
                        world_program = 0;
                }
                world_uses_explicit_attributes = false;
#ifdef GLX_PROGRAMMABLE
                /* The default model shader survives this subsystem. Clear its
                   point arrays immediately instead of waiting for another frame. */
                lighting_apply_program((unsigned int)glx_default_shader_program());
#endif
                return false;
        }
        if(world_program) {
#ifdef GLX_PROGRAMMABLE
                lighting_apply_program((unsigned int)glx_default_shader_program());
#endif
                return lighting_supported();
        }

#ifdef OPENGL_ES
        if(gles_version < 2) {
                log_warn("Dynamic lights unavailable: OpenGL ES 2.0 is required");
                settings.dynamic_lights = 0;
                return false;
        }
#else
        if(!glx_version) {
                log_warn("World lighting unavailable: OpenGL 2.0 shaders are required");
                settings.dynamic_lights = 0;
                return false;
        }
#endif

        const char* vertex_shader = world_vertex_shader;
        const char* fragment_shader = world_fragment_shader;
        bool use_glsl_330 = false;
#ifdef OPENGL_CORE
        use_glsl_330 = true;
#elif !defined(OPENGL_ES)
        /* Display lists expose compatibility built-ins rather than generic
           attributes, even when the compatibility context itself is 3.3+. */
        use_glsl_330 = glx_version_at_least(3, 3) && !settings.force_displaylist;
#endif
        world_uses_explicit_attributes = use_glsl_330;
#ifndef OPENGL_ES
        if(use_glsl_330) {
                vertex_shader = world_vertex_shader_330;
                fragment_shader = world_fragment_shader_330;
        }
#endif

        world_program = (GLuint)glx_shader(vertex_shader, fragment_shader);
        if(!world_program) {
                log_error("World-lighting shader failed; using the established terrain renderer");
                settings.dynamic_lights = 0;
                return false;
        }

        lighting_cache_uniforms();
        GLint active_program = 0;
        active_program = (GLint)glx_current_program();
        glx_use_program(world_program);
        if(uniform_texture >= 0)
                glUniform1i(uniform_texture, 0);
        if(uniform_normal_map >= 0)
                glUniform1i(uniform_normal_map, 1);
        glx_use_program((GLuint)active_program);

#ifdef OPENGL_ES
        const char* shader_path = "GLSL ES 100";
#else
        const char* shader_path = use_glsl_330 ? "GLSL 330" : "GLSL 120";
#endif
        log_info("World lighting ready (%d point-light slots, %s path)",
                 LIGHTING_SHADER_LIGHTS, shader_path);
        return lighting_supported();
}

void lighting_deinit(void) {
        frame_uniforms_valid = false;
        particle_frame_valid = false;
        normalized_sun_valid = false;
        if(world_shader_active)
                lighting_world_end();
#ifndef GLX_PROGRAMMABLE
        if(model_program) {
                glx_delete_program(model_program);
                model_program = 0;
        }
        model_shader_failed = false;
        model_previous_program = 0;
#endif
        if(world_program) {
                glx_delete_program(world_program);
                world_program = 0;
        }
        memset(flashes, 0, sizeof(flashes));
        memset(remote_flashlights, 0, sizeof(remote_flashlights));
        memset(submitted_lights, 0, sizeof(submitted_lights));
        memset(frame_lights, 0, sizeof(frame_lights));
        memset(&flashlight, 0, sizeof(flashlight));
        submitted_light_count = 0;
        frame_light_count = 0;
        flash_generation = 0;
        world_shader_active = false;
        world_normal_map_bound = false;
        world_uses_explicit_attributes = false;
}

bool lighting_supported(void) {
        return settings.dynamic_lights && world_program != 0;
}

bool lighting_world_supported(void) {
        if(!world_program || !lighting_world_program_required())
                return false;
#ifndef OPENGL_CORE
        /* The explicit-attribute path cannot shade legacy display lists. */
        if(world_uses_explicit_attributes && settings.force_displaylist)
                return false;
#endif
        return true;
}

bool lighting_flashlight_toggle(void) {
        frame_uniforms_valid = false;
        particle_frame_valid = false;
        if(!lighting_supported())
                return false;
        flashlight.enabled = !flashlight.enabled;
        flashlight.turned_on = window_time();
        flashlight.frame_active = false;
        flashlight.direction_initialized = false;
        return true;
}

bool lighting_flashlight_enabled(void) { return flashlight.enabled; }

void lighting_flashlight_set_server_state(bool enabled) {
        if(flashlight.enabled == enabled) return;
        frame_uniforms_valid = false;
        particle_frame_valid = false;
        flashlight.enabled = enabled;
        flashlight.turned_on = window_time();
        flashlight.frame_active = false;
        flashlight.direction_initialized = false;
}


void lighting_flashlight_reset(void) {
        frame_uniforms_valid = false;
        particle_frame_valid = false;
        memset(&flashlight, 0, sizeof(flashlight));
}

void lighting_flashlight_update(float dt, bool usable,
                                float x, float y, float z,
                                float direction_x, float direction_y, float direction_z) {
        frame_uniforms_valid = false;
        particle_frame_valid = false;
        flashlight.frame_active = false;
        if(!flashlight.enabled || !usable || !lighting_supported())
                return;
        if(flashlight_ext_negotiated()) {
                struct flashlight_beam beam = flashlight_ext_beam(local_player_id);
                if(!beam.reach || !beam.cone) return;
        }

        float target_length = sqrtf(direction_x * direction_x + direction_y * direction_y
                                    + direction_z * direction_z);
        if(!isfinite(target_length) || target_length < 0.0001F ||
           !isfinite(x) || !isfinite(y) || !isfinite(z))
                return;
        direction_x /= target_length;
        direction_y /= target_length;
        direction_z /= target_length;

        if(!flashlight.direction_initialized) {
                flashlight.direction[0] = direction_x;
                flashlight.direction[1] = direction_y;
                flashlight.direction[2] = direction_z;
                flashlight.direction_initialized = true;
        } else {
                /* Match OpenSpades' responsive-but-weighted flashlight aim: cap
                   angular lag, then converge exponentially independent of FPS. */
                float dx = direction_x - flashlight.direction[0];
                float dy = direction_y - flashlight.direction[1];
                float dz = direction_z - flashlight.direction[2];
                float difference = sqrtf(dx * dx + dy * dy + dz * dz);
                if(difference > 0.1F) {
                        float excess = (difference - 0.1F) / difference;
                        flashlight.direction[0] += dx * excess;
                        flashlight.direction[1] += dy * excess;
                        flashlight.direction[2] += dz * excess;
                }
                float blend = 1.0F - powf(1.0e-6F, fmaxf(dt, 0.0F));
                flashlight.direction[0] += (direction_x - flashlight.direction[0]) * blend;
                flashlight.direction[1] += (direction_y - flashlight.direction[1]) * blend;
                flashlight.direction[2] += (direction_z - flashlight.direction[2]) * blend;
                float length = sqrtf(flashlight.direction[0] * flashlight.direction[0]
                                     + flashlight.direction[1] * flashlight.direction[1]
                                     + flashlight.direction[2] * flashlight.direction[2]);
                if(length > 0.0001F) {
                        flashlight.direction[0] /= length;
                        flashlight.direction[1] /= length;
                        flashlight.direction[2] /= length;
                }
        }

        /* Offset the source just ahead of and slightly below the eye so near
           surfaces do not clip the cone at the camera plane. */
        flashlight.position[0] = x + flashlight.direction[0] * 0.10F;
        flashlight.position[1] = y + flashlight.direction[1] * 0.10F - 0.05F;
        flashlight.position[2] = z + flashlight.direction[2] * 0.10F;
        flashlight.frame_active = true;
}

void lighting_add_flash(float x, float y, float z, float red, float green, float blue,
                        float radius, float intensity, float duration) {
        /* isfinite() first: every comparison below is false for NaN, so a NaN
           radius would pass all three and poison this frame's light uniforms. */
        if(!settings.flash_lights || !lighting_supported()
           || !isfinite(radius) || !isfinite(intensity) || !isfinite(duration)
           || radius <= 0.0F || intensity <= 0.0F || duration <= 0.0F)
                return;

        int slot = -1;
        unsigned int oldest_generation = ~0u;
        int oldest_slot = 0;
        for(int i = 0; i < LIGHTING_FLASH_CAPACITY; i++) {
                if(!flashes[i].active) {
                        slot = i;
                        break;
                }
                if(flashes[i].generation < oldest_generation) {
                        oldest_generation = flashes[i].generation;
                        oldest_slot = i;
                }
        }
        if(slot < 0)
                slot = oldest_slot;

        struct lighting_flash* flash = &flashes[slot];
        flash->position[0] = x;
        flash->position[1] = y;
        flash->position[2] = z;
        flash->color[0] = fmaxf(red, 0.0F);
        flash->color[1] = fmaxf(green, 0.0F);
        flash->color[2] = fmaxf(blue, 0.0F);
        flash->radius = radius;
        flash->intensity = intensity;
        flash->duration = duration;
        flash->started = window_time();
        flash->generation = ++flash_generation;
        flash->active = true;
}

void lighting_submit_point(float x, float y, float z, float red, float green, float blue,
                           float radius, float intensity) {
        if(!lighting_supported() || !isfinite(radius) || !isfinite(intensity)
           || radius <= 0.0F || intensity <= 0.0F)
                return;

        int slot = submitted_light_count;
        if(slot >= LIGHTING_SUBMISSION_CAPACITY) {
                /* The queue is deliberately fixed-size. If a future caller can
                   exceed it, retain the strongest raw emitters rather than
                   allocating in the render loop. View relevance is still
                   decided later alongside persistent flashes. */
                slot = 0;
                float weakest = submitted_lights[0].intensity * submitted_lights[0].radius
                                * submitted_lights[0].radius;
                for(int i = 1; i < LIGHTING_SUBMISSION_CAPACITY; i++) {
                        float strength = submitted_lights[i].intensity * submitted_lights[i].radius
                                         * submitted_lights[i].radius;
                        if(strength < weakest) {
                                weakest = strength;
                                slot = i;
                        }
                }
                if(intensity * radius * radius <= weakest)
                        return;
        } else {
                submitted_light_count++;
        }

        struct lighting_frame_light* light = &submitted_lights[slot];
        light->position[0] = x;
        light->position[1] = y;
        light->position[2] = z;
        light->color[0] = fmaxf(red, 0.0F);
        light->color[1] = fmaxf(green, 0.0F);
        light->color[2] = fmaxf(blue, 0.0F);
        light->radius = radius;
        light->intensity = intensity;
        light->spotlight = false;
        light->score = 0.0F;
}

static void lighting_insert_frame_light(const struct lighting_frame_light* candidate) {
        /* Slot 3 becomes the local spotlight while it is active. The same
           bounded selection still picks the three most relevant world lights. */
        int capacity = flashlight.frame_active ? LIGHTING_SHADER_LIGHTS - 1 : LIGHTING_SHADER_LIGHTS;
        if(frame_light_count < capacity) {
                frame_lights[frame_light_count++] = *candidate;
                return;
        }

        int weakest = 0;
        for(int i = 1; i < frame_light_count; i++)
                if(frame_lights[i].score < frame_lights[weakest].score)
                        weakest = i;

        if(candidate->score > frame_lights[weakest].score)
                frame_lights[weakest] = *candidate;
}

static void lighting_consider_point(const struct lighting_frame_light* source,
                                    float view_x, float view_y, float view_z) {
        struct lighting_frame_light candidate = *source;
        /* The map wraps in X/Z. Chunks across an edge are rendered as
           translated copies, so move each light to the corresponding nearest
           copy as well or lights would disappear at seams. */
        if(map_size_x > 0)
                candidate.position[0] += roundf((view_x - candidate.position[0]) / map_size_x) * map_size_x;
        if(map_size_z > 0)
                candidate.position[2] += roundf((view_z - candidate.position[2]) / map_size_z) * map_size_z;

        float dx = candidate.position[0] - view_x;
        float dy = candidate.position[1] - view_y;
        float dz = candidate.position[2] - view_z;
        float distance_sq = dx * dx + dy * dy + dz * dz;
        float radius_sq = candidate.radius * candidate.radius;
        /* Prefer bright nearby lights, but do not discard a large light merely
           because its centre is just outside its own radius. */
        candidate.score = candidate.intensity * radius_sq / (radius_sq + distance_sq);
        lighting_insert_frame_light(&candidate);
}

/* Explosions in one place are as bright as one, not as all of them together:
   ten at once whited the screen out. Each gives up the part of its light that
   the others near it bring already; one on its own keeps all of it. */
#define LIGHTING_EXPLOSION_RADIUS 20.0F /* from here on a flash is an explosion's, not a gun's */
static void lighting_share_explosions(double now, float share[LIGHTING_FLASH_CAPACITY]) {
        float level[LIGHTING_FLASH_CAPACITY];
        for(int i = 0; i < LIGHTING_FLASH_CAPACITY; i++) {
                const struct lighting_flash* flash = &flashes[i];
                float life = 1.0F - (float)(now - flash->started) / flash->duration;
                share[i] = 1.0F;
                level[i] = flash->active && flash->radius >= LIGHTING_EXPLOSION_RADIUS && life > 0.0F
                        ? flash->intensity * fminf(life * life, 1.0F) : 0.0F;
        }
        for(int i = 0; i < LIGHTING_FLASH_CAPACITY; i++) {
                if(level[i] <= 0.0F)
                        continue;
                float sum = level[i];
                for(int j = 0; j < LIGHTING_FLASH_CAPACITY; j++) {
                        if(j == i || level[j] <= 0.0F)
                                continue;
                        float dx = flashes[i].position[0] - flashes[j].position[0];
                        float dy = flashes[i].position[1] - flashes[j].position[1];
                        float dz = flashes[i].position[2] - flashes[j].position[2];
                        float apart = sqrtf(dx * dx + dy * dy + dz * dz) / (flashes[i].radius + flashes[j].radius);
                        sum += level[j] * fmaxf(1.0F - apart, 0.0F);
                }
                share[i] = level[i] / sum;
        }
}

void lighting_prepare_frame(double now, float view_x, float view_y, float view_z) {
        frame_uniforms_valid = false;
        particle_frame_valid = false;
        int pending_count = submitted_light_count;
        submitted_light_count = 0;
        frame_light_count = 0;
        memset(remote_flashlights, 0, sizeof(remote_flashlights));
        if(!lighting_supported())
                return;

        if(settings.flash_lights) {
                float share[LIGHTING_FLASH_CAPACITY];
                lighting_share_explosions(now, share);
                for(int i = 0; i < LIGHTING_FLASH_CAPACITY; i++) {
                        struct lighting_flash* flash = &flashes[i];
                        if(!flash->active)
                                continue;

                        float age = (float)(now - flash->started);
                        if(age < 0.0F)
                                age = 0.0F;
                        if(age >= flash->duration) {
                                flash->active = false;
                                continue;
                        }

                        float life = 1.0F - age / flash->duration;
                        struct lighting_frame_light source = {0};
                        memcpy(source.position, flash->position, sizeof(source.position));
                        memcpy(source.color, flash->color, sizeof(source.color));
                        source.radius = flash->radius;
                        source.intensity = flash->intensity * life * life * share[i];
                        source.score = 0.0F;
                        lighting_consider_point(&source, view_x, view_y, view_z);
                }
        } else {
                /* Make the user-facing toggle immediate instead of allowing a
                   previously queued explosion to linger for its remaining life. */
                memset(flashes, 0, sizeof(flashes));
        }

        for(int i = 0; i < pending_count; i++)
                lighting_consider_point(&submitted_lights[i], view_x, view_y, view_z);

        if((settings.all_player_flashlights || flashlight_ext_negotiated()) && network_connected && !network_map_transfer) {
                /* On V1 servers use only server-lit players; legacy servers
                   retain the optional all-player approximation. Both use
                   the existing four-slot relevance selection. */
                float alpha = settings.render_interpolation ? physics_tick_alpha : 1.0F;
                for(int i = 0; i < PLAYERS_MAX; i++) {
                        if(i == local_player_id || !players[i].connected || !players[i].alive
                           || (flashlight_ext_negotiated() ? !flashlight_ext_on(i)
                                                         : players[i].team == TEAM_SPECTATOR))
                                continue;
                        const struct Player* p = &players[i];
                        float dx = p->orientation_smooth.x;
                        float dy = p->orientation_smooth.y;
                        float dz = p->orientation_smooth.z;
                        float length = sqrtf(dx * dx + dy * dy + dz * dz);
                        if(!(length >= 0.0001F && length < 100.0F)) {
                                dx = p->orientation.x;
                                dy = p->orientation.y;
                                dz = p->orientation.z;
                                length = sqrtf(dx * dx + dy * dy + dz * dz);
                        }
                        if(!(length >= 0.0001F && length < 100.0F))
                                continue;
                        dx /= length;
                        dy /= length;
                        dz /= length;

                        float ex = p->physics.eye.x;
                        float ey = p->physics.eye.y;
                        float ez = p->physics.eye.z;
                        if(settings.render_interpolation) {
                                ex = p->prev_eye.x + (ex - p->prev_eye.x) * alpha;
                                ey = p->prev_eye.y + (ey - p->prev_eye.y) * alpha;
                                ez = p->prev_eye.z + (ez - p->prev_eye.z) * alpha;
                        }
                        if(settings.net_smooth_corrections) {
                                ex += p->net_offset.x;
                                ey += p->net_offset.y;
                                ez += p->net_offset.z;
                        }
                        struct lighting_frame_light source = {0};
                        source.position[0] = ex + dx * 0.10F;
                        source.position[1] = ey + player_height(p) - 0.25F + dy * 0.10F - 0.05F;
                        source.position[2] = ez + dz * 0.10F;
                        source.direction[0] = dx;
                        source.direction[1] = dy;
                        source.direction[2] = dz;
                        struct flashlight_beam beam = flashlight_ext_beam(i);
                        if(!beam.reach || !beam.cone) continue;
                        /* Flicker: the beam and its glare go dark together. */
                        if(flashlight_ext_dark(i, now)) continue;
                        source.radius = beam.reach;
                        source.spot_color[0] = beam.red / 255.0F;
                        source.spot_color[1] = beam.green / 255.0F;
                        source.spot_color[2] = beam.blue / 255.0F;
                        source.cone_cos = cosf(beam.cone * (PI / 512.0F));
                        /* V1 RGB values are linear light levels, not just a
                           hue. Do not amplify a negotiated server's light with
                           the legacy flashlight or dynamic-light multipliers. */
                        source.intensity = flashlight_ext_negotiated() ? 1.0F : 1.5F;
                        source.spotlight = true;
                        if(!(fabsf(source.position[0]) < 1.0e6F)
                           || !(fabsf(source.position[1]) < 1.0e6F)
                           || !(fabsf(source.position[2]) < 1.0e6F))
                                continue;
                        remote_flashlights[i].active = true;
                        /* Put the visible tip just beyond the face so the
                           player's own head does not depth-occlude it. The
                           projected light still originates at the eye. */
                        remote_flashlights[i].position[0] = source.position[0] + dx * 0.35F;
                        remote_flashlights[i].position[1] = source.position[1] + dy * 0.35F;
                        remote_flashlights[i].position[2] = source.position[2] + dz * 0.35F;
                        lighting_consider_point(&source, view_x, view_y, view_z);
                }
        }
}

bool lighting_remote_flashlight_position(int player_id, float position[3]) {
        if(!position || player_id < 0 || player_id >= PLAYERS_MAX
           || !(settings.all_player_flashlights || flashlight_ext_negotiated()) || !lighting_supported()
           || !network_connected || network_map_transfer
           || !remote_flashlights[player_id].active)
                return false;
        memcpy(position, remote_flashlights[player_id].position, sizeof(remote_flashlights[player_id].position));
        return true;
}

static float lighting_color_luma(const float color[3]) {
        return 0.30F * color[0] + 0.59F * color[1] + 0.11F * color[2];
}

/* lighting_particle_light() runs once per mote per frame in a storm, so the
   frame-constant parts -- daylight, the per-light luminance and intensity, and
   the local flashlight's beam cone, fade and colour -- are cached here and
   rebuilt whenever the frame's lights are invalidated. */
struct lighting_particle_frame {
        float sun;
        int light_count;
        float luma[LIGHTING_SHADER_LIGHTS];
        float intensity[LIGHTING_SHADER_LIGHTS];
        bool flashlight_active;
        float flashlight_strength;
        float flashlight_reach;
        float flashlight_cone_cos;
        float flashlight_position[3];
        float flashlight_direction[3];
};
static struct lighting_particle_frame particle_frame;

static void lighting_particle_frame_build(void) {
        struct lighting_particle_frame* f = &particle_frame;
        memset(f, 0, sizeof(*f));
        f->sun = lighting_sunlight_scale();
        particle_frame_valid = true;
        if(!lighting_supported())
                return;
        const bool negotiated = flashlight_ext_negotiated();
        const float multiplier = fmaxf(1.0F, fminf(10.0F, settings.dynamic_light_intensity));
        f->light_count = frame_light_count < LIGHTING_SHADER_LIGHTS
                ? frame_light_count : LIGHTING_SHADER_LIGHTS;
        for(int i = 0; i < f->light_count; i++) {
                const struct lighting_frame_light* source = &frame_lights[i];
                f->luma[i] = lighting_color_luma(source->spotlight ? source->spot_color : source->color);
                f->intensity[i] = source->intensity
                        * ((source->spotlight && negotiated) ? 1.0F : multiplier);
        }
        if(!flashlight.frame_active)
                return;
        const struct flashlight_beam beam = flashlight_ext_beam((unsigned int)local_player_id);
        if(!(beam.reach > 0) || !beam.cone)
                return;
        float brightness = negotiated ? 1.0F : 1.5F;
        const double now = window_time();
        if(flashlight_ext_dark((unsigned int)local_player_id, now))
                brightness = 0.0F;
        const float age = fmaxf((float)(now - flashlight.turned_on), 0.0F);
        brightness *= 1.0F - expf(-age * 5.0F);
        brightness *= negotiated ? 1.0F : multiplier;
        if(!(brightness > 0.0F))
                return;
        const float spot[3] = {beam.red / 255.0F, beam.green / 255.0F, beam.blue / 255.0F};
        f->flashlight_active = true;
        f->flashlight_strength = brightness * lighting_color_luma(spot);
        f->flashlight_reach = (float)beam.reach;
        f->flashlight_cone_cos = cosf((float)beam.cone * (PI / 512.0F));
        for(int i = 0; i < 3; i++) {
                f->flashlight_position[i] = flashlight.position[i];
                f->flashlight_direction[i] = flashlight.direction[i];
        }
}

/* Scalar light level at a world point for unlit geometry: particles, snow and
   dust billboards. Mirrors the lighting shaders without a surface normal --
   daylight plus every point light, remote spotlight and the local flashlight
   reaching that point. This is what stops billboards from keeping daylight
   colours in a night map, and lets a beam pick out the particles inside it. */
float lighting_particle_light(float x, float y, float z) {
        if(!particle_frame_valid)
                lighting_particle_frame_build();
        const struct lighting_particle_frame* f = &particle_frame;
        float light = f->sun;
        if(!isfinite(x) || !isfinite(y) || !isfinite(z))
                return light;
        if(!f->light_count && !f->flashlight_active)
                return light;
        for(int i = 0; i < f->light_count; i++) {
                const struct lighting_frame_light* source = &frame_lights[i];
                const float radius = fabsf(source->radius);
                if(!(radius > 0.0001F) || !(f->intensity[i] > 0.0F))
                        continue;
                const float dx = source->position[0] - x;
                const float dy = source->position[1] - y;
                const float dz = source->position[2] - z;
                const float distance_sq = dx * dx + dy * dy + dz * dz;
                if(distance_sq >= radius * radius)
                        continue;
                const float distance = sqrtf(distance_sq);
                float attenuation = 1.0F - distance / radius;
                attenuation *= attenuation;
                if(source->spotlight) {
                        /* Same cone/fill profile as the spotlight shaders, with the
                           fragment treated as facing the light. */
                        const float inv = 1.0F / (distance > 0.0001F ? distance : 0.0001F);
                        const float axis = -(dx * source->direction[0] + dy * source->direction[1]
                                             + dz * source->direction[2]) * inv;
                        const float edge = source->cone_cos + (1.0F - source->cone_cos) * 0.15F;
                        float cone = edge > source->cone_cos
                                ? (axis - source->cone_cos) / (edge - source->cone_cos) : 0.0F;
                        if(cone < 0.0F) cone = 0.0F;
                        if(cone > 1.0F) cone = 1.0F;
                        cone = cone * cone * (3.0F - 2.0F * cone);
                        float fill = 1.0F - distance / 10.0F;
                        if(fill < 0.0F) fill = 0.0F;
                        fill = 0.30F * fill * fill * attenuation;
                        light += f->luma[i] * f->intensity[i]
                                * (cone * (attenuation + fill) + 0.5F * fill);
                        continue;
                }
                light += f->luma[i] * f->intensity[i] * attenuation;
        }
        if(f->flashlight_active) {
                const float reach = f->flashlight_reach;
                const float dx = x - f->flashlight_position[0];
                const float dy = y - f->flashlight_position[1];
                const float dz = z - f->flashlight_position[2];
                const float distance_sq = dx * dx + dy * dy + dz * dz;
                if(distance_sq < reach * reach) {
                        const float distance = sqrtf(distance_sq);
                        const float inv = 1.0F / (distance > 0.0001F ? distance : 0.0001F);
                        const float axis = (dx * f->flashlight_direction[0]
                                            + dy * f->flashlight_direction[1]
                                            + dz * f->flashlight_direction[2]) * inv;
                        const float cone_cos = f->flashlight_cone_cos;
                        const float edge = cone_cos + (1.0F - cone_cos) * 0.15F;
                        float cone = edge > cone_cos
                                ? (axis - cone_cos) / (edge - cone_cos) : 0.0F;
                        if(cone < 0.0F) cone = 0.0F;
                        if(cone > 1.0F) cone = 1.0F;
                        cone = cone * cone * (3.0F - 2.0F * cone);
                        float range = 1.0F - distance / reach;
                        range *= range;
                        float fill = 1.0F - distance / 10.0F;
                        if(fill < 0.0F) fill = 0.0F;
                        fill = 0.30F * fill * fill * range;
                        light += f->flashlight_strength
                                * (cone * (range + fill) + 0.5F * fill);
                }
        }
        return light;
}

unsigned int lighting_particle_color(unsigned int color, float x, float y, float z) {
        float light = lighting_particle_light(x, y, z);
        if(!(light > 0.0F))
                light = 0.0F;
        if(light > 1.5F)
                light = 1.5F;
        int r = (int)((float)((color >> 0) & 0xFF) * light);
        int g = (int)((float)((color >> 8) & 0xFF) * light);
        int b = (int)((float)((color >> 16) & 0xFF) * light);
        if(r > 255) r = 255;
        if(g > 255) g = 255;
        if(b > 255) b = 255;
        return (color & 0xFF000000u) | ((unsigned int)b << 16) | ((unsigned int)g << 8)
                | (unsigned int)r;
}

static void lighting_build_uniform_arrays(float* position_radius, float* color_intensity,
                                          float flashlight_direction[4], float spot_color_cone[LIGHTING_SHADER_LIGHTS * 4], double now) {
        memset(position_radius, 0, sizeof(float) * LIGHTING_SHADER_LIGHTS * 4);
        memset(color_intensity, 0, sizeof(float) * LIGHTING_SHADER_LIGHTS * 4);
        memset(spot_color_cone, 0, sizeof(float) * LIGHTING_SHADER_LIGHTS * 4);
        flashlight_direction[0] = 0.0F;
        flashlight_direction[1] = 0.0F;
        flashlight_direction[2] = 1.0F;
        flashlight_direction[3] = -1.0F;
        if(!lighting_supported())
                return;

        float intensity_multiplier = fmaxf(1.0F, fminf(10.0F, settings.dynamic_light_intensity));
        for(int i = 0; i < frame_light_count; i++) {
                position_radius[i * 4 + 0] = frame_lights[i].position[0];
                position_radius[i * 4 + 1] = frame_lights[i].position[1];
                position_radius[i * 4 + 2] = frame_lights[i].position[2];
                position_radius[i * 4 + 3] = frame_lights[i].spotlight
                        ? -frame_lights[i].radius : frame_lights[i].radius;
                for(int axis = 0; axis < 3; axis++)
                        color_intensity[i * 4 + axis] = frame_lights[i].spotlight
                                ? frame_lights[i].direction[axis] : frame_lights[i].color[axis];
                color_intensity[i * 4 + 3] = frame_lights[i].intensity
                        * ((frame_lights[i].spotlight && flashlight_ext_negotiated())
                           ? 1.0F : intensity_multiplier);
                if(frame_lights[i].spotlight) {
                        for(int axis = 0; axis < 3; ++axis)
                                spot_color_cone[i * 4 + axis] = frame_lights[i].spot_color[axis];
                        spot_color_cone[i * 4 + 3] = frame_lights[i].cone_cos;
                }
        }

        if(flashlight.frame_active) {
                const int i = LIGHTING_SHADER_LIGHTS - 1;
                float age = fmaxf((float)(now - flashlight.turned_on), 0.0F);
                float fade = 1.0F - expf(-age * 5.0F);
                float brightness = flashlight_ext_negotiated() ? 1.0F : 1.5F;
                position_radius[i * 4 + 0] = flashlight.position[0];
                position_radius[i * 4 + 1] = flashlight.position[1];
                position_radius[i * 4 + 2] = flashlight.position[2];
                struct flashlight_beam beam = flashlight_ext_beam(local_player_id);
                if(flashlight_ext_dark(local_player_id, now))
                        brightness = 0.0F;
                position_radius[i * 4 + 3] = beam.reach;
                spot_color_cone[i * 4 + 0] = beam.red / 255.0F;
                spot_color_cone[i * 4 + 1] = beam.green / 255.0F;
                spot_color_cone[i * 4 + 2] = beam.blue / 255.0F;
                spot_color_cone[i * 4 + 3] = cosf(beam.cone * (PI / 512.0F));
                /* RGB for spotlights comes from spot_color_cone; these
                   unused components must not impose a fixed warm tint. */
                color_intensity[i * 4 + 3] = brightness * fade
                        * (flashlight_ext_negotiated() ? 1.0F : intensity_multiplier);
                flashlight_direction[0] = flashlight.direction[0];
                flashlight_direction[1] = flashlight.direction[1];
                flashlight_direction[2] = flashlight.direction[2];
                flashlight_direction[3] = spot_color_cone[i * 4 + 3];
        }
}

/* Rebuild lazily after preparation or a flashlight/lighting state change.
   One timestamp keeps flicker and fade consistent across all draws this frame. */
static const struct lighting_uniform_frame* lighting_frame_uniforms(void) {
        if(!frame_uniforms_valid) {
                lighting_build_uniform_arrays(frame_uniforms.position_radius, frame_uniforms.color_intensity,
                                              frame_uniforms.flashlight_direction, frame_uniforms.spot_color_cone,
                                              window_time());
                frame_uniforms_valid = true;
        }
        return &frame_uniforms;
}

void lighting_apply_program(unsigned int program) {
        if(!program)
                return;
        GLint previous = 0;
        previous = (GLint)glx_current_program();
        glx_use_program((GLuint)program);

        const struct lighting_uniform_frame* uniforms = lighting_frame_uniforms();
        const float* position_radius = uniforms->position_radius;
        const float* color_intensity = uniforms->color_intensity;
        const float* flashlight_direction = uniforms->flashlight_direction;
        const float* spot_color_cone = uniforms->spot_color_cone;
        GLint location = glx_uniform_location((GLuint)program, "u_LightPositionRadius[0]");
        if(location >= 0)
                glUniform4fv(location, LIGHTING_SHADER_LIGHTS, position_radius);
        location = glx_uniform_location((GLuint)program, "u_LightColorIntensity[0]");
        if(location >= 0)
                glUniform4fv(location, LIGHTING_SHADER_LIGHTS, color_intensity);
        location = glx_uniform_location((GLuint)program, "u_SpotColorCone[0]");
        if(location >= 0)
                glUniform4fv(location, LIGHTING_SHADER_LIGHTS, spot_color_cone);
        location = glx_uniform_location((GLuint)program, "u_FlashlightDirection");
        if(location >= 0)
                glUniform4fv(location, 1, flashlight_direction);

        const float* sun_direction = lighting_normalized_sun();
        location = glx_uniform_location((GLuint)program, "u_SunDirection");
        if(location >= 0)
                glUniform3f(location, sun_direction[0], sun_direction[1], sun_direction[2]);
        location = glx_uniform_location((GLuint)program, "u_SunColor");
        if(location >= 0) {
                float sun = lighting_sunlight_scale();
                glUniform3f(location, sun, 0.94F * sun, 0.82F * sun);
        }
        location = glx_uniform_location((GLuint)program, "u_SunIntensity");
        if(location >= 0)
                glUniform1f(location, lighting_sunlight_scale());
        /* Only glx.c's default shader declares this; the world program does not,
           so the lookup is -1 there and the ambient stays with the world shader's
           own sun term. Keep it for the entity/model/water paths, which follow the
           map's day/night level. */
        location = glx_uniform_location((GLuint)program, "u_AmbientLight");
        if(location >= 0) {
                float sun = lighting_sunlight_scale();
                glUniform3f(location, 0.68F * sun, 0.72F * sun, 0.80F * sun);
        }

        glx_use_program((GLuint)previous);
}

bool lighting_model_begin(float sun_visibility) {
#ifndef GLX_PROGRAMMABLE
        if(!lighting_supported() || glx_uses_explicit_attributes())
                return false;
        if(!model_program && !model_shader_failed) {
                model_program = (GLuint)glx_shader(model_vertex_shader, model_fragment_shader);
                if(!model_program) {
                        model_shader_failed = true;
                        log_warn("KV6 mesh lighting shader unavailable; using fixed-function sunlight");
                }
        }
        if(!model_program)
                return false;

        model_previous_program = glx_current_program();
        glx_use_program(model_program);
        lighting_apply_program(model_program);
        GLint location = glx_uniform_location(model_program, "u_LightScale");
        if(location >= 0)
                glUniform1f(location, fmaxf(sun_visibility, 0.0F));
        location = glx_uniform_location(model_program, "u_Camera");
        if(location >= 0)
                glUniform3f(location, camera_x, camera_y, camera_z);
        location = glx_uniform_location(model_program, "u_FogDistance");
        if(location >= 0)
                glUniform1f(location,
                            glx_fog && settings.render_distance > 0.0F ? 1.0F / settings.render_distance : 0.0F);
        location = glx_uniform_location(model_program, "u_FogColor");
        if(location >= 0) {
                float color[3];
                fog_color_render(color);
                glUniform3f(location, color[0], color[1], color[2]);
        }
        lighting_model_tint(1.0F, 1.0F, 1.0F);
        location = glx_uniform_location(model_program, "u_Model");
        if(location >= 0)
                glUniformMatrix4fv(location, 1, GL_FALSE, (float*)matrix_model);
        return true;
#else
        (void)sun_visibility;
        return false;
#endif
}

void lighting_model_tint(float red, float green, float blue) {
#ifndef GLX_PROGRAMMABLE
        if(model_program && glx_current_program() == model_program) {
                GLint location = glx_uniform_location(model_program, "u_Tint");
                if(location >= 0)
                        glUniform3f(location, red, green, blue);
        }
#else
        (void)red; (void)green; (void)blue;
#endif
}

void lighting_model_end(void) {
#ifndef GLX_PROGRAMMABLE
        if(model_program)
                glx_use_program(model_previous_program);
#endif
}

void lighting_world_update_matrices(void) {
        if(!world_shader_active || !world_program)
                return;

        mat4 model_view;
        mat4 mvp;
        glmc_mat4_mul(matrix_view, matrix_model, model_view);
        glmc_mat4_mul(matrix_projection, model_view, mvp);
        if(uniform_mvp >= 0)
                glUniformMatrix4fv(uniform_mvp, 1, GL_FALSE, (float*)mvp);
        if(uniform_model >= 0)
                glUniformMatrix4fv(uniform_model, 1, GL_FALSE, (float*)matrix_model);
}

bool lighting_world_begin(bool textured) {
        if(!lighting_world_supported() || world_shader_active)
                return false;
        world_normal_map_bound = false;
        bool has_normal_map = textured && texture_blocks_normal_map_ready;
        /* Keep one stable terrain baseline while lighting is enabled. Switching
           shaders only for the lifetime of a flash changes the global sunlight
           response and causes a visible full-world brightness pulse. */
        /* The GLSL 330 shader consumes generic attributes and therefore cannot
         * draw legacy display lists.  Keep that opt-in compatibility setting on
         * the proven GLSL 120 path instead of producing missing terrain. */
#ifndef OPENGL_CORE
        if(world_uses_explicit_attributes && settings.force_displaylist)
                return false;
#endif

        previous_program = (GLint)glx_current_program();
        previous_explicit_attributes = glx_uses_explicit_attributes();
        if(world_uses_explicit_attributes)
                glx_set_explicit_attributes(true);
        glx_use_program(world_program);
        world_shader_active = true;
        glGetIntegerv(GL_ACTIVE_TEXTURE, &previous_active_texture);
        glActiveTexture(GL_TEXTURE0);

        const struct lighting_uniform_frame* uniforms = lighting_frame_uniforms();
        const float* position_radius = uniforms->position_radius;
        const float* color_intensity = uniforms->color_intensity;
        const float* flashlight_direction = uniforms->flashlight_direction;
        const float* spot_color_cone = uniforms->spot_color_cone;

        if(uniform_light_position_radius >= 0)
                glUniform4fv(uniform_light_position_radius, LIGHTING_SHADER_LIGHTS, position_radius);
        if(uniform_light_color_intensity >= 0)
                glUniform4fv(uniform_light_color_intensity, LIGHTING_SHADER_LIGHTS, color_intensity);
        if(uniform_flashlight_direction >= 0)
                glUniform4fv(uniform_flashlight_direction, 1, flashlight_direction);
        if(uniform_spot_color_cone >= 0)
                glUniform4fv(uniform_spot_color_cone, LIGHTING_SHADER_LIGHTS, spot_color_cone);
        if(uniform_texture_enabled >= 0)
                glUniform1f(uniform_texture_enabled, textured ? 1.0F : 0.0F);
        bool use_normal_map = has_normal_map;
        world_normal_map_bound = use_normal_map;
        if(uniform_normal_map_enabled >= 0)
                glUniform1f(uniform_normal_map_enabled, use_normal_map ? 1.0F : 0.0F);
        if(use_normal_map) {
                /* Texture unit 1 can hold the legacy spherical-fog gradient.
                   Preserve the binding instead of silently breaking water/model
                   draws when the terrain pass ends. */
                glActiveTexture(GL_TEXTURE1);
                glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous_texture1);
                glBindTexture(GL_TEXTURE_2D, texture_blocks_normal.texture_id);
                glActiveTexture(GL_TEXTURE0);
        }
        const float* sun_direction = lighting_normalized_sun();
        if(uniform_sun_direction >= 0)
                glUniform3f(uniform_sun_direction, sun_direction[0], sun_direction[1], sun_direction[2]);
        float sun = lighting_sunlight_scale();
        if(uniform_sun_color >= 0)
                glUniform3f(uniform_sun_color, sun, 0.94F * sun, 0.82F * sun);
        if(uniform_camera >= 0)
                glUniform3f(uniform_camera, camera_x, camera_y, camera_z);
        if(uniform_fog_distance >= 0)
                glUniform1f(uniform_fog_distance,
                            glx_fog && settings.render_distance > 0.0F ? 1.0F / settings.render_distance : 0.0F);
        if(uniform_fog_color >= 0) {
                float color[3];
                fog_color_render(color);
                glUniform3f(uniform_fog_color, color[0], color[1], color[2]);
        }
        lighting_world_update_matrices();
        shadow_apply_program((unsigned int)world_program);
        return true;
}

void lighting_world_end(void) {
        if(!world_shader_active)
                return;
        shadow_finish_program();
        if(world_normal_map_bound) {
                glActiveTexture(GL_TEXTURE1);
                glBindTexture(GL_TEXTURE_2D, (GLuint)previous_texture1);
                world_normal_map_bound = false;
        }
        glActiveTexture((GLenum)previous_active_texture);
        glx_use_program((GLuint)previous_program);
        glx_set_explicit_attributes(previous_explicit_attributes);
        world_shader_active = false;
}
