"""Regression tests for the gaps the consolidated audit found.

The audit listed six behaviours that were fixed but had no test behind
them:

  1. map_total_blocks() - a data race on the cached total, and an
     undercount on Windows (LLP64) where a size_t word is truncated.
  2. NaN/Inf packet fixtures - the network guards that reject them.
  3. The map-transfer size cap.
  4. A corrupted map cache must be rejected, not half-applied.
  5. The chunk-budget deferral must carry its estimate across frames.
  6. An empty column must survive a save/load round trip.

Run: python3 tests/audit_regressions_test.py
"""
from pathlib import Path
import os
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
src = root / 'src'
map_c = (src / 'map.c').read_text()
network_c = (src / 'network.c').read_text()
chunk_c = (src / 'chunk.c').read_text()
libvxl_h = (root / 'deps/libvxl/libvxl.h').read_text()


def extract(text, start_marker, end_marker):
    start = text.index(start_marker)
    end = text.index(end_marker, start)
    return text[start:end]


def extract_function(text, marker):
    """Lift a whole C function (signature and body) out of a source file."""
    start = text.index(marker)
    brace = text.index('{', start)
    depth = 0
    i = brace
    while True:
        if text[i] == '{':
            depth += 1
        elif text[i] == '}':
            depth -= 1
            if depth == 0:
                break
        i += 1
    return text[start:i + 1]


def run_c(source, name, includes=(), extra_files=(), flags=(), env=None):
    """Compile and run a C harness; return its stdout."""
    with tempfile.TemporaryDirectory() as d:
        c = Path(d) / (name + '.c')
        c.write_text(source)
        exe = Path(d) / name
        cmd = ['cc', '-std=gnu99', '-Wall', '-Wextra', '-Werror', *flags,
               '-I' + str(src), '-I' + str(root / 'deps'), '-I' + str(root / 'deps/libvxl'),
               *map(str, includes), str(c), *map(str, extra_files), '-lm', '-o', str(exe)]
        subprocess.run(cmd, check=True)
        return subprocess.run([str(exe)], check=True, capture_output=True, text=True,
                              env=env).stdout


# ── 1. map_total_blocks: the count and the cache's lock ───────────────────
#
# The function is lifted out of map.c and given an instrumented lock, so
# the test can see *when* the cached total is read and written. A cache
# published outside the lock is the race the audit found.

total_blocks = extract_function(map_c, 'int map_total_blocks(void) {')

harness = r'''
#include <assert.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libvxl.h"

/* The instrumented lock: it remembers whether the lock is held, so the
   test can prove the cache is only touched under it. */
static int lock_depth = 0;
static int lock_ever_held = 0;
static pthread_rwlock_t map_lock;

static void probe_wrlock(pthread_rwlock_t* l) {
        (void)l;
        lock_depth++;
        lock_ever_held = 1;
}
static void probe_unlock(pthread_rwlock_t* l) {
        (void)l;
        lock_depth--;
}

#define pthread_rwlock_wrlock probe_wrlock
#define pthread_rwlock_unlock probe_unlock

struct libvxl_map map;
static int total_blocks_cache = -1;

''' + total_blocks + r'''

int main(void) {
        /* A 64-bit geometry word. The low half holds two blocks, the high
           half holds three: a count that truncated the word to 32 bits
           would answer 2 instead of 5. */
        static size_t geometry[1];
        geometry[0] = 0x0000000700000003ULL;
        map.width = 64;
        map.height = 1;
        map.depth = 1;
        map.geometry = geometry;

        lock_depth = 0;
        int total = map_total_blocks();
        assert(total == 5);
        /* The count was taken with the lock held. */
        assert(lock_ever_held);
        assert(lock_depth == 0);

        /* The second call is served from the cache - and it must be read
           under the lock too, or a concurrent map_set() could be lost. */
        lock_ever_held = 0;
        assert(map_total_blocks() == 5);
        assert(lock_ever_held);
        assert(lock_depth == 0);

        /* map_set() invalidates the cache; the next call recounts. */
        total_blocks_cache = -1;
        geometry[0] = 0x0000000000000001ULL;
        assert(map_total_blocks() == 1);

        /* A word with bits only in the high half must not be lost. */
        total_blocks_cache = -1;
        geometry[0] = 0xFFFFFFFF00000000ULL;
        assert(map_total_blocks() == 32);

        puts("map_total_blocks: the count is right and the cache lives under the lock");
        return 0;
}
'''
out = run_c(harness, 'total_blocks')
assert 'the count is right' in out

