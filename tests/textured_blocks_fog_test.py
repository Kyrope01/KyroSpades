"""Textured blocks must not install a second fog over the chunk pass.

drawScene() used to enable fixed-function GL_FOG around chunk_draw_visible()
for textured blocks only, on top of the spherical fog glx_enable_sphericalfog()
already installed for both paths. The result was a double fog: textured
terrain faded in ~33% sooner. This runs the real drawScene() with a fake GL
driver and asserts the chunk pass is fog-identical for textured on/off.
"""
from pathlib import Path
import subprocess, tempfile

root = Path(__file__).resolve().parents[1]
s = (root / 'src/main.c').read_text()
body = s[s.index('void drawScene() {'):s.index("/* SDL's on-screen framebuffer.")]
assert 'chunk_draw_visible();' in body

harness = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <stdlib.h>
#include <GL/gl.h>

struct { int ambient_occlusion, textured_blocks, smooth_fog; } settings;
float fog_color[4] = {0.5F, 0.6F, 0.7F, 1.0F};
int glx_fog = 1;

static char log[8192];
static int loglen, light_arg;

static void rec(const char* tag) {
        if(loglen < (int)sizeof(log) - 64)
                loglen += snprintf(log + loglen, sizeof(log) - loglen, "%s;", tag);
}
void glShadeModel(GLenum m) { (void)m; rec("glShadeModel"); }
void glFogi(GLenum a, GLint b) { (void)a; (void)b; rec("glFogi"); }
void glFogf(GLenum a, GLfloat b) { (void)a; (void)b; rec("glFogf"); }
void glFogfv(GLenum a, const GLfloat* v) { (void)a; (void)v; rec("glFogfv"); }
void glEnable(GLenum c) { rec(c == GL_FOG ? "glEnable(GL_FOG)" : "glEnable(other)"); }
void glDisable(GLenum c) { rec(c == GL_FOG ? "glDisable(GL_FOG)" : "glDisable(other)"); }

void fog_color_render(float* c) { c[0] = 0.5F; c[1] = 0.6F; c[2] = 0.7F; }
int  lighting_world_begin(int textured) { light_arg = textured; rec("lighting_world_begin"); return 0; }
void lighting_world_end(void) { rec("lighting_world_end"); }
void chunk_draw_visible(void) { rec("chunk_draw_visible"); }
void water_render(void) { rec("water_render"); }
void kv6_calclight(int a, int b, int c) { (void)a; (void)b; (void)c; rec("kv6_calclight"); }
void matrix_upload(void) { rec("matrix_upload"); }
void particle_render(void) { rec("particle_render"); }
void duststorm_render(void) { }
void snowstorm_render(void) { }
void lightning_render_3d(void) { }
void tracer_render(void) { rec("tracer_render"); }
void grenade_render(void) { rec("grenade_render"); }
void map_damaged_voxels_render(void) { rec("map_damaged_voxels_render"); }
void bloodmarks_render(void) { rec("bloodmarks_render"); }
void render_objective_models(void) { rec("render_objective_models"); }
/* The Tower Defense mode's own turrets and boss draw after the world pass;
   they are not what this test is about. */
void smoke_ext_turrets_render(void) { }
void smoke_ext_boss_render(void) { }

''' + body + r'''

static void reset(void) { log[0] = 0; loglen = 0; }

/* everything issued before the chunk pass */
static const char* world_prefix(void) {
        static char pre[8192];
        const char* cut = strstr(log, "chunk_draw_visible");
        size_t n = (size_t)(cut - log);
        memcpy(pre, log, n);
        pre[n] = 0;
        return pre;
}

static const char* body_after_chunks(void) {
        const char* cut = strstr(log, "chunk_draw_visible");
        return cut ? cut + strlen("chunk_draw_visible") : log;
}

int main(void) {
        /* default fog path: no smooth fog */
        settings.smooth_fog = 0;

        settings.textured_blocks = 0;
        reset(); drawScene();
        const char* untextured = strdup(world_prefix());
        assert(strstr(untextured, "glEnable(GL_FOG)") == NULL);
        assert(strstr(untextured, "glFogi") == NULL && strstr(untextured, "glFogf") == NULL);
        assert(light_arg == 0);
        char untextured_all[8192];
        strcpy(untextured_all, body_after_chunks());

        settings.textured_blocks = 1;
        reset(); drawScene();
        const char* textured = strdup(world_prefix());
        assert(strstr(textured, "glEnable(GL_FOG)") == NULL);
        assert(strstr(textured, "glFogi") == NULL && strstr(textured, "glFogf") == NULL);
        assert(light_arg == 1);
        /* the chunk pass must be fog-identical for both paths */
        assert(strcmp(untextured, textured) == 0);
        char textured_all[8192];
        strcpy(textured_all, body_after_chunks());
        assert(strcmp(untextured_all, textured_all) == 0);

        /* smooth fog: the single EXP2 pass applies to both paths alike, and
           still only after the world pass */
        settings.smooth_fog = 1;
        settings.textured_blocks = 0;
        reset(); drawScene();
        assert(strstr(world_prefix(), "glEnable(GL_FOG)") == NULL);
        assert(strstr(body_after_chunks(), "glEnable(GL_FOG)") != NULL);
        assert(strstr(body_after_chunks(), "glFogf") != NULL);
        settings.textured_blocks = 1;
        reset(); drawScene();
        assert(strstr(world_prefix(), "glEnable(GL_FOG)") == NULL);
        assert(strstr(body_after_chunks(), "glEnable(GL_FOG)") != NULL);

        puts("textured blocks: chunk pass is fog-identical to untextured");
}
'''
with tempfile.TemporaryDirectory() as d:
    p = Path(d)
    (p / 'x.c').write_text(harness)
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-fsanitize=undefined',
                    '-fno-sanitize-recover=all', '-D_GNU_SOURCE',
                    str(p / 'x.c'), '-o', str(p / 'x'), '-lGL'], check=True)
    r = subprocess.run([str(p / 'x')], capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    assert 'fog-identical' in r.stdout, r.stdout

# source constraints: drawScene must not install a second fog of its own
assert 'glFogf(GL_FOG_START, 0.0F);' not in body
assert 'glFogf(GL_FOG_END, settings.render_distance);' not in body
assert 'glx_fog' not in body
assert body.count('glEnable(GL_FOG)') == 1  # the smooth-fog pass, after the world
assert body.count('glDisable(GL_FOG)') == 0

print('textured_blocks_fog_test: drawScene runs fog-identical for both paths')