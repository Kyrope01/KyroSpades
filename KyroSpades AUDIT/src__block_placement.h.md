# Audit: src/block_placement.h

- **Size:** 22 lines, 987 bytes.
- **Role:** Header-only pair of `static inline` predicates used to gate block placement: `block_placement_in_range` (is a target cell within reach of the local player's physics eye?) and `block_placement_overlaps` (would a block in that cell intersect the local player's body AABB?). The header comment (lines 6-8) documents the key coordinate contract: KS map Y is inverted vs. the protocol (protocol voxel Z -> KS cell `63-Z`, continuous `64-Z`), and the stored physics eye uses `63-Z`, so `+1.0F` must be added to `eye_y` before comparing against map cells.
- **Overall risk verdict:** Low. Tiny, pure, allocation-free functions with no memory/GL/state hazards and no confirmed bugs. The Chebyshev reach and overlap constants are intentional: the sole caller documents them as ZeroSpades' build box and 3-block Chebyshev range transformed to KS coordinates (`src/player.c:256-257`). Remaining items are theoretical coordinate overflow (S5), possible other-player overlap handling elsewhere/server-side (S6), and a downgraded crouch-state ordering question (S7).

## Block-by-block coverage

| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-4 | Include guard + includes | `#ifndef BLOCK_PLACEMENT_H`, includes `<stdbool.h>` and `<math.h>` (for `bool`, `fabsf`) | OK. No `extern "C"` needed (definitions are in-header `static inline`); see Suggestions |
| 5 | Blank | Separator | OK |
| 6-8 | Coordinate-contract comment | Documents inverted-Y mapping and the `eye_y + 1` correction | Correct; caller `src/player.c:256-257` identifies both predicates as ZeroSpades' build box / Chebyshev range transformed from protocol-down to map-up coordinates |
| 9-13 | `block_placement_in_range(x,y,z, eye_x,eye_y,eye_z)` | Per-axis `fabsf(cell_center - eye) < 3.0F`, with `eye_y + 1.0F`; i.e. Chebyshev (cube) distance from eye point to block centre < 3 | Intentional Chebyshev cube, centre-based, strict `<` (ZeroSpades parity, `player.c:256-257`); S5 (overflow/precision, theoretical); NaN fail-closed (good) |
| 14 | Blank | Separator | OK |
| 15-21 | `block_placement_overlaps(x,y,z, eye_x,eye_y,eye_z, crouched)` | AABB test: half-width 0.45 in x/z around eye; vertical span `feet = eye_y - (crouched ? 0.35F : 1.25F)` to `head = eye_y + 1.45F`; strict inequalities so face-touching is not overlap | Transformed ZeroSpades build box (span 2.70 standing / 1.80 crouched; `+1` absorbed in constants); S5 (`x+1` signed overflow, theoretical), S6 (local player only, via caller), S7 (crouch-state ordering, downgraded) |
| 22 | `#endif` | Closes include guard | OK |

## Confirmed bugs

None confirmed. The former F1 (crouch key vs body state) is downgraded to S7: its proof cited `td_physics`'s separate body, while the local player's legacy physics and `cameracontroller.c` crouch-state mutation were not accounted for (see S7).

## Suspected issues / needs runtime test

### [S5] Signed overflow / precision loss for extreme cell coordinates — Severity: Low (suspected, likely unreachable); Category: memory/UB (theoretical); Location: lines 10-12, 18-20

Evidence: `(float)(x + 1)` (lines 18-20) computes `x + 1` in `int` first — undefined behaviour if `x == INT_MAX` (likewise `y`, `z`). In `block_placement_in_range`, `x + 0.5F` converts `x` to `float`, which cannot represent integers above 2^24 exactly, so centres quantise for huge coordinates. The sole caller passes map cell coordinates (`src/player.c:268-270`), which in any sane map are within a few hundred, so this is almost certainly unreachable; it only matters if a future caller feeds unvalidated network/file coordinates into these predicates as a validation step — in which case the validation itself has UB. Verification update: the main placement path bounds coordinates to map size before either predicate (`src/player.c:332-337` in `block_target_valid`, then overlaps at `player.c:354`); hud/main pick positions were not fully bounds-traced, so this remains theoretical/API-level only. Suggested fix: cheap insurance — write `(float)x + 1.0F` instead of `(float)(x + 1)` (also removes the int->float conversion of the sum), and/or document "precondition: cell coords within map bounds".

### [S6] Overlap check covers only the local player — Severity: Low (suspected); Category: gameplay; Location: line 15 (API shape), call site `src/player.c:261-265`

