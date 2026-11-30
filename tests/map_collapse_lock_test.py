"""The falling-blocks worker must not deadlock on the map lock.

575ca62 made map_update_physics_sub() hold map_read_lock() across the whole
flood fill, then call ht_iterate(..., falling_blocks_pivot) before releasing
it. falling_blocks_pivot() calls map_set(), and map_set() takes
pthread_rwlock_wrlock() on the same lock from the same thread. A thread
cannot upgrade its own read lock to a write lock, so the collapse worker
blocks forever while still holding the read lock; the main thread's next
map_set() then blocks forever too and the game freezes.

The test extracts the real map_update_physics_sub() and
falling_blocks_pivot() from src/map.c, runs them against a real pthread
rwlock on a floating 2x2x2 cube, and requires the collapse to finish within
an alarm. It also pins the lock ordering so the write pass cannot move back
inside the read-lock section.

Run: python3 tests/map_collapse_lock_test.py
"""
import re
import subprocess
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source = (root / 'src' / 'map.c').read_text()


def extract(name):
    start = source.index('static bool ' + name + '(')
    end = source.index('\n}\n', start) + len('\n}\n')
    return source[start:end]


pivot_fn = extract('falling_blocks_pivot')
update_fn = extract('map_update_physics_sub')
dirs_start = source.index('static const int DIRECTION_MASK')
dirs_end = source.index(';', dirs_start) + 1
direction_mask = source[dirs_start:dirs_end]

# falling_blocks_pivot() is the writer: it calls map_set(), which needs the
# write lock. The read-lock release must come before it in the flood fill.
assert 'map_set(' in pivot_fn, 'falling_blocks_pivot no longer writes via map_set()'
# strip comments so the check cannot match a name mentioned in a comment
code = re.sub(r'/\*.*?\*/', '', update_fn, flags=re.S)
tail = code[code.rindex('minheap_destroy(&openlist);'):]
assert 'map_read_unlock();' in tail, \
    'map_update_physics_sub never releases the map read lock'
assert tail.index('map_read_unlock();') < tail.index('falling_blocks_pivot'), \
    'map_update_physics_sub calls falling_blocks_pivot (map_set/write lock) ' \
    'while still holding the map read lock: self-deadlock'

harness = r'''
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "hashtable.h"
#include "minheap.h"

/* --- minimal engine types used by the extracted functions --- */
#define VERTEX_FLOAT 0
struct Velocity { float x, y, z; };
struct Position { float x, y, z; };
struct Orientation { float x, y, z; };
struct tesselator { int dummy; };
struct glx_displaylist { int dummy; };
struct map_collapsing {
    HashTable voxels;
    struct Velocity v;
    struct Position p, p2;
    struct Orientation o;
    int voxel_count;
    int rotation, has_displaylist;
    struct glx_displaylist displaylist;
    struct tesselator mesh_geometry;
};

int map_size_x = 16, map_size_y = 16, map_size_z = 16;
static unsigned char solid[16][16][16];

static pthread_rwlock_t map_lock;
static int map_set_calls;

void map_read_lock(void) { pthread_rwlock_rdlock(&map_lock); }
void map_read_unlock(void) { pthread_rwlock_unlock(&map_lock); }

bool map_isair_nolock(int x, int y, int z) {
    if(x < 0 || x >= map_size_x || y < 0 || y >= map_size_y
       || z < 0 || z >= map_size_z)
        return true;
    return !solid[x][y][z];
}

unsigned int map_get_nolock(int x, int y, int z) {
    (void)x; (void)y; (void)z;
    return 0x00FFFFFF;
}

/* Same lock map_set() takes in src/map.c before touching libvxl. */
void map_set(int x, int y, int z, unsigned int color) {
    (void)x; (void)y; (void)z; (void)color;
    pthread_rwlock_wrlock(&map_lock);
    map_set_calls++;
    pthread_rwlock_unlock(&map_lock);
}

void tesselator_create(struct tesselator* t, int a, int b, int c) {
    (void)t; (void)a; (void)b; (void)c;
}

static bool falling_blocks_meshing(void* key, void* value, void* user) {
    (void)key; (void)value; (void)user;
    return true;
}

/* --- real helpers normally linked from src/utils.c --- */
int int_cmp(void* first_key, void* second_key, size_t key_size) {
    (void)key_size;
    return (*(uint32_t*)first_key) != (*(uint32_t*)second_key);
}

size_t int_hash(void* raw_key, size_t key_size) {
    (void)key_size;
    uint32_t x = *(uint32_t*)raw_key;
    x = ((x >> 16) ^ x) * 0x45d9f3b;
    x = ((x >> 16) ^ x) * 0x45d9f3b;
    x = (x >> 16) ^ x;
    return x;
}

bool ht_iterate(HashTable* ht, void* user,
                bool (*callback)(void* key, void* value, void* user)) {
    for(size_t chain = 0; chain < ht->capacity; chain++) {
        HTNode* node = ht->nodes[chain];
        while(node) {
            if(!callback(node->key, node->value, user))
                return true;
            node = node->next;
        }
    }
    return false;
}

/* --- the real functions copied verbatim out of src/map.c --- */
DIRECTION_MASK_HERE
PIVOT_HERE
UPDATE_HERE

int main(void) {
    pthread_rwlock_init(&map_lock, NULL);

    /* a floating 2x2x2 cube at (4..5, 3..4, 4..5): connected to nothing, so
       the flood fill exhausts without reaching the indestructible ground
       and the pivot/write pass runs */
    for(int x = 4; x <= 5; x++)
        for(int y = 3; y <= 4; y++)
            for(int z = 4; z <= 5; z++)
                solid[x][y][z] = 1;

    struct map_collapsing collapsing;
    memset(&collapsing, 0, sizeof(collapsing));

    alarm(3);
    bool ok = map_update_physics_sub(&collapsing, 4, 4, 4);
    alarm(0);

    printf("collapse finished: ok=%d map_set_calls=%d voxels=%zu\n",
           (int)ok, map_set_calls, collapsing.voxels.size);

    int pass = ok && map_set_calls == 8 && collapsing.voxels.size == 8;
    return pass ? 0 : 1;
}
'''

harness = (harness.replace('DIRECTION_MASK_HERE', direction_mask)
           .replace('PIVOT_HERE', pivot_fn).replace('UPDATE_HERE', update_fn))

path = root / 'tests' / '.map_collapse_lock_harness.c'
path.write_text(harness)
try:
    exe = path.with_suffix('.bin')
    subprocess.run(['gcc', '-std=gnu99', '-O1', '-pthread',
                    '-I', str(root / 'src'), '-o', str(exe), str(path),
                    str(root / 'src' / 'hashtable.c'), str(root / 'src' / 'minheap.c')],
                   check=True)
    print('map_collapse_lock: write pass starts after the read lock is released')
    try:
        r = subprocess.run([str(exe)], text=True, capture_output=True, timeout=10)
    except subprocess.TimeoutExpired:
        raise SystemExit('collapse worker deadlocked: map_set() waited on a '
                         'write lock while the same thread held the read lock')
    print(r.stdout, end='')
    if r.returncode != 0:
        raise SystemExit('map_collapse_lock test failed')
finally:
    for p in (path, path.with_suffix('.bin')):
        p.unlink(missing_ok=True)