# The source must count the full 64-bit word, not a truncated one.
count_body = total_blocks
assert '__builtin_popcountll' in count_body, count_body
assert 'word & 0xFFFFFFFFULL' in count_body, count_body
assert 'word >> 32' in count_body, count_body
# A truncating popcountl over the size_t word is the bug that was fixed.
assert not re.search(r'__builtin_popcountl\s*\(\s*map\.geometry', count_body), count_body

# The cache is published under the map lock and invalidated under the write
# lock where map_set() lives.
assert 'pthread_rwlock_wrlock(&map_lock);' in count_body
assert 'total_blocks_cache = total;' in count_body
set_body = extract_function(map_c, 'void map_set(int x, int y, int z, unsigned int color) {')
assert 'total_blocks_cache = -1;' in set_body

# ── 2. NaN/Inf packet fixtures ────────────────────────────────────────────
#
# The guards read the exponent bits instead of calling isfinite(): under
# fast-math the compiler is allowed to fold isfinite() to true, which
# would turn every guard into a no-op. So the same harness is built twice,
# once with -Ofast, and must reject the bad values in both.

finite_harness = r'''
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include "netfloat.h"

int main(void) {
        float nan_value = (float)NAN;
        float inf_value = (float)INFINITY;
        float neg_inf = (float)-INFINITY;

        assert(!net_finite_f32(nan_value));
        assert(!net_finite_f32(inf_value));
        assert(!net_finite_f32(neg_inf));
        assert(net_finite_f32(0.0F));
        assert(net_finite_f32(1.5F));
        assert(net_finite_f32(-1.5F));

        assert(!net_coord_f32(nan_value));
        assert(!net_coord_f32(inf_value));
        assert(!net_coord_f32(-inf_value));
        assert(!net_coord_f32(1.0e30F));
        assert(!net_coord_f32(-1.0e30F));
        assert(net_coord_f32(0.0F));
        assert(net_coord_f32(511.0F));
        assert(net_coord_f32(-511.0F));

        assert(!net_axis_f32(nan_value));
        assert(!net_axis_f32(inf_value));
        assert(!net_axis_f32(3.0F));
        assert(!net_axis_f32(-3.0F));
        assert(net_axis_f32(0.0F));
        assert(net_axis_f32(1.0F));
        assert(net_axis_f32(-1.0F));

        puts("network guards: NaN and infinity are rejected");
        return 0;
}
'''
for flags in ((), ('-Ofast',), ('-ffast-math',)):
    out = run_c(finite_harness, 'netfloat', flags=flags)
    assert 'NaN and infinity are rejected' in out, flags

# The guards are actually used by the packet handlers, not merely defined.
handler_guards = re.findall(r'net_(?:finite|coord|axis)_f32', network_c)
assert len(handler_guards) >= 20, len(handler_guards)
# Every packet that carries a position must be guarded.
for marker in ('void read_PacketCreatePlayer(', 'void read_PacketPositionData(',
               'void read_PacketSetHP(', 'void read_PacketMoveObject(',
               'void read_PacketOrientationData(', 'void read_PacketGrenade('):
    body = extract_function(network_c, marker)
    assert 'net_coord_f32' in body or 'net_finite_f32' in body, marker

# The server side has its own bit-level checks (td_server.c) so a hostile
# client cannot put a NaN into the embedded server either.
td_c = (src / 'td_server.c').read_text()
assert 'td_is_nan_double' in td_c
assert 'td_is_finite_double' in td_c
assert 'td_is_finite_float' in td_c
assert 'isnan(' not in td_c.replace('td_is_nan_double(', '')

# ── 3. The map-transfer size cap ──────────────────────────────────────────