Evidence: the API takes a single eye position, and the sole wrapper passes only `players[local_player_id]` (additionally early-returning 0 for dead/spectator local player, `player.c:262-263` — note `player_block_in_range` at 268-270 has no such alive/team gate, presumably handled by its callers). If no other code checks teammates/enemies at placement time, a block can be placed inside another player's body, embedding or suffocating them — a griefing vector in multiplayer. This may be fully handled elsewhere (server-side, or a loop at the placement site); it cannot be judged from this header. How to test: two-client test, place a block into a stationary teammate's cell; verification grep of the placement paths (`player.c:348-404`, `hud.c:4833-4834,4862-4863`, `main.c:1349-1351`) shows only the local-player overlap check, no per-player loop; server-side handling remains unverified. Suggested fix if unhandled: iterate alive non-spectator players at the placement site, reusing this predicate per player (each with that player's actual crouch state, per S7).

### [S7] Crouch flag vs lowered eye — ordering unproven (downgraded former F1) — Severity: Low (suspected); Category: gameplay/state-machine contract; Location: line 15-16, call site `src/player.c:264-265`

Evidence: the wrapper passes `p->input.keys.crouch`, and `feet` differs by 0.9 between flag states, so a flag/eye mismatch would shift the build-box foot level by 0.9. However the original confirmation was invalid: `src/td_physics.h:86,115-117` describes `td_physics_body.crouching`, a different body from the local player's legacy `p->physics` struct (`src/player.h:168-174`: airborne/lastclimb/velocity, no `crouching` field). For the local player, legacy `player_uncrouch` (`src/player.c:2970-2998`) can refuse standing under a ceiling, but grep hits `src/cameracontroller.c:239-240` (`if(player_uncrouch(p)) p->input.keys.crouch = 0;`) and `cameracontroller.c:256` (`p->input.keys.crouch = 1;`) show `keys.crouch` is mutated by the crouch state machine, not simply the raw key — consistent with it being forced to match the body on refused uncrouch. Full branch context/ordering around those hits was not re-read in this pass, so a transient mismatch (flag flipped before eye moves, or vice versa) cannot be fully excluded. How to test: read the `cameracontroller.c` crouch block and/or instrument flag vs eye in a ceiling-limited tunnel on key release. Suggested fix only if a mismatch is shown: pass/derive actual body crouch state and document the parameter contract here.

## Gameplay / physics / feel risks

- Reach envelope is intentionally a centre-based Chebyshev cube with strict `< 3.0F` (ZeroSpades parity, `player.c:256-257`; also `chebyshev(...) < 3.0F` at `main.c:1350` for the non-local preview): corner centre distance can approach ~5.19. This is documented intent, not a bug; boundary acceptance flipping as the eye moves is inherent to any hard threshold.
- Overlap box is the transformed ZeroSpades build box: vertical span 2.70 standing / 1.80 crouched, half-width 0.45; the header comment's `+1` is absorbed in the feet/head constants (relative to corrected eye `eye_y+1`: feet -2.25/-1.35, head +0.45). Face-touching is correctly not overlap (strict inequalities, lines 18-20).
- **S7**: only if crouch flag and eye are transiently/persistently desynced would foot-level placement be wrongly refused/allowed by 0.9; current evidence suggests the state machine forces them together.
- **S6**: possible block-into-other-player griefing if not checked server-side or elsewhere; checked client placement paths only test the local player.
- NaN eye: `block_placement_in_range` fails closed and non-edit placement paths gate on it before/alongside overlaps (`player.c:337,354`; `hud.c:4833,4862`; `main.c:1349-1351`), so `block_placement_overlaps` failing open on NaN in isolation is not reachable as a placement allowance there (edit mode bypasses both by design).
- No dt/frame-rate dependence, tunneling, or interpolation concerns in this header: both predicates are pure functions of the eye position the caller passes.

## Suggestions (not bugs)

1. **Name the magic numbers** (`REACH 3.0F`, `HALF_WIDTH 0.45F`, standing/crouched heights) and tie them to the `td_physics` body dimensions in a comment, ideally deriving from shared constants so a physics height change cannot silently desync placement (benefit: prevents coordinate-transform regressions; risk/effort: trivial).
2. **Use corrected coordinates in both functions** (`eye_y + 1.0F` once, named e.g. `map_eye_y`) so the documented contract is visibly honoured everywhere (benefit: auditability; risk: none if constants adjusted as in S4; effort: minutes plus an in-game placement test).
3. **Repeat the provenance in this header**: the Chebyshev reach/build box is already documented at the caller (`player.c:256-257`, ZeroSpades); mirroring that one line here prevents future 'fix it to a sphere / add the missing +1' regressions.
4. **`(float)x + 1.0F`** instead of `(float)(x + 1)` (benefit: removes theoretical signed-overflow UB, S5; risk: none; effort: trivial).
5. **Finite-eye guard** in `block_placement_overlaps` returning `true` on non-finite input (benefit: fail-closed symmetry with `in_range` as defence-in-depth, although current non-edit placement paths already gate on `in_range`; cost: three `isfinite` checks on a non-hot path — placement attempts only, performance irrelevant).
6. **Parameter contract comments**: state preconditions (cell coords in map bounds; `crouched` = actual body state; eye = stored `63-Z` physics eye) in a short doc comment per function (benefit: prevents crouch-state caller errors (S7); effort: trivial).
7. Optional: a tiny unit test table for both predicates (boundary 3.0, face-touching, crouch on/off, NaN) — these are pure functions, ideal test targets, and would lock in S1/S2/S4 semantics once decided.
8. If this header is ever included from C++, it already works (`static inline` definitions); no `extern "C"` needed. No change recommended — noted only to pre-empt a misguided "fix".

Performance/portability: negligible cost (a few flops, called per placement attempt, not per-pixel/per-frame inner loop), no allocation, no GL/resource state, no platform-specific code; `fabsf` and `static inline` are portable C99+. Hot-path: none.

## Cross-file checks

One batched grep over `src/` (recursive) for the two function names, the header name, `crouched`, and `eye_y`:

- `src/player.c:32` — sole includer of `block_placement.h` (why: establishes single-caller status).
- `src/player.c:261-265` — overlaps wrapper: early-out for dead/spectator local player, passes `players[local_player_id].physics.eye.{x,y,z}` and `p->input.keys.crouch` (why: source of S7 and S6; confirms eye is the stored physics eye the comment describes).
- `src/player.c:268-270` — `player_block_in_range` wrapper passing the same physics eye, no alive/team gate (why: confirms reach caller and coordinate source for S5).
- `src/player.c:256-257` — comment directly above the wrappers: "ZeroSpades' build box and 3-block Chebyshev range, transformed from protocol-down coordinates to the map-up coordinates used by KS" (why: proves cube reach and build-box constants are intentional parity, removing former S1/S2/S4).
- `src/player.c:330-354,381-404` — `block_target_valid` bounds x/y/z to map size and checks `player_block_in_range` before `send_block` checks local-only `overlaps_with_player`; try/pending placement likewise local-only (why: S5 bounded on main path, S6, NaN gating).
- `src/hud.c:4833-4834,4862-4863` and `src/main.c:1349-1351` — drag/preview paths require `player_block_in_range(...) && !overlaps_with_player(...)` (main also `chebyshev(...) < 3.0F` for non-local) (why: NaN fail-open in overlaps alone is gated; Chebyshev intent corroborated).
- `src/cameracontroller.c:239-240,256` — grep hits mutating `p->input.keys.crouch` around `player_uncrouch(p)`; `src/player.c:2970-2998` legacy `player_uncrouch` can refuse standing; `src/player.h:168-174` local `p->physics` is the legacy struct, not `td_physics_body` (`src/td_physics.h:86,115-117` is a separate body) (why: former F1 proof invalid, downgraded to S7).
- `src/hud.c:1235` — unrelated comment match for `crouched`; ignored.
- No other callers of either predicate exist in `src/`; `eye_y` as an identifier appears nowhere else.

Arithmetic verified in the same script: cube-corner centre distance ~5.19 at per-axis 2.99; on-axis near-face reach ~2.5 / far-face ~3.5; vertical spans 2.70 standing / 1.80 crouched; feet-offset delta 0.9; float exact-integer limit 2^24.

## Coverage statement

Read: lines 1-22 (entire file, 987 bytes) with line numbers; every line audited. Cross-file: only the grep snippets listed above; no other file was read in full. Not verified: full branch context/ordering of the `cameracontroller.c` crouch state machine (hence S7 remains suspected), server-side reach/other-player validation (hence S6), hud/main pick-position bounds (hence S5 theoretical), and runtime behaviour (no build/run performed). No confirmed bugs remain after verification pass 1.

## Verification pass 1
- Source lines re-read: 22; findings checked: 7 (F1, S1-S6) plus 8 suggestions; corrections: 9 — (1) overall verdict to no confirmed bugs/intentional ZeroSpades semantics, (2) coverage-table verdict cells/IDs, (3) F1 downgraded to S7 with corrected evidence, (4) S1 removed (Chebyshev documented at player.c:256-257, main.c:1350), (5) S2 removed (centre/strict is the transformed reference rule), (6) S3 removed as unreachable (non-edit paths gate on fail-closed in_range), (7) S4 removed (build-box constants are the documented transform; +1 absorbed, spans 2.70/1.80), (8) S5/S6 evidence updated with bounded/local-only placement paths, (9) gameplay/suggestions/cross-file/coverage sections updated to match; false positives removed/downgraded: F1 (downgraded to S7), S1, S2, S3, S4 (removed); missed findings added: none; coverage fixes: none to ranges (table already tiled 1-22 contiguously), only verdict/ID cells corrected; remaining unverified: full cameracontroller.c crouch branch ordering, server-side other-player/reach checks, hud/main pick bounds, runtime behaviour.
