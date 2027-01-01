# Audit: src/coords.h
- Lines/bytes: 40 lines, 1196 bytes.
- Role: Header-only canonical conversions between the AoS wire frame (x east/west, y north/south, z down from map top) and the KyroSpades world frame (x east/west, y up, z north/south), for both positions (with the 63 offset) and direction vectors (sign flip only). It defines one `ks_vec3f` value type and four `static inline` functions; no state, allocation, pointers, or I/O.
- Overall risk verdict: **Low.** The math itself is correct and exactly invertible over the map domain, and a cross-file grep shows the header currently has **zero includers/callers**, so nothing in it can affect runtime today. The real risks are latent: its contract does not distinguish continuous positions from block cells (where neighbouring code documents a 64-Z vs 63-Z distinction and uses `63-Z+1` variants this API cannot express), and the "canonical/shared" claim is not yet realised, leaving dozens of raw axis swaps as the de-facto definition.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-11 | Header comment | Documents both frames, water level 63, intent to share one definition | OK frames; contract gap F2 |
| 12-13 | Include guard | `KYROSPADES_COORDS_H` guard open | OK |
| 14-17 | `ks_vec3f` typedef | Plain struct of three `float`s | OK (see Suggestions re layout) |
| 18-22 | `ks_wire_to_world` | `(x, 63-z, y)` position conversion | Math OK; F1, F2 |
| 23-27 | `ks_world_to_wire` | `(x, z, 63-y)`, exact inverse of above | Math OK; F1, F2 |
| 28-33 | `ks_wire_dir_to_world` | `(x, -z, y)`, no translation for directions | OK; S1 |
| 34-38 | `ks_world_dir_to_wire` | `(x, z, -y)`, exact inverse direction conversion | OK; S1 |
| 39-40 | Blank + `#endif` | Closes guard | OK |

Verification of the math: the position map's linear part is the matrix rows `(1,0,0) (0,0,-1) (0,1,0)`, determinant +1 (a proper rotation, no mirroring), and the direction functions apply exactly that linear part / its transpose inverse, so directions are consistent with positions. Round-trips are identities (checked arithmetically for wire z in {-1,0,1,32,62,63,64,100}); integer coordinates in map range are exact in `float`. Axis assignment matches existing code, e.g. `network.c:751` (`pos.y = 63.0F - p->z`) and `network.c:985-1030` (world triple `p->x, 63.0F - p->z, p->y`), and `grenade.c:161/181/194/243` uses the same `63.0F -` form both ways.

## Confirmed bugs
### [F1] "Canonical/shared" header is dead code; raw conversions remain the real definition — Severity: Low; Category: integration / divergence risk; Location: lines 1, 9-11 (whole file)
- Evidence: `/* Canonical coordinate conversions shared by future modules.` … `instead of repeating raw axis swaps. */`
- Why wrong: A recursive grep of `src/` for `coords.h|ks_wire|ks_world|ks_vec3f` returned **0 hits outside this file** — nothing includes or calls it. Meanwhile the literal `63.0F -` pattern alone has 37 hits outside this file across `network.c`, `hud.c`, `main.c`, `grenade.c`, `player.c`, `pie_menu.c`, etc. (plus integer `63 -` forms). So the stated purpose is unmet and there are currently two sources of truth, one of them inert. (The comment does say "future modules", so this is an unfinished-integration defect, not a runtime bug.)
- Trigger/specific case: Any future fix to the offset/sign convention made here silently changes nothing; conversely a fix made at raw call sites makes this header wrong without any compile error.
- In-game/runtime effect: None today. Future effect: inconsistent height/aim between migrated and unmigrated systems.
- Suggested fix: Either adopt it at the packet-handler sites (`network.c:751,777,985-1030,1286` are the natural first batch) or delete the header until adoption. Add a CI grep/test asserting at least the network handlers use it once adopted.

