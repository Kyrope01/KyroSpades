"""Exercise the real pending-chunk drain with more than one frame's budget."""
from pathlib import Path
from subprocess import run
from tempfile import TemporaryDirectory

root = Path(__file__).resolve().parents[1]
source = (root / 'src/chunk.c').read_text()
a = source.index('#define CHUNK_QUEUE_MAX_PENDING')
b = source.index('\n}', source.index('void chunk_queue_blocks()', a)) + 2
snapshot = source[source.index('static void chunk_render_snapshot_take('):
                  source.index('\n}\n', source.index('static void chunk_render_snapshot_take(')) + 3]
for name in ('naive', 'textured'):
    mesher = source.split(f'void chunk_generate_{name}_snap(', 1)[1].split('\n}', 1)[0]
    assert 'map_read_lock();' not in mesher and 'map_read_unlock();' not in mesher

harness = r'''
#include <assert.h>
#include "hashtable.h"
#include "utils.h"
struct chunk_render_snapshot {bool textured_blocks;bool greedy_meshing;bool ambient_occlusion;bool world_lighting;bool separate_water;bool baked_shadows;float ao_multiplier;float sun_scale;float shadow_intensity;};
struct chunk_work_packet { int id, gen; bool bulk; struct chunk_render_snapshot snapshot; };
static HashTable chunk_block_queue;
static int chunk_block_queue_lock, chunk_work_queue;
static int chunk_gen = 7, sent, seen[65];
struct { int textured_blocks, greedy_meshing, ambient_occlusion; float ao_multiplier, shadow_intensity; } settings;
static bool locked;
static void chunk_lock_lock(int* lock) { (void)lock; assert(!locked); locked = true; }
static void chunk_lock_unlock(int* lock) { (void)lock; assert(locked); locked = false; }
static void channel_put(int* queue, struct chunk_work_packet* work) {
    (void)queue;
    assert(!locked && work->gen == chunk_gen && !work->bulk);
    assert(work->snapshot.textured_blocks == (bool) settings.textured_blocks
           && work->snapshot.greedy_meshing == (bool) settings.greedy_meshing
           && work->snapshot.ambient_occlusion == (bool) settings.ambient_occlusion);
    assert(work->id >= 0 && work->id < 65 && !seen[work->id]++);
    ++sent;
}
/* the world the mesher snapshots */
bool lighting_world_supported(void) { return false; }
bool water_surface_enabled(void) { return false; }
bool shadow_baked_enabled(void) { return false; }
float lighting_sunlight_scale(void) { return 1.0F; }
'''
checks = r'''
int main(void) {
    ht_setup(&chunk_block_queue, sizeof(int), sizeof(struct chunk_work_packet), 64);
    for(int i = 0; i < 65; ++i) {
        struct chunk_work_packet work = {.id = i, .bulk = true};
        ht_insert(&chunk_block_queue, &i, &work);
    }
    chunk_queue_blocks();
    assert(sent == 64 && chunk_block_queue.size == 1);
    ++chunk_gen;
    chunk_queue_blocks();
    assert(sent == 65 && ht_is_empty(&chunk_block_queue));
    ht_destroy(&chunk_block_queue);
}
'''
with TemporaryDirectory() as tmp:
    src = Path(tmp) / 'queue.c'
    exe = src.with_suffix('')
    src.write_text(harness + snapshot + source[a:b] + checks)
    run(['cc', '-std=gnu11', '-I', str(root / 'src'), str(src),
         str(root / 'src/hashtable.c'), str(root / 'src/utils.c'), '-lm', '-o', str(exe)], check=True)
    run([str(exe)], check=True)
