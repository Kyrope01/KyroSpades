"""Compile production GLX helpers with a fake driver for review regressions."""
from pathlib import Path
import subprocess, tempfile
root = Path(__file__).resolve().parents[1]
s = (root/'src/glx.c').read_text()
common = (root/'src/common.h').read_text()
assert '#if defined(OPENGL_ES) || defined(OPENGL_CORE)\nvoid glx_set_color4f' not in common
color = s[s.index('void glx_set_color4f('):s.index('\nvoid glx_get_current_color(')]
quad = s[s.index('static void glx_ensure_quad_vbo('):s.index('\n#endif /* GLX_PROGRAMMABLE */')]
pre = r'''
#include <assert.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdio.h>
typedef unsigned GLuint; typedef int GLint; typedef int GLsizei;
#define GLX_PROGRAMMABLE
#define GL_ARRAY_BUFFER 1
#define GL_ARRAY_BUFFER_BINDING 2
#define GL_VERTEX_ARRAY_BINDING 3
#define GL_STATIC_DRAW 4
#define GL_FLOAT 5
#define GL_FALSE 0
#define GL_TRIANGLES 6
float gles_current_color[4]; float real[4];
void glColor4f(float r,float g,float b,float a){real[0]=r;real[1]=g;real[2]=b;real[3]=a;}
#define glColor4f(r,g,b,a) glx_set_color4f(r,g,b,a)
GLuint quad_vbo, line_quad_vbo;
#ifdef OPENGL_CORE
GLuint quad_vao;
#endif
int fail_buffer=1,deleted_vao,drawn,program=99,deleted_buffer;
void glGetIntegerv(int t,GLint*p){*p=t==GL_VERTEX_ARRAY_BINDING?7:8;}
void glDeleteBuffers(int n,GLuint*p){(void)n;(void)p;deleted_buffer++;}
void glDeleteVertexArrays(int n,GLuint*p){(void)n;assert(*p==10);deleted_vao++;}
void glGenVertexArrays(int n,GLuint*p){(void)n;*p=10;}
void glBindVertexArray(GLuint n){(void)n;}
void glGenBuffers(int n,GLuint*p){(void)n;*p=fail_buffer?0:11;}
void glBindBuffer(int t,GLuint n){(void)t;(void)n;}
void glBufferData(int t,size_t n,const void*p,int u){(void)t;(void)n;(void)p;(void)u;}
void glVertexAttribPointer(int a,int b,int c,int d,int e,const void*f){(void)a;(void)b;(void)c;(void)d;(void)e;(void)f;}
void glEnableVertexAttribArray(int n){(void)n;}void glDisableVertexAttribArray(int n){(void)n;}
void glDrawArrays(int a,int b,int c){(void)a;(void)b;(void)c;drawn++;}
unsigned glx_current_program(void){return program;}
void glx_client_state_invalidate(void){} void glx_batch2d_flush(void){} void glx_stats_draw(void){}
'''
checks = r'''
int main(void) {
#ifndef OPENGL_CORE
 glx_set_color4f(.2f,.3f,.4f,.5f);assert(real[0]==.2f && real[3]==.5f && gles_current_color[2]==.4f);
#endif
 glx_draw_screen_quad();assert(!drawn && !quad_vbo);
#ifdef OPENGL_CORE
 assert(!quad_vao && deleted_vao==1);
#endif
 fail_buffer=0;glx_draw_screen_quad();assert(drawn==1 && quad_vbo==11);
 program=0;glx_draw_screen_quad();assert(drawn==1);
 puts("GLX colour and quad allocation checks passed");
}
'''
with tempfile.TemporaryDirectory() as d:
 p=Path(d)/'test.c';p.write_text(pre+color+quad+checks)
 for flags in ([], ['-DOPENGL_CORE']):
  exe=Path(d)/('core' if flags else 'desktop')
  subprocess.run(['gcc','-std=c99',*flags,str(p),'-o',str(exe)],check=True)
  subprocess.run([str(exe)],check=True)
