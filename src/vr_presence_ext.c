#include <math.h>
#include <string.h>
#include "vr_presence_ext.h"

/* The pose as it came, in the AoS axes (x, y, z down). */
struct net_pose {
    uint8_t flags;
    float off[3][3]; /* head, left hand, right hand */
    float rot[3][4]; /* x, y, z, w */
};

/* Poses come 20-30 times a second and frames faster: drawn as they arrive,
   the head and hands would step. They are drawn one interval late instead,
   eased from the previous pose to the newest, as XRSpades does. */
static struct {
    struct net_pose pose, prev;
    double time, prev_time;
    bool has;
} poses[VR_PRESENCE_PLAYERS];
static bool negotiated;

void vr_presence_ext_reset_connection(void) {
    negotiated = false;
    memset(poses, 0, sizeof poses);
}
void vr_presence_ext_set_negotiated(bool enabled) {
    vr_presence_ext_reset_connection();
    negotiated = enabled;
}
bool vr_presence_ext_negotiated(void) { return negotiated; }
void vr_presence_ext_reset_map(void) { memset(poses, 0, sizeof poses); }
void vr_presence_ext_reset_player(unsigned int id) {
    if(id < VR_PRESENCE_PLAYERS) poses[id].has = false;
}

static float get_i16(const uint8_t* p) { return (float)(int16_t)(uint16_t)(p[0] | (p[1] << 8)); }

static void normalize4(float q[4]) {
    float l = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if(l < 1e-6F) {
        q[0] = q[1] = q[2] = 0.0F;
        q[3] = 1.0F;
        return;
    }
    for(int i = 0; i < 4; i++) q[i] /= l;
}

static void decode(const uint8_t* p, struct net_pose* out) {
    out->flags = p[0];
    for(int part = 0; part < 3; part++) {
        const uint8_t* b = p + 1 + part * 14;
        for(int i = 0; i < 3; i++) out->off[part][i] = get_i16(b + 2 * i) / 512.0F;
        for(int i = 0; i < 4; i++) out->rot[part][i] = get_i16(b + 6 + 2 * i) / 32767.0F;
        normalize4(out->rot[part]);
    }
}

void vr_presence_ext_receive(const void* data, size_t len, double now, bool force) {
    if((!negotiated && !force) || !data || len < 1) return;
    const uint8_t* p = data;
    if(p[0] != 0) return; /* Config, or a sub packet from a newer version. */
    /* A short pose is dropped: the next one is a few milliseconds away. */
    if(len < 2 + VR_PRESENCE_POSE_BYTES) return;
    unsigned int id = p[1];
    if(id >= VR_PRESENCE_PLAYERS) return;
    struct net_pose pose;
    decode(p + 2, &pose);
    /* After a gap (a respawn, a second without poses) there is nothing to
       ease from. */
    bool fresh = !poses[id].has || now - poses[id].time > 0.5 || now < poses[id].time;
    poses[id].prev = fresh ? pose : poses[id].pose;
    poses[id].prev_time = fresh ? now : poses[id].time;
    poses[id].pose = pose;
    poses[id].time = now;
    poses[id].has = true;
}

static float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

/* The short way round, then normalised: close enough to a slerp between
   poses a thirtieth of a second apart. */
static void blend_quat(const float a_in[4], const float b[4], float t, float out[4]) {
    float a[4] = {a_in[0], a_in[1], a_in[2], a_in[3]};
    if(a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3] < 0.0F)
        for(int i = 0; i < 4; i++) a[i] = -a[i];
    for(int i = 0; i < 4; i++) out[i] = a[i] + (b[i] - a[i]) * t;
    normalize4(out);
}

static void rotate(const float q[4], const float v[3], float out[3]) {
    /* v + 2w(q x v) + 2 q x (q x v) */
    float c1[3] = {q[1] * v[2] - q[2] * v[1], q[2] * v[0] - q[0] * v[2], q[0] * v[1] - q[1] * v[0]};
    float c2[3] = {q[1] * c1[2] - q[2] * c1[1], q[2] * c1[0] - q[0] * c1[2], q[0] * c1[1] - q[1] * c1[0]};
    for(int i = 0; i < 3; i++) out[i] = v[i] + 2.0F * (q[3] * c1[i] + c2[i]);
}

/* AoS (x, y, z down) to this client's world (x, up, z). */
static void to_world(const float v[3], float out[3]) {
    out[0] = v[0];
    out[1] = -v[2];
    out[2] = v[1];
}

static void make_part(const float off[3], const float q[4], struct vr_part* out) {
    static const float fx[3] = {1, 0, 0}, ry[3] = {0, 1, 0}, dz[3] = {0, 0, 1};
    float f[3], r[3], d[3];
    rotate(q, fx, f);
    rotate(q, ry, r);
    rotate(q, dz, d);
    to_world(off, out->offset);
    to_world(f, out->forward);
    to_world(r, out->right);
    to_world(d, out->up);
    for(int i = 0; i < 3; i++) out->up[i] = -out->up[i];
}

bool vr_presence_ext_frame(unsigned int id, double now, struct vr_frame* out) {
    if(id >= VR_PRESENCE_PLAYERS || !poses[id].has) return false;
    /* A player who took the headset off, or stopped sending, goes back to
       the ordinary animation after a second. */
    if(now - poses[id].time > 1.0 || now < poses[id].time) return false;
    const struct net_pose* a = &poses[id].prev;
    const struct net_pose* b = &poses[id].pose;
    float interval = clampf((float)(poses[id].time - poses[id].prev_time), 1.0F / 120.0F, 0.2F);
    float t = clampf((float)(now - poses[id].time) / interval, 0.0F, 1.0F);
    out->flags = b->flags;
    for(int part = 0; part < 3; part++) {
        float off[3], q[4];
        uint8_t bit = part == 1 ? VR_POSE_LEFT_HAND : VR_POSE_RIGHT_HAND;
        bool ease = part == 0 || ((a->flags & bit) && (b->flags & bit));
        for(int i = 0; i < 3; i++)
            off[i] = ease ? a->off[part][i] + (b->off[part][i] - a->off[part][i]) * t : b->off[part][i];
        if(ease)
            blend_quat(a->rot[part], b->rot[part], t, q);
        else
            memcpy(q, b->rot[part], sizeof q);
        make_part(off, q, part == 0 ? &out->head : &out->hand[part - 1]);
    }
    return true;
}
