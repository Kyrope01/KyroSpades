"""Compile the real Edit Mode extension state, batch parser and wiring.

Spec: zerospades/aosprotocol extensions/edit-mode.md (extension 0x36,
packet 0x76). Run: python3 tests/edit_mode_test.py
"""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
src_edit = (root / 'src/edit_mode.c').read_text()
src_net = (root / 'src/network.c').read_text()

# ---- state module + Block Batch sender ------------------------------------
state_harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
int network_connected = 1, network_logged_in = 1;
unsigned char local_player_id = 3;
static int sends, last_id, last_len;
static uint8_t last_data[600];
void network_send(int id, void* data, int len) {
    sends++; last_id = id; last_len = len;
    assert(len >= 0 && len < (int)sizeof last_data);
    memcpy(last_data, data, (size_t)len);
}
''' + src_edit + r'''
int main(void) {
    assert(EDIT_MODE_EXT_ID == 0x36 && EDIT_MODE_PACKET_ID == 0x76);
    uint8_t s0[] = {0, 4, 1};
    assert(!edit_mode_receive_state(s0, 3)); /* not negotiated */
    edit_mode_set_negotiated(true);
    assert(edit_mode_negotiated() && !edit_mode_any() && !edit_mode_local());
    assert(!edit_mode_receive_state(s0, 2));
    assert(!edit_mode_receive_state(s0, 4));
    s0[1] = 255; assert(!edit_mode_receive_state(s0, 3)); /* no player 255 */
    s0[1] = 4;
    assert(edit_mode_receive_state(s0, 3));
    assert(edit_mode_player(4) && edit_mode_any() && !edit_mode_local());
    uint8_t s3[] = {0, 3, 1};
    assert(edit_mode_receive_state(s3, 3) && edit_mode_local());
    s3[2] = 0;
    assert(edit_mode_receive_state(s3, 3) && !edit_mode_local() && edit_mode_any());
    edit_mode_clear_player(4);
    assert(!edit_mode_any());
    assert(edit_mode_send_batch(EDIT_MODE_BLOCK_BUILD, (int32_t[]){1,2,3}, 1) == false);
    s3[2] = 1; assert(edit_mode_receive_state(s3, 3));
    int32_t blocks[] = {5, 6, 62, 7, 8, 61};
    assert(edit_mode_send_batch(EDIT_MODE_BLOCK_BUILD, blocks, 2));
    assert(sends == 1 && last_id == EDIT_MODE_PACKET_ID && last_len == 27);
    assert(last_data[0] == EDIT_MODE_SUB_BATCH && last_data[1] == 3 && last_data[2] == 0);
    int32_t x, y, z;
    memcpy(&x, last_data + 3, 4); memcpy(&y, last_data + 7, 4); memcpy(&z, last_data + 11, 4);
    assert(x == 5 && y == 6 && z == 62);
    /* invalid action and count are refused */
    assert(!edit_mode_send_batch(9, blocks, 1));
    assert(!edit_mode_send_batch(EDIT_MODE_BLOCK_BUILD, blocks, 0));
    /* 50 blocks splits into packets no larger than the client's 511-byte cap */
    int32_t many[50 * 3];
    for(int i = 0; i < 150; i++) many[i] = i;
    sends = 0;
    assert(edit_mode_send_batch(EDIT_MODE_BLOCK_DESTROY, many, 50));
    assert(sends == 2 && last_id == EDIT_MODE_PACKET_ID && last_len == 3 + 8 * 12);
    edit_mode_reset_connection();
    assert(!edit_mode_negotiated() && !edit_mode_any());
    puts("Edit Mode state and batch sender tests passed");
}
'''
with tempfile.TemporaryDirectory() as d:
    c = Path(d) / 'state.c'
    exe = Path(d) / 'state'
    c.write_text(state_harness)
    subprocess.run(['cc', '-std=c99', '-Wall', '-Wextra', '-Werror', '-I', str(root / 'src'),
                    str(c), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

# ---- wire batch parser -----------------------------------------------------
net_start = src_net.index('static int32_t edit_mode_le32(')
net_end = src_net.index('static void read_PacketFlashlight(', net_start)
parser = src_net[net_start:net_end]
batch_harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#define PLAYERS_MAX 256
#define PLAYER_COUNT_MAX 255
#define EDIT_MODE_PACKET_ID 0x76
#define EDIT_MODE_SUB_STATE 0
#define EDIT_MODE_SUB_BATCH 1
#define EDIT_MODE_BLOCK_BUILD 0
#define EDIT_MODE_BLOCK_DESTROY 1
struct { struct { unsigned char red, green, blue; } block; } players[PLAYERS_MAX];
int map_size_x = 512, map_size_y = 64, map_size_z = 512;
bool world[512][512][64];
unsigned char local_player_id = 3;
static int editing_player = -1, any_edit, physics_calls, confirms;
int edit_mode_negotiated(void) { return 1; }
int edit_mode_player(int id) { return id == editing_player; }
int edit_mode_any(void) { return any_edit; }
int edit_mode_receive_state(const uint8_t* d, size_t n) { (void)d; (void)n; return 1; }
bool map_isair(int x, int y, int z) { return !world[x][z][y]; }
void map_set(int x, int y, int z, unsigned int c) { world[x][z][y] = c != 0xFFFFFFFFu; }
void map_update_physics(int x, int y, int z) { (void)x; (void)y; (void)z; physics_calls++; }
void glowing_blocks_confirm_local_build(int x, int y, int z) { (void)x; (void)y; (void)z; confirms++; }
''' + parser + r'''
static void put32(uint8_t* p, int32_t v) {
    uint32_t u = (uint32_t)v;
    for(int i=0;i<4;i++) p[i] = (uint8_t)(u >> (i*8));
}
static size_t batch(uint8_t* p, int player, int action, int n, const int coords[][3]) {
    p[0] = EDIT_MODE_SUB_BATCH;
    p[1] = (uint8_t)player;
    p[2] = (uint8_t)action;
    size_t at = 3;
    for(int i = 0; i < n; i++) {
        for(int a = 0; a < 3; a++) { put32(p + at, coords[i][a]); at += 4; }
    }
    return at;
}
int main(void) {
    players[3].block.red = 11; players[3].block.green = 22; players[3].block.blue = 33;
    players[4].block.red = 44; players[4].block.green = 55; players[4].block.blue = 66;
    uint8_t pkt[256];
    int edit_blocks[3][3] = {{5, 6, 62}, {7, 8, 63}, {9, 10, 61}};
    editing_player = 3; any_edit = 1;
    size_t n = batch(pkt, 3, EDIT_MODE_BLOCK_BUILD, 3, edit_blocks);
    read_PacketBlockBatch(pkt, n);
    assert(world[5][6][1]);      /* wire z 62 -> Kyro y 1 */
    assert(!world[7][8][0]);     /* wire z 63 never changes */
    assert(world[9][10][2]);
    assert(physics_calls == 0);
    /* non-edit player cannot touch z 62 */
    edit_blocks[0][0] = 12; edit_blocks[0][1] = 13; edit_blocks[0][2] = 62;
    n = batch(pkt, 4, EDIT_MODE_BLOCK_BUILD, 1, edit_blocks);
    read_PacketBlockBatch(pkt, n);
    assert(!world[12][13][1]);
    edit_blocks[0][0] = 5; edit_blocks[0][1] = 6;
    /* destroy removes z 62 for an edit-mode sender, never z 63 */
    n = batch(pkt, 3, EDIT_MODE_BLOCK_DESTROY, 2, edit_blocks);
    read_PacketBlockBatch(pkt, n);
    assert(!world[5][6][1]);
    assert(physics_calls == 0); /* edit mode active suppresses falling */
    /* reserved action and malformed sizes are dropped whole */
    n = batch(pkt, 3, 7, 1, edit_blocks);
    read_PacketBlockBatch(pkt, n);
    n = batch(pkt, 3, EDIT_MODE_BLOCK_BUILD, 1, edit_blocks);
    read_PacketBlockBatch(pkt, n - 1);
    read_PacketBlockBatch(pkt, 3 + 12 - 1);
    /* empty batch is dropped */
    uint8_t empty[] = {EDIT_MODE_SUB_BATCH, 3, EDIT_MODE_BLOCK_BUILD};
    read_PacketBlockBatch(empty, sizeof empty);
    uint8_t state_pkt[] = {EDIT_MODE_SUB_STATE, 3, 1};
    read_PacketEditMode(state_pkt, sizeof state_pkt);
    puts("Edit Mode Block Batch parser tests passed");
}
'''
with tempfile.TemporaryDirectory() as d:
    c = Path(d) / 'batch.c'
    exe = Path(d) / 'batch'
    c.write_text(batch_harness)
    subprocess.run(['cc', '-std=c99', '-Wall', '-Wextra', '-Werror', str(c), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

# ---- wiring checks ---------------------------------------------------------
assert 'edit_mode.c' in (root / 'src/CMakeLists.txt').read_text()
assert '#include "edit_mode.h"' in src_net
assert 'EDIT_MODE_EXT_ID' in src_net and 'EDIT_MODE_VERSION' in src_net
assert 'packets[EDIT_MODE_PACKET_ID] = read_PacketEditMode;' in src_net
assert 'edit_mode_reset_connection();' in src_net
assert 'edit_mode_clear_player(p->player_id);' in src_net
assert 'map_cube_line_full(' in src_net
assert 'edit_mode_any()' in src_net and 'map_update_physics' in src_net
assert 'if(edit_mode_any()) return;' not in (root / 'src/map.c').read_text()  # gated in network destroy paths
player = (root / 'src/player.c').read_text()
assert 'edit_mode_local()' in player and 'player_edit_mode_update' in player
assert 'camera_terrain_pick(0) : camera_terrain_pick_local(0)' in player
assert '!editing && !smoke_ext_store()' not in player
assert 'player_edit_mode_update();' in (root / 'src/main.c').read_text()
hud = (root / 'src/hud.c').read_text()
assert 'map_cube_line_full(' in hud and 'player_block_pick()' in hud
assert 'edit_mode_local()' in (root / 'src/weapon.c').read_text()
assert 'int map_cube_line_full(' in (root / 'src/map.c').read_text()
print('Edit Mode negotiation, board input and falling-suppression wiring passed')