for f in ('glx_enable_sphericalfog()', 'glx_disable_sphericalfog()'):
 part=s[s.index('void '+f):]; part=part[:part.index('\n}')]
 desktop=part[part.index('#elif !defined(OPENGL_ES)'):part.index('#elif defined(OPENGL_ES)')]
 assert 'if(glx_programmable_active() && default_shader)' in desktop
 assert 'glUniform1f(loc_u_FogDist,' in desktop
assert s.count('if(!line_quad_vbo)\n                        return;') == 5
assert 'if(!batch2d_vbo) {' in s
print('GLX fog and streaming failure guards verified')
# Default-shader setters must survive a program switch, and the team colour
# must be saved even when another program is bound. Both are compiled against
# a fake driver that records the uniform uploads.
HELP = '/* ' + chr(0x2500)*2 + ' Programmable helper draw functions'
setters = s[s.index(HELP):s.index('static void glx_ensure_quad_vbo(void)')] + '\n#endif\n'
team = s[s.index('void glx_set_team_color('):s.index('\n/* ' + chr(0x2500)*2 + ' GL version detection')]
prog = s[s.index('void glx_use_program('):s.index('unsigned int glx_current_program(void)')]
setter_stub = r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <math.h>
#include <string.h>
#include <stdio.h>
typedef unsigned GLuint;typedef int GLint;
#define log_warn(...) ((void)0)
#define log_error(...) ((void)0)
static GLuint bound_program=0,default_shader=9,glx_bound_program=0;
static float default_team_color[3]={1.0F,1.0F,1.0F};
GLuint glx_shader_setters_applied_to=0;
float glx_shader_texcoord_scale=1.0f,glx_shader_alpha_cutoff=0.0f,glx_shader_light_scale=1.0f;
GLint loc_u_TexCoordScale=2,loc_u_AlphaCutoff=3,loc_u_LightScale=4,loc_u_TeamColor=5;
GLint loc_u_Color=6,loc_u_HasVertexColor=7,loc_u_TextureEnabled=8,loc_u_LightingEnabled=9;
static int uniform_locs[8],uniform_vals[8];
void glUseProgram(GLuint p){bound_program=p;}
GLint glGetUniformLocation(GLuint p,const char* n){(void)p;(void)n;return 1;}
GLint glx_uniform_location(GLuint p,const char* n){(void)p;(void)n;return 1;}
void glUniform1f(GLint i,float v){(void)i;assert(i>=0&&i<8);uniform_locs[i]=1;uniform_vals[i]=(int)(v*1000.0F);}
void glUniform4fv(GLint i,int n,const float* p){(void)i;assert(n==1);(void)p;}
void glUniform4f(GLint i,float a,float b,float c,float d){(void)i;(void)b;(void)c;assert(i>=0&&i<8);uniform_locs[i]=2;uniform_vals[i]=(int)(a*100.0F);}
void glx_stats_draw(void){}void glx_stats_uniform(void){}
void glx_batch2d_flush(void){}
float gles_current_color[4]={1.0F,1.0F,1.0F,1.0F};
int gles_version=2;
bool glx_programmable_active(void){return true;}
GLuint glx_current_program(void){return bound_program;}
'''
setter_checks = r'''
int main(void) {
 /* no program bound: the value is remembered and pushed on the transition */
 glx_use_program(0);
 assert(glx_current_program()==0);
 glx_default_shader_set_texcoord_scale(2.5F);
 assert(uniform_locs[loc_u_TexCoordScale]==0);
 glx_use_default_shader();
 assert(glx_current_program()==default_shader);
 assert(uniform_locs[loc_u_TexCoordScale]==1);
 assert(uniform_vals[loc_u_TexCoordScale]==(int)(2.5F*1000.0F));
 /* unrelated setters are untouched while the default shader is bound */
 memset(uniform_locs,0,sizeof(uniform_locs));
 glx_default_shader_set_texcoord_scale(3.0F);
 assert(uniform_locs[loc_u_TexCoordScale]==1 && uniform_vals[loc_u_TexCoordScale]==(int)(3.0F*1000.0F));
 assert(uniform_locs[loc_u_AlphaCutoff]==0 && uniform_locs[loc_u_LightScale]==0);
 /* a request made while no program is bound reaches the shader on the switch */
 memset(uniform_locs,0,sizeof(uniform_locs));
 glx_use_program(0);
 glx_default_shader_set_alpha_cutoff(0.25F);
 assert(uniform_locs[loc_u_AlphaCutoff]==0);
 glx_use_default_shader();
 assert(uniform_locs[loc_u_AlphaCutoff]==1 && uniform_vals[loc_u_AlphaCutoff]==(int)(0.25F*1000.0F));
 memset(uniform_locs,0,sizeof(uniform_locs));
 glx_default_shader_set_light_scale(4.0F);
 assert(uniform_locs[loc_u_LightScale]==1 && uniform_vals[loc_u_LightScale]==(int)(4.0F*1000.0F));
 assert(uniform_locs[loc_u_TexCoordScale]==0 && uniform_locs[loc_u_AlphaCutoff]==0);
 /* the team colour is stored regardless of the bound program */
 glx_use_program(0);
 glx_set_team_color(0.25F,0.5F,0.75F);
 assert(default_team_color[0]==0.25F && default_team_color[1]==0.5F && default_team_color[2]==0.75F);
 puts("GLX default-shader setter persistence and team colour checks passed");
 return 0;
}
'''
with tempfile.TemporaryDirectory() as d:
 p=Path(d)/'set.c';p.write_text(setter_stub+prog+setters+team+setter_checks)
 exe=Path(d)/'set'
 subprocess.run(['gcc','-std=c99','-DGLX_PROGRAMMABLE',str(p),'-o',str(exe),'-lm'],check=True)
 subprocess.run([str(exe)],check=True)


# The teardown must undo the fog mode that was actually installed, not whatever
# settings.smooth_fog happens to say at teardown time. Both the fixed-function
# and the programmable variant are compiled and driven against a fake driver.
fog_src = s[s.index('enum glx_fog_mode {'):s.index('void glx_enable_sphericalfog()')]
fog_enable = s[s.index('void glx_enable_sphericalfog()'):s.index('void glx_disable_sphericalfog()')]
fog_disable = s[s.index('void glx_disable_sphericalfog()'):]
fog_disable = fog_disable[:fog_disable.index('\n}') + 2]
fog_stub = r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <math.h>
#define GL_LIGHT_MODEL_AMBIENT 1
#define GL_TEXTURE0 2
#define GL_TEXTURE1 3
#define GL_TEXTURE_2D 4
#define GL_TEXTURE_ENV 5
#define GL_TEXTURE_ENV_COLOR 6
#define GL_TEXTURE_ENV_MODE 7
#define GL_BLEND 8
#define GL_MODULATE 9
#define GL_T 10
#define GL_S 11
#define GL_TEXTURE_GEN_MODE 12
#define GL_EYE_LINEAR 13
#define GL_EYE_PLANE 14
#define GL_TEXTURE_GEN_T 15
#define GL_TEXTURE_GEN_S 16
#define GL_TEXTURE_WRAP_S 17
#define GL_TEXTURE_WRAP_T 18
#define GL_CLAMP_TO_EDGE 19
#define GL_LIGHTING 20
#define GL_LIGHT1 21
#define GL_COLOR_MATERIAL 22
#define GL_FRONT 23
#define GL_DIFFUSE 24
#define GL_POSITION 25
#define GL_SPOT_DIRECTION 26
#define GL_AMBIENT 27
#define GL_SPOT_CUTOFF 28
#define GL_SPOT_EXPONENT 29
#define PI 3.14159265F
#define log_warn(...) ((void)0)
#define log_info(...) ((void)0)
#define log_error(...) ((void)0)
struct {float render_distance;int smooth_fog,dynamic_lights,force_displaylist;} settings={128.0F,0,1,0};
int glx_version=1,glx_fog=0,map_size_y=64;
float camera_x=0.0F,camera_y=0.0F,camera_z=0.0F;
static int texgen_on,lighting_on,matrix_uploads,fogdist_calls;
static float last_fogdist;
void glLightModelfv(int e,const float*v){(void)e;(void)v;}
void glActiveTexture(int e){(void)e;}
void glEnable(int e){if(e==GL_TEXTURE_GEN_T||e==GL_TEXTURE_GEN_S)texgen_on=1;if(e==GL_LIGHTING||e==GL_LIGHT1||e==GL_COLOR_MATERIAL)lighting_on=1;}
void glDisable(int e){if(e==GL_TEXTURE_GEN_T||e==GL_TEXTURE_GEN_S)texgen_on=0;if(e==GL_LIGHTING||e==GL_LIGHT1||e==GL_COLOR_MATERIAL)lighting_on=0;}
void glTexEnvfv(int a,int b,const float*c){(void)a;(void)b;(void)c;}
void glTexEnvi(int a,int b,int c){(void)a;(void)b;(void)c;}
void glBindTexture(int a,unsigned t){(void)a;assert(t==72||t==0);}
void glTexParameteri(int a,int b,int c){(void)a;(void)b;(void)c;}
void glTexGeni(int a,int b,int c){(void)a;(void)b;(void)c;}
void glTexGenfv(int a,int b,const float*c){(void)a;(void)b;(void)c;}
void glLightfv(int a,int b,const float*c){(void)a;(void)b;(void)c;}
void glLightf(int a,int b,float c){(void)a;(void)b;(void)c;}
void glColorMaterial(int a,int b){(void)a;(void)b;}
void glNormal3f(float a,float b,float c){(void)a;(void)b;(void)c;}
void glFogf(int a,float b){(void)a;(void)b;}
void glFogfv(int a,const float*b){(void)a;(void)b;}
void glUniform1f(int i,float v){(void)i;last_fogdist=v;fogdist_calls++;}
void glUniform3f(int i,float a,float b,float c){(void)i;(void)a;(void)b;(void)c;}
void glUseProgram(unsigned p){(void)p;}
struct {unsigned texture_id;} texture_gradient={72};
typedef float mat4[4][4];
mat4 matrix_model;
void matrix_push(mat4 a){(void)a;}
void matrix_identity(mat4 a){(void)a;}
void matrix_pop(mat4 a){(void)a;}
void matrix_upload(void){matrix_uploads++;}
float lighting_sunlight_scale(void){return 0.5F;}
void fog_color_render(float* c){c[0]=0.5F;c[1]=0.6F;c[2]=0.7F;}
typedef unsigned GLuint;
#ifdef GLX_PROGRAMMABLE
GLuint default_shader=5;
int loc_u_FogDist=1,loc_u_FogColor=2,loc_u_Camera=3;
bool glx_programmable_active(void){return default_shader!=0;}
unsigned glx_current_program(void){return default_shader;}
void glx_use_program(unsigned p){(void)p;}
void glx_use_default_shader(void){}
#else
bool glx_programmable_active(void){return false;}
unsigned glx_current_program(void){return 0;}
#endif
'''
fog_checks = r'''
int main(void) {
 settings.smooth_fog=0;
 glx_enable_sphericalfog();
 assert(glx_fog==1);
 #ifdef GLX_PROGRAMMABLE
 assert(default_shader && glx_fog_mode_installed==GLX_FOG_MODE_SHADER);
 assert(fogdist_calls==1 && fabsf(last_fogdist-1.0F/128.0F)<1e-6F);
 #else
 assert(texgen_on && !lighting_on);
 assert(glx_fog_mode_installed==GLX_FOG_MODE_TEXGEN);
 #endif
 glx_disable_sphericalfog();
 assert(!texgen_on && !lighting_on && glx_fog==0);
 #ifndef GLX_PROGRAMMABLE
 /* enable one mode, flip the setting, disable: only the installed mode is torn
    down, not whatever settings.smooth_fog happens to say at teardown time. */
 glx_enable_sphericalfog();
 assert(texgen_on);
 settings.smooth_fog=1;
 glx_disable_sphericalfog();
 assert(!texgen_on && !lighting_on);
 settings.smooth_fog=1;
 glx_enable_sphericalfog();
 assert(lighting_on && !texgen_on && glx_fog_mode_installed==GLX_FOG_MODE_LIGHTING);
 settings.smooth_fog=0;
 glx_disable_sphericalfog();
 assert(!lighting_on && !texgen_on);
 #endif
 /* a bad render distance installs nothing at all */
 settings.smooth_fog=0;settings.render_distance=0.0F;
 glx_enable_sphericalfog();
 assert(!texgen_on && !lighting_on && glx_fog_mode_installed==GLX_FOG_MODE_NONE);
 #ifdef GLX_PROGRAMMABLE
 assert(fogdist_calls==3 && last_fogdist==0.0F);
 #endif
 settings.render_distance=128.0F;
 glx_enable_sphericalfog();
 assert(glx_fog_mode_installed!=GLX_FOG_MODE_NONE);
 glx_disable_sphericalfog();
 puts("GLX fog mode recording and render-distance guard checks passed");
 return 0;
}
'''
with tempfile.TemporaryDirectory() as d:
 p=Path(d)/'fog.c';p.write_text(fog_stub+fog_src+fog_enable+fog_disable+fog_checks)
 for defines in ([], ['-DGLX_PROGRAMMABLE']):
  exe=Path(d)/('fogshader' if defines else 'fogfixed')
  subprocess.run(['gcc','-std=c99','-ffp-contract=off',*defines,str(p),'-o',str(exe),'-lm'],check=True)
  subprocess.run([str(exe)],check=True)