assert 'NETWORK_MAP_MAX_COMPRESSED' in network_c
assert 'NETWORK_MAP_MAX_DECOMPRESSED' in network_c
assert re.search(r'#define NETWORK_MAP_MAX_COMPRESSED \(64u \* 1024u \* 1024u\)', network_c)
assert re.search(r'#define NETWORK_MAP_MAX_DECOMPRESSED \(128u \* 1024u \* 1024u\)', network_c)
# No exit() on an allocation failure anywhere in the transfer path.
transfer = extract(network_c, 'void read_PacketMapChunk(', '\nvoid read_PacketChatMessage(')
assert 'exit(' not in transfer, transfer
assert 'required > NETWORK_MAP_MAX_COMPRESSED' in transfer
assert 'network_map_transfer = 0;' in transfer

# The cap is behavioural, not only a #define: the chunk reader is lifted
# out of network.c and given a small cap, and a chunk that would cross it
# is refused rather than allocated.
map_chunk = extract_function(network_c, 'void read_PacketMapChunk(void* data, int len) {') + '\n'
cap_harness = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NETWORK_MAP_MAX_COMPRESSED (1u * 1024u * 1024u)

static int demo_seeking = 0;
static bool demo_is_seeking(void) { return demo_seeking; }
static void log_error(const char* fmt, ...) { (void)fmt; }
static unsigned char* compressed_chunk_data = NULL;
static int compressed_chunk_data_size = 0;
static int compressed_chunk_data_offset = 0;
static int network_map_transfer = 1;
static int network_map_transfer_end = 0;

''' + map_chunk + r'''

