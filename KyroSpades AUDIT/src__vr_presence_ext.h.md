# Audit: src/vr_presence_ext.h
- Lines/bytes: 60 lines, 2394 bytes. Role: public header for VR Presence extension 58 (`0x3A`, packet `0x7A`): documents the server-to-client pose/config wire format, defines flag bits, the decoded `vr_part`/`vr_frame` types, lifecycle/receive/query declarations, and one inline hand-presence helper. This client only receives poses; it never sends one.
- Overall risk verdict: Low. Declarative header with correct payload arithmetic and a self-contained include set; the only code body (the inline helper) silently maps invalid hand indices to the right hand and dereferences its pointer unchecked. Main residual risk is underspecified API contracts (null/time/reset/coordinate semantics) rather than demonstrable in-tree breakage.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-13 | Protocol comment | Pose `[0x7A][0][player id][56-byte payload]`, config `[0x7A][1][flags][max rate Hz]` (ignored), payload layout/scales/axes | Arithmetic verified (below); body/buttons/config bits undefined: S3 |
| 14-19 | Include guard + includes | Guard; `stdbool.h`, `stddef.h`, `stdint.h` cover `bool`/`size_t`/`uint8_t` | OK, self-contained |
| 20-24 | ID/size constants | Ext `0x3A`=58 (matches comment), packet `0x7A`, 256 players, 56 pose bytes | OK; unparenthesized macros: Suggestions |
| 25-30 | Pose flag bits + hand enum | Left `0x01`, right `0x02`, body `0x04`, tool-in-left `0x08`; `VR_HAND_LEFT=0`, `VR_HAND_RIGHT=1` | Bit/enum order consistent; no hand count: Suggestions |
| 31-37 | `struct vr_part` | Eye-relative `offset[3]` plus `forward`/`right`/`up` basis, all `float[3]` (48 bytes) | Units/axis mapping/handedness unstated: S4 |
| 38-43 | `struct vr_frame` | `flags`, `head`, `hand[2]` (~148 bytes with padding; not a wire struct) | No body/buttons fields despite payload: S3 |
| 44-55 | API declarations | Reset connection/map/player, negotiated get/set, `receive(data,len,now,force)`, `frame(id,now,out)` with 1-second expiry | Preconditions/semantics undocumented: S1, S2, S6 |
| 56-58 | `vr_frame_has_hand` | Tests left/right flag bit selected by `hand` | F1 |
| 59-60 | Guard close | Blank line, `#endif` | OK |

Payload check: flags 1 + 3 parts × (3×i16 position + 4×i16 quaternion) = 1 + 42 = 43, + body 3×f32 = 55, + buttons u8 = 56 = `VR_PRESENCE_POSE_BYTES`. Offset range is inherently bounded: i16/512 ∈ [-64, 63.998] blocks. No allocation, loops, GL, or I/O in this file.

## Confirmed bugs
### [F1] `vr_frame_has_hand` treats every non-left hand as right and dereferences `f` unchecked — Severity: Low; Category: logic/API robustness; Location: lines 56-58
- Evidence: `return (f->flags & (hand == VR_HAND_LEFT ? VR_POSE_LEFT_HAND : VR_POSE_RIGHT_HAND)) != 0;`
- Why wrong: `hand` is a plain `int`, not the enum, and the ternary has no invalid case. `hand` = 2, -1, or any corrupted value returns right-hand presence instead of false/asserting; `f == NULL` is an immediate null dereference. A helper that looks like a guard therefore cannot be used to validate an index before `hand[hand]`.
- Trigger/specific case: future/refactored caller passes an out-of-range hand (e.g. a tool-hand index computed from flags) or a null frame. Known in-tree callers do not trigger it: `player.c:2094-2095` passes a value already constrained to `VR_HAND_LEFT`/`VR_HAND_RIGHT`, and `player.c:2048-2050` passes `h` then indexes `hand[h]`, so `h` must already be 0/1 there (invalid `h` would be OOB at line 2050 regardless — the helper just fails to catch it first).
- In-game/runtime effect: latent only — wrong hand/tool drawn for a VR player, or a crash on null; no current call site shown to do either.
- Suggested fix:
  ```c
  static inline bool vr_frame_has_hand(const struct vr_frame* f, int hand) {
      if(!f) return false; /* plus assert(f) in debug builds */
      if(hand == VR_HAND_LEFT)  return (f->flags & VR_POSE_LEFT_HAND) != 0;
      if(hand == VR_HAND_RIGHT) return (f->flags & VR_POSE_RIGHT_HAND) != 0;
      return false;
  }
  ```

No other confirmed bugs: the header is otherwise declarations/constants, flag-bit-to-enum mapping is consistent, and cross-file grep shows the implementation guards the two range checks this header implies (`vr_presence_ext.c:33` player id on reset, `:63` minimum pose length, `:65`/`:118` id < 256 on receive/query).