### [F2] Contract does not distinguish continuous positions, block cells, and object origins (63-Z vs 64-Z vs 63-Z+1) — Severity: Low; Category: API contract / off-by-one trap; Location: lines 1-11, 19-27
- Evidence: `ks_vec3f world = { wire.x, 63.0F - wire.z, wire.y };` with no statement of what kind of quantity `wire` holds.
- Why wrong: Neighbouring code explicitly documents that this distinction matters: `block_placement.h:7-8` states block cells map as `63-Z` while continuous positions geometrically map as `64-Z`, and that KS-stored physics positions use `63-Z` (so +1 is needed before comparing against map cells). Separately, object placement uses a third variant, `63.0F - …z + 1.0F` (`main.c:420-448`). This header's single float position conversion matches the KS-stored/entity convention (verified against `network.c` above) but never says so, never gives valid ranges (wire x/y, z 0..63; world y 0..63), and provides no integer cell variant — so a future caller doing block placement, raycast cell lookup, or tent/base placement can pick this "canonical" function and be off by exactly one block vertically, with the header's authority encouraging it.
- Trigger/specific case: Future module converts a wire block-action coordinate or a CTF base position with `ks_wire_to_world` and compares/places against map cells or object origins.
- In-game/runtime effect: None today (no callers, F1). After adoption: blocks/entities rendered or collided one cell too low/high; placement preview vs server disagreement.
- Suggested fix: Document in the header: "continuous entity positions in KS stored convention only; not block cells (use `ks_wire_cell_to_world` below), not object origins (+1)". Add an integer variant, e.g. `typedef struct { int x,y,z; } ks_vec3i; static inline ks_vec3i ks_wire_cell_to_world(ks_vec3i w){ ks_vec3i r={w.x,63-w.z,w.y}; return r; }`, and name the offset once: `#define KS_WIRE_Z_OFFSET 63.0F` used by both position functions (currently the magic `63.0F` is duplicated at lines 20 and 25, so the pair can drift apart in a future edit and break invertibility).

## Suspected issues / needs runtime test
### [S1] No NaN/Inf/huge-value policy for untrusted wire input — Severity: Low (suspected); Category: input validation; Location: lines 19-38
- Evidence: all four functions are bare arithmetic, e.g. `63.0F - wire.z`, `-wire.z`.
- Why suspected: If a future packet handler feeds unvalidated wire floats through these, NaN/Inf propagate unchanged into world positions/directions (NaN positions typically poison physics/rendering and can wedge an entity permanently), and `wire.z` near `-FLT_MAX` makes `63.0F - wire.z` overflow to `+Inf`. The bare arithmetic matches existing raw conversions, but at least the checked `network.c` handlers validate first (`net_coord_f32`/`net_axis_f32` guards at `network.c:999-1004,1023-1026`, rejecting bad transforms/positions before the `63.0F - p->z` conversions), so current raw sites are not shown to be unvalidated. With no callers of this header there is no confirmed path; the open point is only that the header never states whether validation belongs here or at the packet boundary (existing practice points to the boundary).
- Trigger/specific case: Malformed/hostile position or orientation packet with NaN/Inf/extreme components, after adoption (F1).
- In-game/runtime effect: Potential invisible/stuck player, broken camera, or NaN-spread into interpolation — unconfirmed.
- How to test: After first adoption, send a position packet with NaN and with `z = -3.4e38` components to a test client and observe entity/camera state; decide and document whether these functions sanitize (e.g. `isfinite` clamp) or callers must.
- Suggested fix: At minimum document "inputs must be finite; callers validate wire data"; optionally assert in debug builds.

## Gameplay / physics / feel risks
- Direction conversion sign is correct relative to the position map (see coverage note), so adopting these for orientation/aim should not mirror pitch — the classic failure mode here is absent.
- The one feel-relevant risk is F2's latent one-block vertical offset if misapplied to cells/objects, plus F1's divergence risk during partial migration (e.g. grenades converted, players not). No dt, interpolation, collision, or state-machine code exists in this file.

