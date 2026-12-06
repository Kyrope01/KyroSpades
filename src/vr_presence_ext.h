/* VR Presence v1 (XRSpades): a VR player's tracked head and hands, relayed by
 * the server to every client that took extension 58, so a flat client can
 * draw them. This client only receives; it never sends a pose.
 *
 *   Pose, server to client:   [0x7A][0][player id][payload]
 *   Config, server to client: [0x7A][1][flags][max rate Hz]  (ignored here)
 *
 * Payload, 56 bytes, little endian: flags u8 (1 left hand, 2 right hand,
 * 4 body position follows, 8 tools in the left hand); head, left hand and
 * right hand, each position 3 x i16 (1/512 block, offset from the sender's
 * eye) and rotation 4 x i16 (unit quaternion x, y, z, w times 32767), in the
 * AoS world axes (z down); body 3 x f32; buttons u8.
 * Packet numbers include their top-level ID only in network_send/dispatch. */
#ifndef VR_PRESENCE_EXT_H
#define VR_PRESENCE_EXT_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define VR_PRESENCE_EXT_ID 0x3A
#define VR_PRESENCE_PACKET_ID 0x7A
#define VR_PRESENCE_PLAYERS 256
#define VR_PRESENCE_POSE_BYTES 56

#define VR_POSE_LEFT_HAND 0x01
#define VR_POSE_RIGHT_HAND 0x02
#define VR_POSE_BODY 0x04
#define VR_POSE_TOOL_IN_LEFT_HAND 0x08

enum { VR_HAND_LEFT = 0, VR_HAND_RIGHT = 1 };

/* One tracked part in this client's world axes (x, up, z): the offset from
   the sender's eye, and its forward, right and up directions. */
struct vr_part {
    float offset[3];
    float forward[3], right[3], up[3];
};

struct vr_frame {
    uint8_t flags;
    struct vr_part head;
    struct vr_part hand[2];
};

void vr_presence_ext_reset_connection(void);
void vr_presence_ext_set_negotiated(bool enabled);
bool vr_presence_ext_negotiated(void);
void vr_presence_ext_reset_map(void);
void vr_presence_ext_reset_player(unsigned int id);
/* `data` starts at the sub packet. A demo plays back poses even when it was
   started after the handshake, so its player passes `force`. */
void vr_presence_ext_receive(const void* data, size_t len, double now, bool force);
/* The pose to draw this player with at `now`, eased from the previous pose to
   the newest, or false when there is none newer than a second. */
bool vr_presence_ext_frame(unsigned int id, double now, struct vr_frame* out);
static inline bool vr_frame_has_hand(const struct vr_frame* f, int hand) {
    return (f->flags & (hand == VR_HAND_LEFT ? VR_POSE_LEFT_HAND : VR_POSE_RIGHT_HAND)) != 0;
}

#endif
