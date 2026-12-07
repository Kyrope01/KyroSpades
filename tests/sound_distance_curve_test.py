from pathlib import Path
import subprocess, tempfile

s = (Path(__file__).resolve().parents[1] / 'src/sound.c').read_text()

def block(a, b):
    i = s.index(a)
    return s[i:s.index(b, i)]

# sound_createEx + sound_create_sticky + sound_create wrappers
create = block('static void sound_createEx(', '\n\nvoid sound_velocity(')
src_struct = block('struct Sound_source {', '};') + '};'

h = r'''
#define USE_SOUND
#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stddef.h>
#include <AL/al.h>
#include <AL/alc.h>
#include <AL/efx.h>

#define SOUND_SCALE 0.6F
#define PLAYERS_MAX 256
#define SOUND_OCCL_INTERVAL 4
#define log_warn(...) ((void)0)

int sound_enabled = 1;

enum sound_space { SOUND_WORLD, SOUND_LOCAL };

struct Sound_wav {
        unsigned int openal_buffer;
        float min, max;
};

''' + src_struct + r'''
struct entity_system { int dummy; };
struct entity_system sound_sources;
struct steal_ctx { struct Sound_source* victim; float best_d2; };

int efx_ok = 0;
unsigned fx_slot = 1;

static LPALGENFILTERS p_alGenFilters;
static LPALDELETEFILTERS p_alDeleteFilters;
static LPALFILTERI p_alFilteri;

/* captured AL state */
static float got_ref = -1.0F, got_max = -1.0F, got_rolloff = -1.0F;
static float pos[3];
static int got_relative = -1, got_looping = -1, played, added, last_buffer;

ALenum alGetError(void) { return AL_NO_ERROR; }
void alGenSources(ALsizei n, ALuint* x) { (void)n; *x = 19; }
void alDeleteSources(ALsizei n, const ALuint* x) { (void)n; (void)x; }
void alSourcef(ALuint src, ALenum param, ALfloat value)
{
        (void)src;
        switch(param) {
        case AL_REFERENCE_DISTANCE: got_ref = value; break;
        case AL_MAX_DISTANCE:        got_max = value; break;
        case AL_ROLLOFF_FACTOR:      got_rolloff = value; break;
        default: break;
        }
}
void alSource3f(ALuint src, ALenum param, ALfloat a, ALfloat b, ALfloat c)
{
        (void)src;
        if(param == AL_POSITION) { pos[0] = a; pos[1] = b; pos[2] = c; }
}
void alSourcei(ALuint src, ALenum param, ALint value)
{
        (void)src;
        if(param == AL_SOURCE_RELATIVE) got_relative = (int)value;
        if(param == AL_LOOPING)         got_looping  = (int)value;
        if(param == AL_BUFFER)          last_buffer  = (int)value;
}
void alSource3i(ALuint src, ALenum param, ALint a, ALint b, ALint c)
{ (void)src; (void)param; (void)a; (void)b; (void)c; }
void alSourcePlay(ALuint src) { (void)src; played++; }

void entitysys_iterate(struct entity_system* e, void* user,
                       bool (*visit)(void*, void*))
{ (void)e; (void)user; (void)visit; }

void entitysys_add(struct entity_system* e, void* ent)
{ (void)e; (void)ent; added++; }

static bool sound_steal_visit(void* obj, void* user)
{ (void)obj; (void)user; return false; }

static void sound_source_free(struct Sound_source* src)
{ alDeleteSources(1, &src->openal_handle); src->openal_handle = 0; }

static unsigned ms_rand(void) { return 0; }
static float randf(void) { return 0.5F; }
float sound_occlusion_probe(float x, float y, float z)
{ (void)x; (void)y; (void)z; return 0.0F; }
void sound_apply_occlusion(struct Sound_source* src) { (void)src; }

struct Player { struct { float x, y, z; } pos; };

struct Sound_wav sound_rifle_shoot, sound_smg_shoot, sound_shotgun_shoot;

''' + create + r'''

static void reset_captures(void)
{
        got_ref = got_max = got_rolloff = -1.0F;
        got_relative = got_looping = -1;
        pos[0] = pos[1] = pos[2] = -12345.0F;
}

/* Evaluate the OpenAL inverse-clamped formula using the parameters captured
 * from the real production creation routine. */
static float distance_gain(float world_distance)
{
        float distance = world_distance * SOUND_SCALE;
        distance = fmaxf(got_ref, fminf(got_max, distance));
        return got_ref / (got_ref + got_rolloff * (distance - got_ref));
}

static struct Sound_wav wav(float min, float max)
{ struct Sound_wav w = {42, min, max}; return w; }

int main(void)
{
        /* World sounds deliberately share the proven long-range inverse
         * curve; legacy per-wav min/max values must not become cutoffs. */
        struct Sound_wav foot = wav(0.1F, 32.0F);
        struct Sound_wav rifle = wav(0.1F, 96.0F);
        struct Sound_wav reload = wav(0.1F, 16.0F);
        struct Sound_wav horn = wav(0.1F, 1024.0F);
        struct Sound_wav skin = wav(0.1F, 53.0F);

        reset_captures();
        sound_create(SOUND_WORLD, &foot, 100.0F, 200.0F, 300.0F);
        assert(got_ref == 15.0F);
        assert(got_max == 1e10F);
        assert(got_rolloff == 1.0F);
        assert(fabsf(pos[0] - 60.0F) < 1e-4 && fabsf(pos[1] - 120.0F) < 1e-4
               && fabsf(pos[2] - 180.0F) < 1e-4);
        assert(got_relative == AL_FALSE && got_looping == AL_FALSE);
        assert(added == 1 && played == 1 && last_buffer == 42);

        /* A 15-unit reference is a 25-block full-volume region. Beyond it,
         * gain decreases smoothly but never hits zero at the old per-wav
         * limits of 16, 32, 53 or 96 blocks. */
        assert(distance_gain(16.0F) == 1.0F);
        assert(fabsf(distance_gain(32.0F) - 0.78125F) < 1e-6F);
        assert(distance_gain(53.0F) > 0.47F);
        assert(distance_gain(96.0F) > 0.26F);

        reset_captures();
        sound_create(SOUND_WORLD, &rifle, 1.0F, 2.0F, 3.0F);
        assert(got_ref == 15.0F && got_max == 1e10F);
        assert(fabsf(distance_gain(128.0F) - 0.1953125F) < 1e-6F);
        assert(distance_gain(256.0F) > 0.097F);
        float previous = 1.0F;
        for(float d = 25.0F; d <= 200.0F; d *= 2.0F) {
                float gain = distance_gain(d);
                assert(isfinite(gain) && gain > 0.0F && gain <= previous);
                previous = gain;
        }

        reset_captures();
        sound_create(SOUND_WORLD, &reload, 0.0F, 0.0F, 0.0F);
        assert(got_ref == 15.0F && got_max == 1e10F);
        assert(distance_gain(16.0F) == 1.0F);

        reset_captures();
        sound_create(SOUND_WORLD, &horn, 0.0F, 0.0F, 0.0F);
        assert(got_ref == 15.0F && got_max == 1e10F);

        reset_captures();
        struct Player p = {{0.0F, 0.0F, 0.0F}};
        sound_create_sticky(&skin, &p, 7);
        assert(got_ref == 15.0F && got_max == 1e10F);
        assert(got_relative == AL_FALSE);

        /* Local sounds stay relative and non-attenuating. Their positive
         * reference avoids 0/0 in the inverse formula. */
        reset_captures();
        struct Sound_wav beep = wav(0.1F, 32.0F);
        sound_create(SOUND_LOCAL, &beep, 500.0F, 600.0F, 700.0F);
        assert(got_ref == 1.0F);
        assert(got_max == 2048.0F);
        assert(got_rolloff == 0.0F);
        assert(got_relative == AL_TRUE);
        assert(fabsf(pos[0]) < 1e-6 && fabsf(pos[1]) < 1e-6 && fabsf(pos[2]) < 1e-6);
        assert(isfinite(distance_gain(1000000.0F)));
        assert(distance_gain(1000000.0F) == 1.0F);

        puts("sound distance curve: inverse-distance tail and local pass-through passed");
}
'''
with tempfile.TemporaryDirectory() as d:
    p = Path(d)
    (p / 'x.c').write_text(h)
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra',
                    '-fsanitize=undefined', '-fno-sanitize-recover=all',
                    str(p / 'x.c'), '-o', str(p / 'x'), '-lm'],
                   check=True)
    r = subprocess.run([str(p / 'x')], capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    assert 'inverse-distance tail' in r.stdout, r.stdout

# The shipped call sites themselves must carry the fix.
assert 'alSourcef(s.openal_handle, AL_REFERENCE_DISTANCE, s.local ? 1.0F : 15.0F);' in s
assert 'alSourcef(s.openal_handle, AL_MAX_DISTANCE, s.local ? 2048.0F : 1e10F);' in s
assert 'alDistanceModel(AL_INVERSE_DISTANCE_CLAMPED);' in s
assert 's.local ? 0.0F : w->min * SOUND_SCALE' not in s
assert '2048.0F : w->max * SOUND_SCALE' not in s
assert 'AL_LINEAR_DISTANCE_CLAMPED' not in s

print('sound_distance_curve_test: harness + source constraints passed')
