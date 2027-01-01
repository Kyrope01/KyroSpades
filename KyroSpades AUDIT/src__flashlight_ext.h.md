# Audit: src/flashlight_ext.h
- Lines/bytes: 30 lines, 1420 bytes.
- Role: Interface for aosprotocol Flashlight V1: constants (ext ID `0x32`, packet ID `0x72`, 256 players), 6-byte `flashlight_beam` struct, and declarations for negotiation/reset, packet receive/request, on/beam queries, flicker timing. No executable code; behaviour lives in implementation/callers.
- Overall risk verdict: **Low.** Nothing here can crash/corrupt by itself (self-contained includes, six `uint8_t` fields, correct comment arithmetic). Risk is contractual: framing, range, lifecycle, and time-base semantics are unstated, so a wrong guess causes silent desync/wrong light, not a compile error.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-2 | File comment | Protocol/revision; packet numbers include top-level ID only in `network_send`/dispatch | Ambiguous; S1 |
| 3-7 | Guard + includes | `FLASHLIGHT_EXT_H`; `<stdbool.h>/<stddef.h>/<stdint.h>` | OK, self-contained |
| 8-10 | Constants | `FLASHLIGHT_EXT_ID 0x32`, `FLASHLIGHT_PACKET_ID 0x72`, `FLASHLIGHT_PLAYERS 256` | OK; no version/sub-ID/sentinel constants; S7 |
| 11-16 | Beam comment + struct | Reach/cone/RGB/flicker docs; six `uint8_t` in wire order | Math OK; units/angle unstated; S6 |
| 17-21 | Lifecycle decls | `reset_connection/set_negotiated/negotiated/reset_map/reset_player(id,left)` | Side effects undocumented; S5 |
| 22 | `flashlight_ext_receive(data,len)` | Inbound untrusted packet entry | Framing/null/len unstated; S1 |
| 23-24 | `flashlight_ext_on/beam` | Per-player queries; beam by value | Out-of-range unstated; S3 |
| 25-26 | `flashlight_ext_request(id,out[3])` | 3-byte payload for `0x72`; sender prepends ID | Buffer/id contract unstated; S2 |
| 27-29 | `flashlight_ext_dark(id,time)` | Flicker dropout shared by beam/glare | Time base/NaN unstated; S4 |
| 30 | `#endif` | Closes guard | OK |

## Confirmed bugs
None found. Confidence: all lines read; no bodies, expressions, accesses, casts, or allocation. Macros are single positive literals (`0x32/0x72/256`), so no precedence/negative-conversion trap; `id < FLASHLIGHT_PLAYERS` converts 256 to unsigned harmlessly. Comment math verified: `255*180/256=179.296875` deg (stated ~179.3), flicker max `255/512=0.498`. Includes exactly cover types used. Grep snippets show implementation range-checking `id` in `reset_player/on/beam/dark` (but not `request`, which truncates it; S2), so unsigned ids are not alone an OOB hole in those four. Remaining items depend on implementation/caller behaviour not declared here, hence suspected.

## Suspected issues / needs runtime test
### [S1] `receive` framing unstated — Severity: Low; Category: protocol/untrusted-input contract; Location: 1-2, 22
Evidence: `void flashlight_ext_receive(const void *data, size_t len);` vs request side explicitly `Payload for packet 0x72 (network_send prepends the top-level ID)` (line 25). No statement whether `data` includes `0x72`, NULL/`len==0` legality, min/max len, or internal sub-ID dispatch. Implementation snippet shows `p[0]` is the sub-ID and guards `!data || len<1`, with exact-length checks for sub-IDs 0/2 (`flashlight_ext.c:40-44,56`), so null/empty and truncated sub-ID 0/2 packets are no-ops there — the gap is documentation, not observed misparsing. Trigger: a future dispatcher passing raw packet (or stripping extra byte) shifts all fields. Effect: wrong players lit/colours or extension dead, silently. Test: feed known capture with/without `0x72` prefix; exactly one framing should light expected player. Fix: document payload-after-ID (or with-ID), null/len rules, malformed-input-ignored.

