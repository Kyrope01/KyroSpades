#include <string.h>
#include "edit_mode.h"
#include "network.h"
#include "player.h"

static bool editing[EDIT_MODE_PLAYERS];
static bool negotiated;

void edit_mode_reset_connection(void) {
    memset(editing, 0, sizeof editing);
    negotiated = false;
}

void edit_mode_set_negotiated(bool enabled) {
    edit_mode_reset_connection();
    negotiated = enabled;
}

bool edit_mode_negotiated(void) { return negotiated; }

void edit_mode_clear_player(int id) {
    if(id >= 0 && id < EDIT_MODE_PLAYERS) editing[id] = false;
}

bool edit_mode_player(int id) {
    return negotiated && id >= 0 && id < EDIT_MODE_PLAYERS && editing[id];
}

bool edit_mode_local(void) {
    return edit_mode_player(local_player_id);
}

bool edit_mode_any(void) {
    if(!negotiated) return false;
    for(int i = 0; i < EDIT_MODE_PLAYERS - 1; i++)
        if(editing[i]) return true;
    return false;
}

bool edit_mode_receive_state(const uint8_t* data, size_t len) {
    if(!negotiated || !data || len != 3 || data[0] != EDIT_MODE_SUB_STATE)
        return false;
    if(data[1] >= EDIT_MODE_PLAYERS - 1) return false;
    editing[data[1]] = data[2] != 0;
    return true;
}

bool edit_mode_send_batch(uint8_t action_type, const int32_t* xyz, int count) {
    if(!edit_mode_local() || !network_connected || !network_logged_in
       || count <= 0 || !xyz
       || (action_type != EDIT_MODE_BLOCK_BUILD && action_type != EDIT_MODE_BLOCK_DESTROY))
        return false;
    /* network_send's body cap is 511 bytes: 3 fixed bytes + 12 per block. */
    int sent = 0;
    while(sent < count) {
        int chunk = count - sent;
        if(chunk > 42) chunk = 42;
        uint8_t packet[3 + 42 * 12];
        packet[0] = EDIT_MODE_SUB_BATCH;
        packet[1] = (uint8_t)local_player_id;
        packet[2] = action_type;
        size_t pos = 3;
        for(int i = 0; i < chunk; i++) {
            const int32_t* block = xyz + (size_t)(sent + i) * 3;
            for(int axis = 0; axis < 3; axis++) {
                uint32_t v = (uint32_t)block[axis];
                packet[pos++] = (uint8_t)(v & 0xff);
                packet[pos++] = (uint8_t)((v >> 8) & 0xff);
                packet[pos++] = (uint8_t)((v >> 16) & 0xff);
                packet[pos++] = (uint8_t)((v >> 24) & 0xff);
            }
        }
        network_send(EDIT_MODE_PACKET_ID, packet, (int)pos);
        sent += chunk;
    }
    return true;
}
