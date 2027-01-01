/* The puffs of a server's smoke: how they look and sound.
 * KyroSpades is GPL-3.0-or-later. See LICENSE.
 */
#include <math.h>
#include <stdlib.h>

#include "common.h"
#include "camera.h"
#include "demo.h"
#include "glx.h"
#include "lighting.h"
#include "matrix.h"
#include "smoke_puff.h"
#include "sound.h"
#include "tesselator.h"
#include "texture.h"

/* One texture, four tiles: three balls of smoke and a plain white one. */
#define TILE 128
#define SHEET (TILE * 2)
#define NEAR_EDGE 0.35F /* a puff is never drawn nearer the eye than this */

static unsigned char sheet_pixels[SHEET * SHEET * 4];
static struct texture sheet;
static struct tesselator tess;
static bool ready;

static float lattice(int x, int y, unsigned int seed) {
    unsigned int h = (unsigned int)x * 374761393U + (unsigned int)y * 668265263U + seed * 2246822519U;
    h = (h ^ (h >> 13)) * 1274126177U;
    return (float)((h ^ (h >> 16)) & 0xFFFFU) / 65535.0F;
}

static float noise(float x, float y, unsigned int seed) {
    const int ix = (int)floorf(x), iy = (int)floorf(y);
    float fx = x - (float)ix, fy = y - (float)iy;
    fx = fx * fx * (3.0F - 2.0F * fx);
    fy = fy * fy * (3.0F - 2.0F * fy);
    const float a = lattice(ix, iy, seed), b = lattice(ix + 1, iy, seed);
    const float c = lattice(ix, iy + 1, seed), d = lattice(ix + 1, iy + 1, seed);
    return (a + (b - a) * fx) * (1.0F - fy) + (c + (d - c) * fx) * fy;
}

static float clouded(float x, float y, unsigned int seed) {
    return noise(x * 3.0F, y * 3.0F, seed) * 0.52F + noise(x * 7.0F, y * 7.0F, seed + 1U) * 0.28F
        + noise(x * 15.0F, y * 15.0F, seed + 2U) * 0.20F;
}

static float smooth(float from, float to, float v) {
    float t = (v - from) / (to - from);
    t = t < 0.0F ? 0.0F : t > 1.0F ? 1.0F : t;
    return t * t * (3.0F - 2.0F * t);
}

/* Solid to about a third of the way out, half gone at 0.55, nothing by 0.9:
   the coverage of the smoke sprites XRSpades draws. */
static void paint_sheet(void) {
    for(int y = 0; y < SHEET; ++y)
        for(int x = 0; x < SHEET; ++x) {
            const int tile = x / TILE + y / TILE * 2;
            const float u = ((float)(x % TILE) + 0.5F) / TILE * 2.0F - 1.0F;
            const float v = ((float)(y % TILE) + 0.5F) / TILE * 2.0F - 1.0F;
            float shade = 1.0F, alpha = 1.0F;
            if(tile < 3) {
                const unsigned int seed = 11U + (unsigned int)tile * 17U;
                const float r = sqrtf(u * u + v * v);
                const float lumps = clouded(u + 5.0F, v + 5.0F, seed) - 0.5F;
                alpha = 1.0F - smooth(0.36F, 0.74F, r + lumps * 0.55F);
                alpha *= 1.0F - smooth(0.78F, 0.97F, r);
                shade = 0.86F + (clouded(u + 9.0F, v + 2.0F, seed + 5U) - 0.5F) * 0.42F + v * 0.05F;
                if(shade > 1.0F) shade = 1.0F;
            }
            unsigned char* p = sheet_pixels + (y * SHEET + x) * 4;
            p[0] = p[1] = p[2] = (unsigned char)(shade * 255.0F + 0.5F);
            p[3] = (unsigned char)(alpha * 255.0F + 0.5F);
        }
}

static bool make_ready(void) {
    if(ready) return true;
    paint_sheet();
    texture_create_buffer(&sheet, SHEET, SHEET, sheet_pixels, 1);
    if(!sheet.texture_id) return false;
    texture_filter(&sheet, TEXTURE_FILTER_LINEAR);
    texture_filter(&sheet, TEXTURE_WRAP_CLAMP);
    tesselator_create(&tess, VERTEX_FLOAT, 0, 1);
    return ready = true;
}

struct seen { int index; float depth; };
static struct seen order[SMOKE_PUFF_MAX];

static int far_first(const void* a, const void* b) {
    const float d = ((const struct seen*)b)->depth - ((const struct seen*)a)->depth;
    return d > 0.0F ? 1 : d < 0.0F ? -1 : ((const struct seen*)a)->index - ((const struct seen*)b)->index;
}

static unsigned int byte_of(float v) {
    return v <= 0.0F ? 0U : v >= 1.0F ? 255U : (unsigned int)(v * 255.0F + 0.5F);
}