int main(void) {
        compressed_chunk_data_size = 1024 * 1024;
        compressed_chunk_data = (unsigned char*)malloc((size_t)compressed_chunk_data_size);
        assert(compressed_chunk_data);

        /* A chunk that fits is taken. */
        unsigned char small[16] = {0};
        read_PacketMapChunk(small, (int)sizeof(small));
        assert(compressed_chunk_data_offset == (int)sizeof(small));
        assert(network_map_transfer == 1);

        /* A chunk that would cross the cap is refused: no growth, and the
           transfer is dropped rather than the process killed. */
        compressed_chunk_data_offset = compressed_chunk_data_size;
        unsigned char big[16] = {0};
        read_PacketMapChunk(big, (int)sizeof(big));
        assert(network_map_transfer == 0);
        assert(network_map_transfer_end == 0);
        assert(compressed_chunk_data_size == 1024 * 1024);

        free(compressed_chunk_data);
        puts("map transfer: the size cap is enforced");
        return 0;
}
'''
out = run_c(cap_harness, 'map_cap')
assert 'the size cap is enforced' in out

# ── 4. A corrupted map cache must be rejected ─────────────────────────────

assert 'bool map_vxl_load(void* v, size_t size)' in map_c
replace_body = extract_function(map_c, 'static bool map_replace_vxl(const void* v, size_t size) {')
assert 'if(!libvxl_create(&next, 512, 512, 64, v, size))' in replace_body
assert 'return false; /* Keep the old, valid map. */' in replace_body
# The old map survives a rejected load, and the generation only moves on
# a load that succeeded.
assert replace_body.index('libvxl_create') < replace_body.index('map = next;')
assert 'map_generation_counter++;' in replace_body

# libvxl itself must refuse a malformed map rather than read past it.
libvxl_c = (root / 'deps/libvxl/libvxl.c').read_text()
assert 'bool libvxl_create' in libvxl_h

# ── 5. The chunk-budget deferral carries its estimate ─────────────────────

budget = extract(chunk_c, 'static float chunk_ms_per_quad = 0.0F;', '\nvoid chunk_rebuild_all()')
assert 'static float chunk_ms_per_quad = 0.0F;' in budget
# The estimate is carried, not recomputed from nothing each frame.
assert 'chunk_ms_per_quad * 0.75F + frame_estimate * 0.25F' in budget
# A result that cannot be priced is charged the whole budget.
assert ': budget;' in budget
# The first result of a frame always proceeds: otherwise a chunk that was
# deferred could starve forever.
assert 'if(elapsed > 0.0F && est_seconds > remaining)' in budget
# The estimate is learned from the frame's own work.
assert 'const float frame_estimate = elapsed * 1000.0F / (float)quads_processed;' in budget

# ── 6. An empty column survives a save/load round trip ────────────────────
#
# This is the libvxl encode path the audit found reading uninitialised
# memory: a map with a column that has no blocks at all.

libvxl_harness = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libvxl.h"

int main(void) {
        /* A 32x32x16 map with one column and one block: every other
           column is empty, and an empty column is what the encode path
           used to read past. */
        struct libvxl_map map;
        assert(libvxl_create(&map, 32, 32, 16, NULL, 0));

        libvxl_map_set(&map, 3, 4, 5, 0x00FF8040);
        libvxl_map_set(&map, 17, 20, 2, 0x00404080);
        /* A column whose blocks were all removed, in a chunk that still
           holds another column's block: this is the case the encoder
           used to read past the block array for. */
        libvxl_map_set(&map, 10, 10, 6, 0x00112233);
        libvxl_map_setair(&map, 10, 10, 6);

        /* The write is capacity-aware now: it reports the size it needs
           and refuses to write past the buffer it was given. */
        size_t size = 0;
        void* buffer = malloc(1024 * 1024);
        assert(buffer);
        assert(libvxl_write(&map, buffer, 1024 * 1024, &size));
        assert(size > 0);

        /* Round trip it. The VXL format keeps a normal/alpha byte above
           the colour, so only the colour itself is compared. */
        struct libvxl_map back;
        assert(libvxl_create(&back, 32, 32, 16, buffer, (size_t)size));
        assert((libvxl_map_get(&back, 3, 4, 5) & 0x00FFFFFFu) == 0x00FF8040u);
        assert((libvxl_map_get(&back, 17, 20, 2) & 0x00FFFFFFu) == 0x00404080u);
        /* An empty column reads as air, not as rubbish. (The very bottom
           layer is always solid in the VXL format itself - a block there
           cannot be removed - so the empty columns are checked above
           it.) */
        assert(!libvxl_map_issolid(&back, 0, 0, 0));
        assert(!libvxl_map_issolid(&back, 31, 31, 7));
        assert(!libvxl_map_issolid(&back, 16, 16, 3));
        /* The column whose block was removed is still empty. */
        assert(!libvxl_map_issolid(&back, 10, 10, 6));
        assert(libvxl_map_issolid(&back, 3, 4, 5));

        /* A buffer that is too small is refused, not overrun. The old
           encoder wrote straight past the end of the caller's buffer
           here; under AddressSanitizer this is the difference between a
           clean refusal and a heap-buffer-overflow. */
        void* tiny = malloc(8);
        assert(tiny);
        size_t tiny_size = 0;
        assert(!libvxl_write(&map, tiny, 8, &tiny_size));
        free(tiny);

        /* A malformed map is refused rather than half-read. */
        struct libvxl_map bad;
        assert(!libvxl_create(&bad, 32, 32, 16, "not a vxl map at all", 21));
        assert(libvxl_create(&bad, 32, 32, 16, NULL, 0));
        libvxl_free(&bad);

        libvxl_free(&map);
        libvxl_free(&back);
        free(buffer);
        puts("libvxl: an empty column survives the round trip");
        return 0;
}
'''
# The same harness under AddressSanitizer: the encode path must not read
# past the block array and must not write past the caller's buffer.
out = run_c(libvxl_harness, 'libvxl_roundtrip',
            extra_files=[root / 'deps/libvxl/libvxl.c'],
            flags=('-g', '-fsanitize=address,undefined'),
            env={**os.environ, 'ASAN_OPTIONS': 'detect_leaks=1'})
assert 'an empty column survives' in out

# The encode path is capacity-aware in the source, too.
assert 'bool libvxl_write(' in libvxl_h
assert 'libvxl_column_bound' in libvxl_c
assert 'libvxl_column_encode' in libvxl_c
assert 'bool libvxl_room(' in libvxl_c
# The map carries a modification counter, so a caller can tell whether a
# map changed without comparing every block.
assert 'size_t modified;' in libvxl_h
assert 'map->modified++' in libvxl_c or 'modified++' in libvxl_c

print('audit regressions: map totals, NaN guards, transfer cap, cache, budget, '
      'empty columns all passed')
