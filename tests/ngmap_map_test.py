"""Load an ngmap through the client's own map path and through libvxl.

Run: python3 tests/ngmap_map_test.py
"""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
source = (root / 'src/network.c').read_text(encoding='utf-8')
begin = source.index('static void network_map_load_ngmap(')
function = source[begin:source.index('\n}\n', begin) + 3]

code = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "libvxl.h"
#include "ngmap.h"
#define log_debug(...) ((void)0)
#define log_warn(...) (warnings++)
#define log_error(...) (errors++)
static int warnings, errors, snapshots, loads, rebuilds;
static bool seeking;
static struct libvxl_map map;
static void demo_playback_save_initial_map(const void* data, size_t size) {(void)data; (void)size; snapshots++;}
static bool demo_is_seeking(void) {return seeking;}
static void chunk_rebuild_all(void) {rebuilds++;}
static bool map_vxl_load(void* v, size_t size) {
    loads++;
    libvxl_free(&map);
    return libvxl_create(&map, 512, 512, 64, v, size);
}
''' + function + r'''
int main(int argc, char** argv) {
    assert(argc == 2);
    static uint8_t data[1 << 20], bad[1 << 20];
    FILE* f = fopen(argv[1], "rb");
    size_t size = fread(data, 1, sizeof(data), f);
    fclose(f);
    assert(ngmap_version(data, size) == NGMAP_VERSION_ZSTD);
    assert(ngmap_version((const uint8_t*)"\x78\x9c\x00\x00", 4) != NGMAP_VERSION_ZSTD);

    network_map_load_ngmap(data, size);
    assert(!warnings && !errors && snapshots == 1 && loads == 1 && rebuilds == 1);
    size_t solid = 0;
    for(int x = 0; x < 512; x++)
        for(int y = 0; y < 512; y++) {
            assert(libvxl_map_issolid(&map, x, y, 63));
            for(int z = 0; z < 64; z++)
                solid += libvxl_map_issolid(&map, x, y, z);
        }
    assert(solid > 512 * 512);

    seeking = true; /* a demo that seeks keeps the snapshot and leaves the map alone */
    network_map_load_ngmap(data, size);
    assert(snapshots == 2 && loads == 1 && rebuilds == 1);
    seeking = false;

    /* cut short or changed anywhere: refused, and the map stays as it was */
    int refused = 0;
    for(size_t i = 0; i < 64; i++) {
        network_map_load_ngmap(data, size * i / 64);
        refused++;
        for(size_t k = 0; k < size; k++) bad[k] = data[k];
        bad[5 + (size - 5) * i / 64] ^= 0x10;
        network_map_load_ngmap(bad, size);
        refused++;
    }
    assert(warnings == refused && loads == 1 && snapshots == 2);
    libvxl_free(&map);
    return 0;
}
'''

with tempfile.TemporaryDirectory() as d:
    d = Path(d)
    (d / 'test.c').write_text(code)
    ngmap = root / 'deps/ngmap'
    san = ['-g', '-O1', '-fsanitize=address,undefined', '-fno-sanitize=alignment']
    objects = []

    def build(compiler, src, *flags):
        objects.append(str(d / (Path(src).stem + '.o')))
        subprocess.run([compiler, *san, '-c', str(src), '-o', objects[-1], *flags], check=True)

    build('c++', ngmap / 'ngmap.cpp', '-std=c++11', f'-I{ngmap}', '-DNGMAP_NO_ENCODER', '-DNGMAP_NO_ZLIB')
    build('c++', ngmap / 'vxl.cpp', '-std=c++11')
    build('cc', ngmap / 'zstd/zstddeclib.c', '-w')
    build('cc', root / 'deps/libvxl/libvxl.c', '-w')
    build('cc', d / 'test.c', '-std=gnu11', '-Wall', f'-I{ngmap}', f'-I{root / "deps/libvxl"}')
    subprocess.run(['c++', *san, *objects, '-lm', '-o', str(d / 'test')], check=True)
    subprocess.run([str(d / 'test'), str(root / 'tests/data/terrain.ngmap')], check=True)
print('ngmap map tests passed')