static void add_puff(const struct smoke_puff* p, float depth, const float right[3], const float up[3],
                     const float front[3]) {
    float alpha = smoke_puff_alpha(p);
    float at[3] = {p->x, p->y, p->z};
    if(depth < NEAR_EDGE) {
        /* The eye is in it: kept before the eye, thinner the more of it is behind. */
        alpha *= (depth + p->radius) / (NEAR_EDGE + p->radius);
        for(int k = 0; k < 3; ++k) at[k] += front[k] * (NEAR_EDGE - depth);
    }
    if(alpha < 0.002F) return;

    const int tile = p->look == SMOKE_PUFF_DROP ? 3 : (int)(fabsf(p->angle) * 97.0F) % 3;
    const float edge = 0.5F / SHEET;
    const float u0 = (float)(tile % 2) * 0.5F + edge, v0 = (float)(tile / 2) * 0.5F + edge;
    const float u1 = u0 + 0.5F - edge * 2.0F, v1 = v0 + 0.5F - edge * 2.0F;
    const float uvs[8] = {u0, v0, u0, v1, u1, v1, u1, v0};
    static const float corner[4][2] = {{-1, -1}, {-1, 1}, {1, 1}, {1, -1}};
    const float c = cosf(p->angle) * p->radius, s = sinf(p->angle) * p->radius;
    float coords[12];
    for(int i = 0; i < 4; ++i) {
        const float a = corner[i][0] * c - corner[i][1] * s, b = corner[i][0] * s + corner[i][1] * c;
        for(int k = 0; k < 3; ++k) coords[i * 3 + k] = at[k] + right[k] * a + up[k] * b;
    }
    const unsigned int color = byte_of(p->red) | byte_of(p->green) << 8 | byte_of(p->blue) << 16;
    tesselator_set_color(&tess, (lighting_particle_color(color, p->x, p->y, p->z) & 0xFFFFFFU)
                                    | byte_of(alpha) << 24);
    tesselator_addf_uv(&tess, coords, (float*)uvs);
}

void smoke_puff_render(void) {
    if(smoke_puff_count() == 0 || !make_ready()) return;

    const float right[3] = {matrix_view[0][0], matrix_view[1][0], matrix_view[2][0]};
    const float up[3] = {matrix_view[0][1], matrix_view[1][1], matrix_view[2][1]};
    const float front[3] = {-matrix_view[0][2], -matrix_view[1][2], -matrix_view[2][2]};
    int count = 0;
    for(int i = 0; i < smoke_puff_count(); ++i) {
        const struct smoke_puff* p = smoke_puff_get(i);
        const float depth = (p->x - camera_x) * front[0] + (p->y - camera_y) * front[1]
            + (p->z - camera_z) * front[2];
        if(depth > -p->radius) order[count++] = (struct seen){i, depth};
    }
    if(count == 0) return;
    qsort(order, (size_t)count, sizeof *order, far_first);
    tesselator_clear(&tess);
    for(int i = 0; i < count; ++i)
        add_puff(smoke_puff_get(order[i].index), order[i].depth, right, up, front);
    if(tess.quad_count == 0) return;

    const GLboolean blend_was = glIsEnabled(GL_BLEND);
    const GLboolean cull_was = glIsEnabled(GL_CULL_FACE);
    const GLboolean depth_was = glIsEnabled(GL_DEPTH_TEST);
    GLboolean mask_was = GL_TRUE;
    GLint src_rgb = GL_SRC_ALPHA, dst_rgb = GL_ONE_MINUS_SRC_ALPHA;
    GLint src_a = GL_SRC_ALPHA, dst_a = GL_ONE_MINUS_SRC_ALPHA;
    glGetBooleanv(GL_DEPTH_WRITEMASK, &mask_was);
    glGetIntegerv(GL_BLEND_SRC_RGB, &src_rgb);
    glGetIntegerv(GL_BLEND_DST_RGB, &dst_rgb);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &src_a);
    glGetIntegerv(GL_BLEND_DST_ALPHA, &dst_a);
#ifdef GLX_PROGRAMMABLE
    const GLint program_was = (GLint)glx_current_program();
    glx_use_default_shader();
    glx_set_team_color(1.0F, 1.0F, 1.0F);
#endif
    matrix_push(matrix_model);
    matrix_identity(matrix_model);
    matrix_upload();
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_CULL_FACE);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, sheet.texture_id);
#if !defined(OPENGL_CORE) && !defined(OPENGL_ES)
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    glEnable(GL_TEXTURE_2D);
#endif

    tesselator_draw(&tess, 1);

    glBindTexture(GL_TEXTURE_2D, 0);
#if !defined(OPENGL_CORE) && !defined(OPENGL_ES)
    glDisable(GL_TEXTURE_2D);
#endif
    glBlendFuncSeparate((GLenum)src_rgb, (GLenum)dst_rgb, (GLenum)src_a, (GLenum)dst_a);
    if(!blend_was) glDisable(GL_BLEND);
    if(!depth_was) glDisable(GL_DEPTH_TEST);
    if(cull_was) glEnable(GL_CULL_FACE);
    glDepthMask(mask_was);
    matrix_pop(matrix_model);
#ifdef GLX_PROGRAMMABLE
    if(program_was) glx_use_program((GLuint)program_was);
#endif
    matrix_upload();
}

void smoke_puff_hiss(float x, float y, float z) {
    if(!demo_mute_effects()) sound_create(SOUND_WORLD, &sound_smoke_hiss, x, y, z);
}

void smoke_puff_blast_effects(float x, float y, float z) {
    lighting_add_flash(x, y, z, 1.0F, 0.75F, 0.4F, 6.0F, 1.5F, 0.5F);
    if(!demo_mute_effects()) sound_create(SOUND_WORLD, &sound_explode, x, y, z);
}