## Suspected issues / needs runtime test
### [S1] Null/length/time preconditions of `receive`/`frame` undocumented — Severity: Low (suspected); Category: contract/crash; Location: lines 50-55
- Evidence: `void vr_presence_ext_receive(const void* data, size_t len, double now, bool force);` and `bool vr_presence_ext_frame(unsigned int id, double now, struct vr_frame* out);` with only "`data` starts at the sub packet" documented. It is not stated whether `len` must be exactly 58 for a pose (sub-id + player id + 56) or a minimum (trailing bytes = forward-compat or malformed?), whether `data`/`out` may be null, what `now`'s units/epoch are, or that it must be finite/monotonic. Grep shows length/id guards in the `.c`, but null handling was not visible in the matched lines.
- Trigger: `receive(NULL, 58, ...)`; `frame(id, now, NULL)` for a player with a stored pose; `now` = NaN/Inf.
- Effect: possible null deref, or a pose that never expires/interpolates wrongly under NaN time comparisons.
- Test: small harness under ASan/UBSan calling both with null and NaN/Inf `now` after injecting one valid pose; then document the resulting contract in the header.

### [S2] Reset/negotiation semantics unspecified — Severity: Low (suspected); Category: state machine/contract; Location: lines 45-49
- Evidence: three resets (`reset_connection`, `reset_map`, `reset_player`) plus `set_negotiated` with no comment stating which clear stored poses, which clear the negotiated flag, or whether `set_negotiated(false)` discards poses. Grep shows `vr_presence_ext.c:27` `set_negotiated` calls `reset_connection`, and callers reset on connection events (`network.c:2190,2316,2438,2619`), map change (`network.c:835`, `demo.c:649`), and player events (`network.c:687,737,811,1154`) — correct today, but only by convention.
- Trigger: a future caller calls `reset_connection` after `set_negotiated(true)` expecting poses-only clearing (or vice versa), or adds a reconnect path that resets the map but not the connection.
- Effect: VR poses silently never drawn (negotiation cleared) or a stale "ghost" head/hands carried across servers/maps until the 1-second expiry.
- Test: sequence test — negotiate, inject pose, apply each reset in turn, assert `negotiated()` and `frame()` results; encode the table as a header comment.

### [S3] Body position and buttons are on the wire but unreachable through the API — Severity: Low (suspected); Category: feature silently dropped; Location: lines 8-12, 39-43
- Evidence: payload documents `4 body position follows`, `body 3 x f32; buttons u8`, yet `struct vr_frame` has only `flags`, `head`, `hand[2]` — no `body[3]`, no `buttons`, and no button-bit or config-flag definitions anywhere in the header. If `VR_POSE_BODY` is passed through in `flags`, a consumer can see the bit but cannot obtain the position it announces.
- Trigger: VR player leans/crouches so eye-relative hand offsets diverge from the rendered body, or a feature wants trigger/grip state.
- Effect: hands/head anchored to the entity eye instead of the tracked body (visual swim/detachment); buttons unusable. May be intentional (body redundant with entity position) — header does not say.
- Test: inject a pose with body flag and a body position far from the eye; check whether `frame()` offsets change. If dropped by design, state so and consider masking `VR_POSE_BODY` out of exposed `flags`.

### [S4] Decoded coordinate contract underspecified — Severity: Low (suspected); Category: coordinate/sign documentation; Location: lines 10-12, 32-37
- Evidence: wire data is "in the AoS world axes (z down)"; `vr_part` is "in this client's world axes (x, up, z)" — mixing axis names with a direction, with no explicit mapping/signs (client up = -AoS z? client z = +AoS y or -AoS y?), no offset units stated (blocks presumed), no statement that `forward`/`right`/`up` are unit length or which handedness relates them, and no semantic definition of a hand's forward (fingers? palm normal?) which tool rendering depends on (`player.c:2094-2097`).
- Trigger: renderer/tool-attachment code written from this header alone, or a server sending the opposite z-sign convention.
- Effect: mirrored hands, tool pointing backwards, or offset scale error — all integration-consistent today only because both sides were written together.
- Test: inject a known offset (e.g. +512 = +1 block on each wire axis in turn) and identity/90° quaternions; record decoded `offset`/basis and write the mapping table into the comment.

### [S5] Untrusted-pose sanitisation not specified — Severity: Low (suspected); Category: untrusted input; Location: lines 8-13, 52
- Evidence: header states quaternion components are a "unit quaternion ... times 32767" but does not state that `receive` validates/normalises. A malicious/buggy server can send an all-zero or non-unit quaternion, unknown flag bits `0xF0`, NaN/Inf body floats, a sub-packet id other than 0/1, or the config sub-packet (documented ignored). Length/id guards exist in the `.c` per grep; value sanitisation was not verified.
- Trigger: crafted pose packet from server/demo file (demo playback passes `force`, bypassing negotiation).
- Effect: NaN basis vectors propagating into rendering matrices (invisible/exploding model) if normalisation divides by a zero length.
- Test: fuzz `receive` with zero/extreme quaternions, `0xFF` flags, NaN body, sub-ids 2-255; assert `frame()` output is always finite.

