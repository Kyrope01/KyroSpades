"""Line-building must follow the line in every direction.

read_PacketBlockLine() applies the server's BlockLine echo locally with
map_cube_line(), and the right-click drag preview/count uses the same
function. Callers pass protocol coordinates: (x, horizontal y, height z).
Commit 575ca62 swapped the two non-x axis bounds (z was checked against
map_size_z=512 and y against map_size_y=64), so every line that stepped in
the horizontal y direction -- a north/south line or any diagonal -- was
truncated to one or two blocks, while the server had built the whole line.
Building appeared to work only along one axis.

This compiles the real map_cube_line() out of src/map.c and walks lines in
all three axes and diagonals, checking the count, the endpoint, 6-connected
contiguity and map bounds.

Run: python3 tests/map_cube_line_test.py
"""
import subprocess
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source = (root / 'src' / 'map.c').read_text()

start = source.index('static int map_cube_line_capped(')
end = source.index('\nstatic int lerp', start)
cube_line = source[start:end]

# Coordinate-convention guard: in this function c.z is protocol height
# (map_size_y=64) and c.y is protocol horizontal (map_size_z=512).
assert 'c.z < 0 || c.z >= map_size_y' in cube_line, \
    'map_cube_line lost the height bound (c.z must be checked against map_size_y)'
assert 'c.y >= (unsigned long)map_size_z' in cube_line, \
    'map_cube_line lost the horizontal bound (c.y must be checked against map_size_z)'
assert 'c.z >= map_size_z' not in cube_line, \
    'map_cube_line checks the height axis against map_size_z again'
assert 'c.y >= (unsigned long)map_size_y' not in cube_line, \
    'map_cube_line checks the horizontal axis against map_size_y again'

harness = r'''
#include <stdio.h>
#include <stdlib.h>

struct Point { int x, y, z; };
int map_size_x = 512, map_size_y = 64, map_size_z = 512;

CUBE_LINE_HERE

static int failures;

static void check(const char* name,
                  int x1, int y1, int z1, int x2, int y2, int z2) {
    struct Point p[64];
    int n = map_cube_line(x1, y1, z1, x2, y2, z2, p);

    /* This Bresenham moves exactly one axis by one cell per step, so the
       number of returned points is the Manhattan distance plus the start. */
    int steps = abs(x2 - x1) + abs(y2 - y1) + abs(z2 - z1);
    int want = steps + 1;
    if(want > 64) want = 64;

    int ok = n == want;
    if(ok) {
        if(p[n - 1].x != x2 || p[n - 1].y != y2 || p[n - 1].z != z2)
            ok = 0;
        for(int i = 0; ok && i < n; i++) {
            if(p[i].x < 0 || p[i].x >= map_size_x
               || p[i].y < 0 || p[i].y >= map_size_z
               || p[i].z < 0 || p[i].z >= map_size_y)
                ok = 0;
            if(i) {
                int dx = abs(p[i].x - p[i - 1].x);
                int dy = abs(p[i].y - p[i - 1].y);
                int dz = abs(p[i].z - p[i - 1].z);
                if(dx > 1 || dy > 1 || dz > 1 || dx + dy + dz != 1)
                    ok = 0;
            }
        }
    }

    printf("  %-46s %2d/%-2d  %s\n", name, n, want, ok ? "ok" : "FAIL");
    if(!ok) failures++;
}

int main(void) {
    /* directions in protocol space at a coordinate far beyond 64: this is
       the range the swapped bound used to cut off */
    check("+x     (10,300,10) -> (20,300,10)", 10, 300, 10, 20, 300, 10);
    check("-x     (20,300,10) -> (10,300,10)", 20, 300, 10, 10, 300, 10);
    check("+y     (10,300,10) -> (10,310,10)", 10, 300, 10, 10, 310, 10);
    check("-y     (10,300,10) -> (10,290,10)", 10, 300, 10, 10, 290, 10);
    check("+z up  (10,300,10) -> (10,300,20)", 10, 300, 10, 10, 300, 20);
    check("-z dn  (10,300,20) -> (10,300,10)", 10, 300, 20, 10, 300, 10);
    check("diag   (10,300,10) -> (20,310,20)", 10, 300, 10, 20, 310, 20);
    check("diag   (20,310,20) -> (10,300,10)", 20, 310, 20, 10, 300, 10);
    check("diag   (10,300,10) -> (20,290,20)", 10, 300, 10, 20, 290, 20);

    /* the exact transform the drag-build code uses: map (x,y,z) becomes
       protocol (x, z, 63-y) */
    check("hud    map (256,10,256) -> (266,10,266)",
          256, 256, 63 - 10, 266, 266, 63 - 10);

    /* horizontal line pinned at the far map edge */
    check("edge   (10,505,10) -> (10,511,10)", 10, 505, 10, 10, 511, 10);

    return failures ? 1 : 0;
}
'''

harness = harness.replace('CUBE_LINE_HERE', cube_line)
path = root / 'tests' / '.map_cube_line_harness.c'
path.write_text(harness)
try:
    exe = path.with_suffix('.bin')
    subprocess.run(['gcc', '-std=gnu99', '-O1', '-o', str(exe), str(path)], check=True)
    print('map_cube_line: lines stay contiguous in every direction')
    r = subprocess.run([str(exe)], text=True, capture_output=True)
    print(r.stdout, end='')
    if r.returncode != 0:
        raise SystemExit('map_cube_line test failed')
finally:
    for p in (path, path.with_suffix('.bin')):
        p.unlink(missing_ok=True)