### [S2] `request` buffer/invalid-id contract unstated — Severity: Low; Category: memory-safety contract; Location: 26
Evidence: `void flashlight_ext_request(unsigned int id, uint8_t out[3]);` Array decays to pointer; non-NULL/3-writable-bytes and payload for `id>=256`/not-negotiated unstated. Snippets `flashlight_ext.c:35-37` set `out[1]=(uint8_t)id` without a range check and `out[2]=flashlight_ext_on(id)?0:1`, so an invalid id aliases: `256` requests turn-on for player 0 and `UINT_MAX` for player 255 (since `on(invalid)==false`). Trigger: future caller with NULL/short buffer trusting `[3]`, or unassigned local id. Effect: crash on a bad buffer, or a spurious turn-on request for the aliased player. Test: call `id=256/UINT_MAX`, inspect `out[0..2]`; check callers' buffer sizes (HUD caller is sized). Fix: document requirement, or return `bool` success.

### [S3] Id range/out-of-range returns unstated; `beam` masks invalid ids — Severity: Low; Category: API contract; Location: 10, 21, 23-24, 29
Evidence: `FLASHLIGHT_PLAYERS 256` defined but valid `0..255` and out-of-range results never stated; snippet `flashlight_ext.c:32` returns default beam out of range, indistinguishable from valid defaults; `beam()` also ignores `negotiated` (unlike `on/dark`), returning the default/personal beam while not negotiated. Trigger: signed local id `-1` -> `UINT_MAX`, or roster overrun; safe from OOB per snippets, but rendering from `beam()` without `on()` gate draws default light for nonexistent player. Effect: phantom light/glare. Test: query 255/256/`UINT_MAX` on all three; audit render callers for `on()` gating. Fix: one comment stating range + per-function out-of-range results.

### [S4] `dark` time base/units/non-finite unstated — Severity: Low; Category: timing contract; Location: 27-29
Evidence: `bool flashlight_ext_dark(unsigned int id, double time);` Comment promises beam/glare "drop out together" but omits seconds vs ms, monotonic vs wall, epoch, negative/NaN/Inf behaviour. Implementation casts `(uint32_t)(time*12.0)` (`flashlight_ext.c:82`), so negative/NaN/Inf or `time > UINT32_MAX/12` s (~11.3 years, e.g. wall-epoch seconds) is undefined behaviour in C, not merely a wrong phase. Trigger: callers passing different bases, clock reset/wrap, non-finite time. Effect: beam/glare desync, stuck dark/lit, flicker rate 1000x off, or UB on the cast. Test: sweep `t`, measure dark fraction vs `flicker/512`; try NaN/-1/large epoch for stuck state. Fix: document monotonic-seconds (actual caller base, e.g. `window_time()`), same base all callers, non-finite handling.

### [S5] Reset/negotiation lifecycle undocumented — Severity: Low; Category: state-machine contract; Location: 17-21
Evidence: Five lifecycle functions, no comments; `left` in `reset_player(id,left)` undefined in the header (implementation: always clears on-state; `left==true` also clears the personal beam, `false` preserves it, `flashlight_ext.c:23-26`). Snippets: `set_negotiated` calls `reset_connection` (`flashlight_ext.c:16-18`); `reset_map` only zeroes on/off states (`:22`), so beams survive map reset but negotiation toggles wipe connection state — uninferable from header. Trigger: mid-session renegotiation, map change expecting beam reset, `left` passed backwards. Effect: stale beam across maps, stuck on/off, join/leave leak. Test: set personal beam, then toggle negotiated, `reset_map`, `reset_player(id,true/false)`; record `on/beam` vs intended protocol. Fix: one line per function: what it clears/preserves, meaning of `left`, ordering vs map transfer/disconnect.

### [S6] Beam units/conventions incomplete — Severity: Low; Category: protocol/gameplay contract; Location: 11-15
Evidence: Cone scale (`pi/256`), flicker fraction, reach/cone 0 = no light given; reach units and cone half- vs full-angle unstated (RGB is stated linear and `uint8_t` implies 0-255, but renderer intensity scaling is not); defers to external `extensions/flashlight.md`. Max cone 179.3 deg is ambiguous under either reading. Trigger: implementer chooses wrong convention. Effect: beam width 2x/half, range wrong, for all server lights. Test: cone=64 (45 deg on scale), measure rendered half-angle; reach=10, measure cutoff in blocks. Fix: add the confirmed conventions, e.g. `Reach in <unit>; Cone is <half/full> angle in pi/256 rad; RGB linear 0-255.`