## Suggestions (not bugs)
1. **Designated initializers** — `ks_vec3f world = { .x = wire.x, .y = 63.0F - wire.z, .z = wire.y };` makes axis order self-checking in review; zero cost, tiny edit. Same for the other three.
2. **State compass signs** — comment says z/y are "north/south" but not which sign is north in either frame; one line prevents a future 180° yaw flip when someone derives orientation from this header alone. Benefit high for a coords header, effort trivial. (Existing usage confirms wire +y == world +z, but not its compass meaning, so I have not asserted it.)
3. **Unit tests** — round-trip identity, fixed points (wire z=63 ↔ world y=0 water level; z=0 ↔ y=63), and direction basis vectors; cheap insurance for F1's migration. Note `-0.0F` can appear in direction outputs (`-wire.z` with z=+0); harmless for arithmetic/comparison, only observable via `atan2(-0.0F, …)` sign or bit patterns — normalize with `+ 0.0F` only if a test ever cares.
4. **Layout note** — if `ks_vec3f` is ever `memcpy`'d to/from a packet, its size/packing/endianness are assumed, not asserted; add `_Static_assert(sizeof(ks_vec3f)==12, …)` at that point, not before. Currently pass-by-value only, no issue.
5. Portability is fine as-is: `static inline` + include guard work in C and C++; no `extern "C"` needed since nothing has external linkage.

## Cross-file checks
All via one batched grep script over `src/` (no other file read in full):
- `coords.h|ks_wire|ks_world|ks_vec3f`: 0 hits outside `coords.h` — basis for F1.
- `63…-` conversions: `network.c:751,777` (player/camera y), `network.c:985-1030` (world triple ordering), `network.c:1286,1351`, `grenade.c:161,181,194,243`, `hud.c:1044,2734,4115,4835-4845,4936` — all confirm `63.0F - z` and world z = wire y.
- `block_placement.h:7-8`: documents cell `63-Z` vs continuous `64-Z` vs KS-stored `63-Z` — basis for F2.
- `main.c:420-448`: `63.0F - z + 1.0F` object variant — basis for F2. Integer cell forms `63 - (int)p->z` at `network.c:352-461` also noted.
- Axis-swap initializer pattern `{.x, .z, .y}`: 0 hits elsewhere.
- Arithmetic checks (same script): position/direction round-trips and boundary values listed in coverage section.

## Coverage statement
Read all 40 lines (1-40) of `src/coords.h` in full from numbered output; block table tiles 1-EOF with no gaps. Cross-file verification was grep-level only (matching lines, not whole files), so validation at raw sites beyond the checked `network.c` guards (see S1), the compass meaning of +z, and whether the `+1.0F` object variant is itself correct could not be verified and are not asserted. No runtime test was possible or needed: the header has no callers, and its behaviour is pure arithmetic verified by hand/script.

## Verification pass 1
- Source lines re-read: 40; findings checked: 3 (F1, F2, S1; 5 suggestions also reviewed); corrections: (1) F1 raw-conversion count replaced unverified '~100 hits' for `63-` with verified 37 literal `63.0F -` hits outside coords.h; (2) S1 narrowed — checked network.c handlers do validate via net_coord_f32/net_axis_f32 (999-1004, 1023-1026) before converting, so S1 is only an undocumented-precondition point, kept Suspected Low; (3) coverage statement updated to match (2). Math re-derived: position/direction maps are exact inverses, determinant +1, signs match network.c:751,777,985-1030 and grenade.c:161,181,194,243; F1 zero includers/callers re-grepped; F2 basis re-verified at block_placement.h:6-8 and main.c:420-448 (+1.0F variant).
- False positives removed/downgraded: none (F1/F2 kept Confirmed Low as latent integration/contract defects with no runtime effect today, as stated; S1 kept Suspected).
- Missed findings added: none — block-by-block re-scan (guard, struct, 4 functions) found no memory/OOB/overflow beyond S1, no off-by-one beyond F2, -0.0F already in Suggestion 3.
- Coverage fixes: none — table tiles 1-40 contiguously with correct block ranges.
- Remaining unverified: hud.c:4835-4845 and network.c:352-461 integer-form ranges not re-grepped; compass meaning of +z; correctness of the +1.0F object variant itself; validation at raw sites beyond checked network.c handlers; runtime NaN behaviour (no callers).