# Fixed-function batching must restore the full client-array state (including
# pointers/VBO bindings), not merely re-enable a texture-coordinate array.
state=s[s.index('#define GLX_BATCH2D_MAX_VERTS'):s.index('\nvoid glx_deinit')]
batch=s[s.index('bool glx_batch2d_enabled(void)'):s.index('\nvoid glx_batch2d_enable(bool on)')]
stub=r'''
#include <stdbool.h>
#include <stddef.h>
#include <assert.h>
#include <stdio.h>
typedef unsigned GLuint;typedef int GLboolean;
#define GL_CLIENT_VERTEX_ARRAY_BIT 1
#define GL_TEXTURE_2D 2
#define GL_TEXTURE_COORD_ARRAY 3
#define GL_NORMAL_ARRAY 4
#define GL_VERTEX_ARRAY 5
#define GL_COLOR_ARRAY 6
#define GL_ARRAY_BUFFER 7
#define GL_FLOAT 8
#define GL_UNSIGNED_BYTE 9
#define GL_TRIANGLES 10
int glx_version=1,client=123,saved_client,pushes,pops,draws,texture=1;
float color[4]={.2f,.3f,.4f,.5f};
void glx_get_current_color(float*p){for(int i=0;i<4;i++)p[i]=color[i];}
void glColor4f(float a,float b,float c,float d){color[0]=a;color[1]=b;color[2]=c;color[3]=d;}
int glIsEnabled(int n){assert(n==GL_TEXTURE_2D);return texture;}
void glPushClientAttrib(int n){assert(n==GL_CLIENT_VERTEX_ARRAY_BIT);saved_client=client;pushes++;}
void glPopClientAttrib(void){client=saved_client;pops++;}
void glEnable(int n){(void)n;texture=1;}void glDisable(int n){(void)n;texture=0;}
void glDisableClientState(int n){client-=n;}void glEnableClientState(int n){client+=n;}
void glBindBuffer(int n,int v){(void)n;(void)v;client=456;}
void glVertexPointer(int a,int b,int c,const void*d){(void)a;(void)b;(void)c;(void)d;client=789;}
void glColorPointer(int a,int b,int c,const void*d){(void)a;(void)b;(void)c;(void)d;client=999;}
void glDrawArrays(int a,int b,int c){(void)a;(void)b;(void)c;draws++;}
void glx_stats_draw(void){}void glx_client_state_invalidate(void){}
'''
checks=r'''
int main(void){batch2d_verts=6;glx_batch2d_flush();assert(pushes==1&&pops==1&&client==123&&texture==1&&draws==1);assert(color[0]==.2f&&color[3]==.5f);puts("GLX fixed batch state restore checks passed");}
'''
with tempfile.TemporaryDirectory() as d:
 p=Path(d)/'test.c';p.write_text(stub+state+batch+checks);exe=Path(d)/'test'
 subprocess.run(['gcc','-std=c99',str(p),'-o',str(exe)],check=True)
 subprocess.run([str(exe)],check=True)
