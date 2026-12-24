/* aosprotocol Edit Mode v1 (extensions/edit-mode.md): extension 0x36,
   packet 0x76. Server-granted building permissions per player. */
#ifndef EDIT_MODE_H
#define EDIT_MODE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define EDIT_MODE_EXT_ID 0x36
#define EDIT_MODE_PACKET_ID 0x76
#define EDIT_MODE_VERSION 1
#define EDIT_MODE_SUB_STATE 0
#define EDIT_MODE_SUB_BATCH 1
#define EDIT_MODE_BLOCK_BUILD 0
#define EDIT_MODE_BLOCK_DESTROY 1
#define EDIT_MODE_PLAYERS 256

void edit_mode_reset_connection(void);
void edit_mode_set_negotiated(bool enabled);
bool edit_mode_negotiated(void);
void edit_mode_clear_player(int id);
bool edit_mode_player(int id);
bool edit_mode_local(void);
bool edit_mode_any(void);
/* Sub-packet 0 payload after the top-level packet id:
   sub-id, player-id, state. */
bool edit_mode_receive_state(const uint8_t* data, size_t len);
/* Send sub-packet 1 to build or destroy many blocks. xyz is a flat array of
   wire coordinates (x, y, z) triplets. */
bool edit_mode_send_batch(uint8_t action_type, const int32_t* xyz, int count);
#endif