### [S7] Player-255 sentinel vs `FLASHLIGHT_PLAYERS 256` undocumented — Severity: Low; Category: protocol/API contract; Location: 10, 22, 24
Evidence: `FLASHLIGHT_PLAYERS 256` implies ids `0..255`, but no sentinel is declared; implementation receive sub-ID 2 treats `p[1]==255` as the all-player default and only other ids as personal (`flashlight_ext.c:57-59`). Why/trigger: if id 255 is an assignable player, a server sending its personal beam instead changes every player's default; if 255 is reserved, that reservation (and valid personal ids `0..254`) is nowhere in the header. Effect: player 255 stuck on default beam, or all beams recoloured/resized. Test: send sub-ID 2 for player 255 with a distinct beam and compare `beam(255)` vs `beam(0)`; check the spec/max assignable player id. Fix: document the reservation and define e.g. `FLASHLIGHT_DEFAULT_PLAYER 255`, or, if 255 is ordinary, change the encoding per spec.

## Gameplay / physics / feel risks
No physics/collision/dt code here. Feel risks via contract only: beam width/range misread (S6), flicker desync/stuck dropout (S4), stale state across map/renegotiation (S5), phantom default beam (S3), player-255 sentinel ambiguity (S7). Frame-rate dependence depends on implementation sampling absolute time (as signature suggests), not verifiable here.

## Suggestions (not bugs)
- Add constants for version (callers hardcode `1`), sub-IDs (comment: Sub ID 2), payload lengths. Benefit: single source of truth; effort trivial.
- `_Static_assert(sizeof(struct flashlight_beam)==6,...)` defensively if struct ever mirrors wire layout (snippets assign fields individually, not a cast). Risk: none while `uint8_t`.
- `extern "C"` guards if C++ TU may include it; all current hits are `.c`, so not a present bug.
- Document thread affinity (main-thread only?) since receive is network dispatch, queries are render-time; prevents future race if networking moves off-thread.
- Keep beam-by-value (6 bytes, no lifetime hazard) and `unsigned int` ids (narrowing to `uint8_t` would wrap `-1` to player 255); recorded against regressing cleanups.

## Cross-file checks
One batched grep `flashlight_ext_|FLASHLIGHT_|flashlight_beam` over `src/` (93 hits); matching lines only, no other file read fully:
- `flashlight_ext.c:4-7,10-37,39,49,57,77-79`, plus verification snippets `:23-26,32,35-37,40-44,56-59,82`: id checks and `request` truncation, `reset_map`/`left` scope, negotiation reset, default fallback, receive guards/sub-IDs/255 sentinel, flicker cast. Full parsing/flicker audit belongs to that file.
- `network.c:686,736,810,831,1153,1848-1850,1927,2185,2311,2433,2614,2810,2879`: negotiation `version>=1`, reset sites, `if(len>0 && data)` dispatch, packet-table index. `data` framing not visible, hence S1 suspected.
- `hud.c:5295-5299`: sized request buffer, `network_send(FLASHLIGHT_PACKET_ID,...)`, matches line 25.
- `lighting.c:757-758,975-1034,1054,1091-1108,1245-1273`, `flashlight_glare.c:162-193`, `player.c:1770,1813-1814`, `main.c:1188-1189`, `demo.c:647`: call patterns, signed local ids to unsigned params, `now/window_time()` passed to `dark`.
- Arithmetic in same script: cone/flicker values above.

## Coverage statement
Read lines 1-30 of 30 (1420 bytes) numbered. Cross-file evidence limited to snippets above; `flashlight_ext.c`/caller bodies unread, so packet-parsing bounds, flicker computation, actual time units, reset internals beyond snippets, thread model, and conformance to external aosprotocol spec could NOT be verified.

## Verification pass 1
- Source lines re-read: 30; findings checked: 6 suspected, 0 confirmed (plus coverage table and suggestions); corrections: 7 total — (1) S1 truncated/null misparse sub-claim removed, impl guards cited; (2) S2 invalid-id truncation aliasing (256->player 0, UINT_MAX->player 255, turn-on) added, confirmed-bugs paragraph excepted `request` from range-checked functions; (3) S3 `beam()` ignoring `negotiated` added; (4) S4 negative/NaN/Inf/large-time cast stated as C UB; (5) S5 actual `left` semantics cited; (6) S6 RGB-normalization claim softened and unconfirmed reach unit removed from fix example; (7) missed S7 added (below); false positives removed/downgraded: None as whole findings (S1/S6 sub-claims narrowed, severities unchanged); missed findings added: S7 player-255 sentinel vs 256 players; coverage fixes: None to ranges (already tiled 1-30 contiguously), S7 cross-reference added to 8-10 row; remaining unverified: external aosprotocol spec (max assignable player id/255-sentinel intent, reach/cone conventions), dispatcher framing beyond the cited `network.c:2810` guard, actual `window_time()`/`now` base, and thread model.
