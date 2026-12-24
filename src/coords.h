/* Canonical coordinate conversions shared by future modules.
 *
 * KyroSpades render/world frame:
 *   x = east/west, y = up, z = north/south
 *
 * AoS protocol wire frame:
 *   x = east/west, y = north/south, z = down from map top
 *
 * The base protocol uses 63 as water level. Conversions are kept tiny and
 * inline so packet handlers and rendering code can share one definition
 * instead of repeating raw axis swaps. */
#ifndef KYROSPADES_COORDS_H
#define KYROSPADES_COORDS_H

typedef struct ks_vec3f {
        float x, y, z;
} ks_vec3f;

static inline ks_vec3f ks_wire_to_world(ks_vec3f wire) {
        ks_vec3f world = { wire.x, 63.0F - wire.z, wire.y };
        return world;
}

static inline ks_vec3f ks_world_to_wire(ks_vec3f world) {
        ks_vec3f wire = { world.x, world.z, 63.0F - world.y };
        return wire;
}

/* Direction vectors are not translated: only the up/down axis flips. */
static inline ks_vec3f ks_wire_dir_to_world(ks_vec3f wire) {
        ks_vec3f world = { wire.x, -wire.z, wire.y };
        return world;
}

static inline ks_vec3f ks_world_dir_to_wire(ks_vec3f world) {
        ks_vec3f wire = { world.x, world.z, -world.y };
        return wire;
}

#endif