### [S6] Expiry/interpolation boundary and clock behaviour vague — Severity: Low (suspected); Category: timing/feel; Location: lines 53-55
- Evidence: "eased from the previous pose to the newest, or false when there is none newer than a second" — boundary at exactly 1.0 s, behaviour with a single stored pose, `now` earlier than the newest pose (demo seek backwards, clock reset), and easing duration vs actual sender rate are all unstated. Config's max-rate byte is ignored, so expiry cannot adapt to a slow sender.
- Trigger: sender below ~1 Hz, demo seek, or frame query exactly at the boundary.
- Effect: hands/head flickering in/out, frozen then snapping, or extrapolated overshoot.
- Test: inject poses at t=0 and t=0.5; query at t=0.25, 1.0, 1.5, 1.5001, and t=-1; record presence and offsets.

## Gameplay / physics / feel risks
No physics in this file. Feel risks are presentational and cross-referenced: fixed 1-second expiry plus unspecified easing can make a remote VR player's head/hands lag, swim, freeze, or flicker (S6), especially since the config rate is ignored; dropped body position can detach hands from the rendered torso when the player leans (S3); an invalid hand index is masked rather than caught (F1). No dt/frame-rate dependence is introduced by the header itself — `now` is caller-supplied.

## Suggestions (not bugs)
1. Parenthesize macro values (`#define VR_PRESENCE_POSE_BYTES (56)`) and add named constants for sub-packet ids (pose 0, config 1) and extension version 1 — `network.c:1855,1947` currently hardcode version 1; a version bump would otherwise be a multi-file hunt. Low effort/risk.
2. Add `VR_HAND_COUNT` to the enum and size `hand[VR_HAND_COUNT]`; type `vr_frame_has_hand`'s parameter as the enum. Removes magic 2 and makes invalid hands a compile-time-visible misuse. Low risk.
3. Document the contract in one comment block: `len` includes sub-id+player-id (58 minimum for pose, top-level `0x7A` excluded), null rules, `now` in monotonic seconds, reset/negotiation table (S2), axis/unit mapping (S4), body/buttons dropped-or-exposed (S3). Zero runtime risk, prevents the suspected class entirely.
4. Add a `vr_frame_tool_in_left_hand` inline next to `vr_frame_has_hand` so consumers stop open-coding flag tests (`player.c:2094`). Trivial.
5. Optional `_Static_assert` tying the documented payload arithmetic to `VR_PRESENCE_POSE_BYTES` where parsing offsets are defined, so a future payload change fails at compile time. Note `vr_frame` itself must not be static-asserted as wire layout — it is padded and decoded.
6. No `extern "C"` needed: cross-file check found only `.c`/`.h` sources (87/93) and no C++ files.

## Cross-file checks
One batched grep over `src/` for `vr_presence_ext_*`, `vr_frame_has_hand`, `VR_PRESENCE*`, `VR_POSE_*`, `VR_HAND_*`, `vr_frame`, `vr_part` (39 hits excluding this header); matching lines only, no whole files read:
- `vr_presence_ext.c:19,22,26-27,30-33,58,63,65,104,117-118,129` — implementation exists; id/length guards and `set_negotiated`→`reset_connection` confirmed; null/value sanitisation not visible (S1, S5).
- `network.c:687,737,811,1154` reset-player, `:835` reset-map, `:1855-1857` negotiate on ext id/version ≥1, `:1947` advertise version 1, `:2190,2316,2438,2619` reset-connection, `:2817` `receive(data,len,game_time(),demo_is_playing())`, `:2882` packet `0x7A` dispatch — caller conventions for S2; `force` = demo playback only.
- `player.c:1899,1916` frame query guarded by id/alive checks, `:2048-2051` hand loop + `hand[h]`, `:2094-2097` tool-hand selection — F1 trigger analysis, S3/S4 consumers.
- `demo.c:514,649` reset connection/map on demo start/map — S2/S6 context.
- Arithmetic verified in the same script: payload sums to 56; pose packet is 59 bytes including `0x7A` (58 from sub-packet).

## Coverage statement
Read all 60 lines (1-60) of `src/vr_presence_ext.h` in one numbered pass; block table tiles 1-EOF with no gaps. Cross-file evidence is limited to the grep lines listed above — the bodies of `vr_presence_ext.c` functions, renderer use of the basis vectors, and server-side pose generation were not read, so null handling (S1), value sanitisation (S5), exact reset semantics (S2), and interpolation details (S6) could not be verified from this file and are labelled suspected accordingly.
