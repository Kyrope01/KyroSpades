"""Compile-check the canonical coordinate conversion helpers."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
code = r'''
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include "coords.h"
int main(void) {
    ks_vec3f w = {12.5f, 41.0f, 220.25f};
    ks_vec3f wire = ks_world_to_wire(w);
    assert(wire.x == w.x && wire.y == w.z && wire.z == 63.0f - w.y);
    ks_vec3f back = ks_wire_to_world(wire);
    assert(fabsf(back.x - w.x) < 1e-6f);
    assert(fabsf(back.y - w.y) < 1e-6f);
    assert(fabsf(back.z - w.z) < 1e-6f);
    ks_vec3f d = {1.0f, 2.0f, -3.0f};
    ks_vec3f wd = ks_world_dir_to_wire(d);
    assert(wd.x == 1.0f && wd.y == -3.0f && wd.z == -2.0f);
    ks_vec3f wd2 = ks_wire_dir_to_world(wd);
    assert(wd2.x == 1.0f && wd2.y == 2.0f && wd2.z == -3.0f);
    puts("coordinate conversion helpers passed");
    return 0;
}
'''
with tempfile.TemporaryDirectory() as d:
    src = Path(d) / 'coords.c'
    exe = Path(d) / 'coords'
    src.write_text(code)
    subprocess.run(['cc', '-std=c99', '-Wall', '-Wextra', '-Werror', '-I', str(root / 'src'),
                    str(src), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
