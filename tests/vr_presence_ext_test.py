"""Compile the real VR Presence v1 receiver; run: python3 tests/vr_presence_ext_test.py."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
harness = r'''
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "vr_presence_ext.h"

static int near(float a, float b) { return fabsf(a - b) < 2e-3F; }
static void put16(uint8_t* p, int v) { p[0] = (uint8_t)(v & 0xFF); p[1] = (uint8_t)((v >> 8) & 0xFF); }
/* [sub][player][flags][head][left][right][body][buttons], as the server relays it. */
static size_t pose(uint8_t* out, int id, int flags, float hx, float hy, float hz, const float q[4],
                   float rx) {
    memset(out, 0, 58);
    out[0] = 0; out[1] = (uint8_t)id; out[2] = (uint8_t)flags;
    uint8_t* p = out + 3;
    for(int part = 0; part < 3; part++, p += 14) {
        float x = part == 0 ? hx : (part == 2 ? rx : 0), y = part == 0 ? hy : 0, z = part == 0 ? hz : 0;
        put16(p, (int)lroundf(x * 512)); put16(p + 2, (int)lroundf(y * 512)); put16(p + 4, (int)lroundf(z * 512));
        for(int i = 0; i < 4; i++) put16(p + 6 + 2 * i, (int)lroundf(q[i] * 32767));
    }
    return 58;
}

int main(void) {
    assert(VR_PRESENCE_EXT_ID == 0x3A && VR_PRESENCE_PACKET_ID == 0x7A);
    const float ident[4] = {0, 0, 0, 1};
    /* A quarter turn about AoS z (down): AoS forward x turns onto AoS y. */
    const float s = sqrtf(0.5F);
    const float yaw90[4] = {0, 0, s, s};
    uint8_t b[64];
    struct vr_frame f;

    /* Nothing before the handshake, unless a demo forces it. */
    pose(b, 7, VR_POSE_RIGHT_HAND, 0.25F, 0.5F, -0.125F, ident, 0.3F);
    vr_presence_ext_receive(b, 58, 1.0, false);
    assert(!vr_presence_ext_frame(7, 1.0, &f));
    vr_presence_ext_receive(b, 58, 1.0, true);
    assert(vr_presence_ext_frame(7, 1.0, &f));
    vr_presence_ext_reset_connection();
    assert(!vr_presence_ext_frame(7, 1.0, &f));

    vr_presence_ext_set_negotiated(true);
    assert(vr_presence_ext_negotiated());
    /* Short poses, configs and unknown sub packets are ignored. */
    vr_presence_ext_receive(b, 57, 1.0, false);
    assert(!vr_presence_ext_frame(7, 1.0, &f));
    uint8_t config[3] = {1, 1, 30};
    vr_presence_ext_receive(config, 3, 1.0, false);
    b[0] = 9; vr_presence_ext_receive(b, 58, 1.0, false); b[0] = 0;
    assert(!vr_presence_ext_frame(7, 1.0, &f));

    /* Decoded into this client's axes: (x, y, z down) -> (x, -z, y). */
    vr_presence_ext_receive(b, 58, 1.0, false);
    assert(vr_presence_ext_frame(7, 1.0, &f));
    assert(f.flags == VR_POSE_RIGHT_HAND);
    assert(!vr_frame_has_hand(&f, VR_HAND_LEFT) && vr_frame_has_hand(&f, VR_HAND_RIGHT));
    assert(near(f.head.offset[0], 0.25F) && near(f.head.offset[1], 0.125F) && near(f.head.offset[2], 0.5F));
    assert(near(f.hand[VR_HAND_RIGHT].offset[0], 0.3F));
    assert(near(f.head.forward[0], 1) && near(f.head.forward[1], 0) && near(f.head.forward[2], 0));
    assert(near(f.head.up[1], 1) && near(f.head.right[2], 1));

    /* The next pose 50 ms later is eased in over the next 50 ms. */
    pose(b, 7, VR_POSE_RIGHT_HAND, 1.25F, 0.5F, -0.125F, yaw90, 0.3F);
    vr_presence_ext_receive(b, 58, 1.05, false);
    assert(vr_presence_ext_frame(7, 1.05, &f) && near(f.head.offset[0], 0.25F));
    assert(vr_presence_ext_frame(7, 1.075, &f) && near(f.head.offset[0], 0.75F));
    /* Half way through the quarter turn: forward between AoS x and AoS y. */
    assert(near(f.head.forward[0], s) && near(f.head.forward[2], s) && near(f.head.forward[1], 0));
    assert(vr_presence_ext_frame(7, 1.2, &f) && near(f.head.offset[0], 1.25F));
    assert(near(f.head.forward[2], 1) && near(f.head.up[1], 1));

    /* Old after a second; a pose after a gap is not eased from the old one. */
    assert(!vr_presence_ext_frame(7, 2.1, &f));
    pose(b, 7, 0, -1.0F, 0, 0, ident, 0);
    vr_presence_ext_receive(b, 58, 3.0, false);
    assert(vr_presence_ext_frame(7, 3.0, &f) && near(f.head.offset[0], -1.0F));

    /* Resets. */
    vr_presence_ext_reset_player(7);
    assert(!vr_presence_ext_frame(7, 3.0, &f));
    vr_presence_ext_receive(b, 58, 3.0, false);
    vr_presence_ext_reset_map();
    assert(!vr_presence_ext_frame(7, 3.0, &f));
    vr_presence_ext_receive(b, 58, 3.0, false);
    vr_presence_ext_set_negotiated(false);
    assert(!vr_presence_ext_frame(7, 3.0, &f));
    assert(!vr_presence_ext_frame(300, 3.0, &f));
    puts("VR Presence V1 decode, axes, easing, timeout and lifecycle tests passed");
}
'''
with tempfile.TemporaryDirectory() as d:
    c = Path(d) / 'vr_presence_test.c'
    exe = Path(d) / 'vr_presence_test'
    c.write_text(harness)
    subprocess.run(['cc', '-std=c99', '-Wall', '-Wextra', '-Werror', '-I' + str(root / 'src'), str(c),
                    str(root / 'src/vr_presence_ext.c'), '-o', str(exe), '-lm'], check=True)
    subprocess.run([str(exe)], check=True)
