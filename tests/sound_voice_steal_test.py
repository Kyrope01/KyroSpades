from pathlib import Path
import subprocess
import tempfile

s = (Path(__file__).resolve().parents[1] / 'src/sound.c').read_text()


def block(a, b):
    i = s.index(a)
    return s[i:s.index(b, i)]


src_struct = block('struct Sound_source {', '};') + '};'
steal = block('struct steal_ctx {', '\n\nstatic void sound_source_free(')
source_free = block('static void sound_source_free(', '\n\n/* ---- occlusion')
create = block('static void sound_createEx(', '\n\nvoid sound_velocity(')

h = r'''
#define USE_SOUND
#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <AL/al.h>
#include <AL/alc.h>
#include <AL/efx.h>

#define SOUND_SCALE 0.6F
#define PLAYERS_MAX 256
#define SOUND_OCCL_INTERVAL 4
#define log_warn(...) ((void)0)
#define distance3D(x1, y1, z1, x2, y2, z2) \
        (((x2) - (x1)) * ((x2) - (x1)) + ((y2) - (y1)) * ((y2) - (y1)) + \
         ((z2) - (z1)) * ((z2) - (z1)))

int sound_enabled = 1;
float camera_x = 0.0F, camera_y = 0.0F, camera_z = 0.0F;

enum sound_space { SOUND_WORLD, SOUND_LOCAL };

struct Sound_wav {
        unsigned int openal_buffer;
        float min, max;
};

''' + src_struct + r'''
struct entity_system {
        struct Sound_source entries[16];
        size_t count;
};
struct entity_system sound_sources;

int efx_ok = 0;
unsigned fx_slot = 1;
static LPALGENFILTERS p_alGenFilters;
static LPALDELETEFILTERS p_alDeleteFilters;
static LPALFILTERI p_alFilteri;

/* Two hardware voices, both initially occupied. */
static bool active[3];
static ALenum error_state;
static int played, added, delete_calls;

ALenum alGetError(void)
{
        ALenum result = error_state;
        error_state = AL_NO_ERROR;
        return result;
}

void alGenSources(ALsizei n, ALuint* id)
{
        (void)n;
        *id = 0;
        for(ALuint k = 1; k <= 2; k++) {
                if(!active[k]) {
                        active[k] = true;
                        *id = k;
                        return;
                }
        }
        error_state = AL_OUT_OF_MEMORY;
}

void alDeleteSources(ALsizei n, const ALuint* ids)
{
        for(ALsizei k = 0; k < n; k++) {
                assert(ids[k] >= 1 && ids[k] <= 2 && active[ids[k]]);
                active[ids[k]] = false;
                delete_calls++;
        }
}

void alSourcef(ALuint src, ALenum param, ALfloat value)
{ (void)src; (void)param; (void)value; }
void alSource3f(ALuint src, ALenum param, ALfloat a, ALfloat b, ALfloat c)
{ (void)src; (void)param; (void)a; (void)b; (void)c; }
void alSourcei(ALuint src, ALenum param, ALint value)
{ (void)src; (void)param; (void)value; }
void alSource3i(ALuint src, ALenum param, ALint a, ALint b, ALint c)
{ (void)src; (void)param; (void)a; (void)b; (void)c; }
void alSourcePlay(ALuint src)
{
        assert(src >= 1 && src <= 2 && active[src]);
        played++;
}

void entitysys_iterate(struct entity_system* es, void* user,
                       bool (*visit)(void*, void*))
{
        for(size_t k = 0; k < es->count; k++)
                assert(!visit(&es->entries[k], user));
}

void entitysys_add(struct entity_system* es, void* ent)
{
        assert(es->count < 16);
        es->entries[es->count++] = *(struct Sound_source*)ent;
        added++;
}

static unsigned ms_rand(void) { return 0; }
static float randf(void) { return 0.5F; }
static float sound_occlusion_probe(float x, float y, float z)
{ (void)x; (void)y; (void)z; return 0.0F; }
static void sound_apply_occlusion(struct Sound_source* src) { (void)src; }

struct Player { struct { float x, y, z; } pos; };
struct Sound_wav sound_rifle_shoot, sound_smg_shoot, sound_shotgun_shoot;

''' + steal + '\n' + source_free + '\n' + create + r'''

static void seed_source(ALuint handle, float x)
{
        assert(handle >= 1 && handle <= 2 && !active[handle]);
        active[handle] = true;
        struct Sound_source source = {0};
        source.openal_handle = handle;
        source.stick_to_player = -1;
        source.x = x;
        sound_sources.entries[sound_sources.count++] = source;
}

int main(void)
{
        struct Sound_wav wav = {42, 0.1F, 96.0F};
        seed_source(1, 10.0F);   /* closer live voice */
        seed_source(2, 100.0F);  /* farthest: first victim */

        /* The first new sound steals handle 2. Its dead victim remains in the
         * entity list and is still the farthest entry. */
        sound_create(SOUND_WORLD, &wav, 20.0F, 0.0F, 0.0F);
        assert(played == 1 && added == 1 && delete_calls == 1);
        assert(sound_sources.entries[1].openal_handle == 0);
        assert(sound_sources.entries[2].openal_handle == 2);
        assert(active[1] && active[2]);

        /* Before sound_update reaps that victim, a second sound must skip it
         * and steal the now-farthest live voice at 20 blocks instead. If the
         * dead 100-block entry is selected again, no voice is freed and this
         * creation silently fails. */
        sound_create(SOUND_WORLD, &wav, 5.0F, 0.0F, 0.0F);
        assert(played == 2 && added == 2 && delete_calls == 2);
        assert(sound_sources.count == 4);
        assert(sound_sources.entries[2].openal_handle == 0);
        assert(sound_sources.entries[3].openal_handle == 2);
        assert(active[1] && active[2]);

        puts("two same-frame voice steals passed");
}
'''

with tempfile.TemporaryDirectory() as d:
    p = Path(d)
    (p / 'x.c').write_text(h)
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra',
                    '-fsanitize=undefined', '-fno-sanitize-recover=all',
                    str(p / 'x.c'), '-o', str(p / 'x'), '-lm'], check=True)
    r = subprocess.run([str(p / 'x')], capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    assert 'two same-frame voice steals passed' in r.stdout, r.stdout

assert 'if(!s->openal_handle || s->local)' in s
print('sound_voice_steal_test: harness + source constraint passed')
