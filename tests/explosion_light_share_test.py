#!/usr/bin/env python3
"""Explosions in one place light it as one does; one on its own, and a gun's flash, keep all of theirs."""
from pathlib import Path
import subprocess
import tempfile

src = (Path(__file__).resolve().parents[1] / "src/lighting.c").read_text()
start = src.index("#define LIGHTING_EXPLOSION_RADIUS")
function = src[start:src.index("void lighting_prepare_frame(double now,")]
code = """#include <assert.h>
#include <math.h>
#include <stdbool.h>
#define LIGHTING_FLASH_CAPACITY 32
struct lighting_flash { float position[3]; float radius, intensity, duration; double started; bool active; };
static struct lighting_flash flashes[LIGHTING_FLASH_CAPACITY];
""" + function + """
int main(void) {
    float s[LIGHTING_FLASH_CAPACITY];
    struct lighting_flash boom = {{0, 0, 0}, 40, 6.4f, 0.42f, 10.0, true}, gun = {{0, 0, 0}, 10, 2.2f, 0.085f, 10.0, true};
    flashes[0] = boom; flashes[1] = gun;
    lighting_share_explosions(10.0, s);
    assert(s[0] == 1 && s[1] == 1);
    for(int i = 0; i < 10; i++) flashes[i] = boom;
    lighting_share_explosions(10.0, s);
    float sum = 0; for(int i = 0; i < 10; i++) sum += s[i];
    assert(fabsf(sum - 1) < 0.001f);
    flashes[1].position[0] = 500;
    for(int i = 2; i < 10; i++) flashes[i].active = false;
    lighting_share_explosions(10.0, s);
    assert(s[0] == 1 && s[1] == 1);
    /* an old one nearly gone takes next to nothing from a new one */
    flashes[1].position[0] = 0; flashes[1].started = 9.65;
    lighting_share_explosions(10.0, s);
    assert(s[0] > 0.95f && s[1] < 0.05f);
    return 0;
}
"""
with tempfile.TemporaryDirectory() as tmp:
    source, program = Path(tmp) / "t.c", Path(tmp) / "t"
    source.write_text(code)
    subprocess.run(["gcc", "-std=gnu11", "-Wall", "-Werror", str(source), "-lm", "-o", str(program)], check=True)
    subprocess.run([str(program)], check=True)
print("ok")
