# Audit: src/td_physics.h
- Lines/bytes: 133 lines, 5306 bytes. Header-only contract for the server-side player/zombie physics ported from XRspades/pyspades/voxlap: exact tuning constants, input/body/result structs, and declarations for voxel probing, crouching, single-step and fixed-step advancement. No executable code, allocation, or GL state in this file.
- Overall risk verdict: **Low direct risk, Low-Medium integration risk.** The declarations are simple and self-contained, but the server-side `move_scale` path and fixed-step `td_physics_advance` are unreachable in current callers (F1/F2; the store handler says Light feet is client-applied, contradicting this header's implication), `clip_box` has provable UB on non-finite/huge-z input with no documented precondition (F4), and several other preconditions/return meanings are undocumented (S1). Verified in pass 1: `TD_TICK == 1/60`, so there is no step-size mismatch (S2 resolved).

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-18 | License | GPL-3.0-or-later notice | OK |
| 19-36 | Design comment | Provenance; z-down coordinates; head/feet/footprint; column-bitmask map; exact-constants warning | OK; context for F3, S4 |
| 37-45 | Include guard; fall constants | `TD_P_FALL_SLOW 0.24f`, damage velocity `0.58f`, scalar `4096.0f` | OK; strict `>` in impl, undocumented here (S1) |
| 46-61 | Wade/jump/velocity/probe constants | `TD_P_WADE_Z 61.0f`, jump `-0.36f`, velocity scale `32.0f`, half-width `0.45f`, probe step `0.9f` | F3 (`PROBE_STEP` dead) |
| 62-75 | `td_physics_input` | Direction/jump/crouch/sneak/sprint ints, `secondary_fire`, `holding_gun`, `move_scale`; orphaned `move_scale` comment at 63-65 | F1 |
| 76-79 | `td_physics_vec3` | Plain float triple | OK |
| 80-96 | `td_physics_body` | `pos`/`vel`/`ori`, crouching/airborne/wade ints, `since_climb`, `eye` | S3 narrowed (no initializer; known spawns init manually) |
| 97-103 | `td_physics_step_result` | `fall_damage`, `landed`, `climbed` ints | OK; ranges undocumented (S1) |
| 104-108 | `TD_P_FIXED_STEP` | `1.0f/60.0f`; leftover-carry rationale, per-step friction | S2 resolved (`TD_TICK=1/60`) |
| 109-113 | `td_physics_clip_box` decl | Solid-voxel probe; off-side/z boundary rules, truncation | F4 (promoted from S4) |
| 114-118 | Crouch decls | `td_physics_set_crouch`, `td_physics_try_uncrouch`; ceiling may refuse standing | S1 (return meaning) |
| 119-122 | `td_physics_step` decl | One step of `dt` seconds | S1, S2 |
| 123-128 | `td_physics_advance` decl | Fixed slices over `seconds`, caller-kept `carry` | F2; S2 resolved |
| 129-133 | `td_physics_input_clear` decl; `#endif` | Zero input, scale one; closes guard | F1 context |

## Confirmed bugs
### [F1] Server-side `move_scale` / Light feet can never take effect — Severity: Low (downgraded from Medium in pass 1); Category: feature silently not working / contradictory ownership
- Location: lines 63-74 (also 130-131).
- Evidence: `/* The pace this body is stepped at... One for everybody unless the store has sold Light feet. */` … `float move_scale;`
- Why wrong: Grep found the implementation multiplies by it (`td_physics.c:270: f *= in->move_scale;`) and `input_clear` sets `1.0f` (`td_physics.c:344`), but the only two `td_physics_step` call sites force it back immediately before stepping: `td_server.c:9782: z->input.move_scale = 1.0F;` then step at 9783, and `td_server.c:9799: td_player.input.move_scale = 1.0F;` then step at 9800. `td_physics_advance` has no callers, so there is no other stepping path; no other assignment to `move_scale` exists in `src/`. The store items do exist (`td_server.c:402-403`: "Light feet I/II", `TD_STORE_SPEED`, arg 10 each), but both purchase handlers deliberately do nothing server-side: `td_server.c:4387-4390` and `4462-4465` — "the feet are the client's own to move; the card's rung is the whole of the server's word here", `return 1;`
- Trigger/specific case: A player who bought Light feet I/II: the client may move faster (client application of the rung was not verified here), but the server shadow body stepped at 9800 always runs at scale 1.
- In-game/runtime effect: Corrected from the original "perk does nothing" — that is unproven given the client-side design comment. Proven effect: this header's advertised server mechanism is dead and contradicts the store handler's ownership model, so the server body (used e.g. for fall damage at `td_server.c:9802-9803`) cannot track a sped-up client as the header implies. Zombie scale 1 at 9782 is presumably intended.
- Suggested fix: Pick one owner and say so in both places: either set the player's scale from perk state before 9800 (zombies explicitly 1) with a scale-2-vs-1 displacement test, or delete/ignore `move_scale` for the player and rewrite lines 63-64 to state Light feet is client-applied and the server body is intentionally unscaled.

### [F2] `td_physics_advance` has no finite/bounded-time contract; Inf hangs, NaN permanently poisons `carry` — Severity: Low; Category: edge case / hang (latent, currently uncalled)
- Location: lines 124-128.
- Evidence: `td_physics_step_result td_physics_advance(td_physics_body* b, const td_physics_input* in, float seconds, float* carry);` with only "`carry` is the leftover, kept by the caller".
- Why wrong: Implementation lines surfaced by grep: `td_physics.c:323: float left = seconds + *carry;`, `327: while(left >= TD_P_FIXED_STEP)`, `333: left -= TD_P_FIXED_STEP;`, `335: *carry = left;` — no null/finite/clamp guard anywhere in the impl grep. `seconds=+Inf` (or huge finite) loops forever/near-forever since `Inf - 1/60 == Inf`; `seconds=NaN` makes `left` NaN, loop skipped, `*carry=NaN`, and every later call stays NaN so the body never steps again; large negative `seconds` leaves a large negative carry that freezes the body until repaid. Header documents none of: non-null `b`/`in`/`carry`, finite non-negative `seconds`, initial `carry` value, or result aggregation — impl takes `max` fall_damage and ORs landed/climbed over slices (`td_physics.c:329-332`), so two damaging landings in one advance would undercount if a caller applied the result once. Likewise `td_physics_step`'s `dt` has no finite contract (impl guard `dt <= 0.0f` at `td_physics.c:242` does not catch NaN), though the only caller passes a constant.
- Trigger/specific case: First future caller passing a lag-spike/hitch `dt`, a clock glitch, or an uninitialized `carry`. Currently mitigated only by having zero callers.
- In-game/runtime effect: Server-thread hang (Inf/huge) or a permanently frozen body (NaN carry).
- Suggested fix: Document preconditions and enforce in impl: `if(!b||!in||!carry||!isfinite(seconds)||seconds<0) return zero-result;` clamp `seconds` to a max (e.g. 0.25s), sanitize `*carry` to `[0, TD_P_FIXED_STEP)`, and document/test whether fall_damage aggregation is max or sum.

### [F3] `TD_P_PROBE_STEP` is dead and probe sites bypass the named constants — Severity: Low; Category: misleading constant / drift
- Location: lines 59-61.
- Evidence: `#define TD_P_HALF_WIDTH 0.45f` / `#define TD_P_PROBE_STEP 0.9f` under "Half the footprint, and the spacing of the body probes."
- Why wrong: Grep across `src/` found **zero** uses of `TD_P_PROBE_STEP` outside this header, and the probe call sites use literals instead, e.g. `td_physics.c:142: !td_physics_clip_box(nx + f, b->pos.y - 0.45f, nz + z)`. In a file whose header (lines 34-36) warns the numbers must match other builds exactly, a named-but-unused constant invites a maintainer to "tune" it (or `TD_P_HALF_WIDTH`) and silently change nothing, or change only some probes.
- Trigger/specific case: Anyone editing lines 60-61 expecting physics to follow.
- In-game/runtime effect: None today; future desync from the reference physics if partially applied.
- Suggested fix: Either use the macros at every probe site (preferred) or delete `TD_P_PROBE_STEP` and comment that 0.45/0.9 are intentionally literal transcription values.

### [F4] (promoted from S4) `clip_box` float domain unspecified; NaN/huge-z hits UB in truncation — Severity: Low (downgraded from Medium: latent reachability); Category: untrusted input / UB
- Location: lines 110-113.
- Evidence: "Off the sides -> yes… z < 0 -> no; z in [63,64) -> whatever voxel 62 holds; z >= 64 -> yes. Truncates, as the original does." No finite/range precondition. Impl (`td_physics.c:36-51`): side check `x < 0 || x >= TD_H_W || y < 0 || y >= TD_H_H` returns 1; `z < 0` returns 0; then `sz = (int)z;` at line 42 *before* the `sz >= 64` check at 47, and `h_solid_at((int)x, (int)y, sz)` at 51. No `isfinite`/`isnan` guard in the file.
- Why wrong: Proven for the function as declared: `clip_box(0,0,NaN)`, `clip_box(0,0,+Inf)` and `clip_box(0,0,1e30f)` cast an unrepresentable float to `int` at line 42 (UB); `clip_box(NaN,0,0)` / `clip_box(0,NaN,0)` slip past every comparison (all false for NaN) to the casts at line 51 (UB, typically INT_MIN on x86, potentially indexing map columns out of bounds). Corrected from S4: huge *finite x/y* (e.g. `1e30f`) is safe — the side check returns 1 first. The z∈[63,64)→voxel-62 rule is documented as intentional, so not itself flagged.
- Trigger/specific case: Any present/future caller probing with a non-finite body position (internal probes are `pos ± 0.45` etc.). Reachability today is unverified: `td_server.c:9786-9787,9805` finite-checks `pos` only *after* stepping/probing, and validation of network-set position before probing was not read — hence Low, not Medium.
- In-game/runtime effect: UB in the server process if a NaN/Inf position ever reaches a probe; otherwise none.
- Suggested fix: Document "finite coordinates" and/or guard `if(!isfinite(x)||!isfinite(y)||!isfinite(z)) return 1;` plus range-check z before casting (e.g. `if(z >= 64.0f) return 1;` before line 42). Test with UBSan/ASan: NaN, ±Inf, ±1e30, -0.5 on each axis.

## Suspected issues / needs runtime test
### [S1] Return values and flag/range semantics undocumented in header (impl semantics verified in pass 1) — Severity: Low; Category: API contract (suspected)
- Location: lines 98-103, 113, 117-122.
- Evidence: `int td_physics_set_crouch(td_physics_body* b, int want);` — comment says standing "may be refused" but not what the return means. Same gap for `try_uncrouch`/`clip_box`, fall-threshold inclusivity, `fall_damage` range, contradictory inputs (mf+mb, sprint+sneak+crouch precedence), and non-0/1 flag ints.
- Verified impl semantics (so the feared inversion does not occur): `set_crouch` returns 1 if already in the wanted state or on success, 0 only when a ceiling refuses standing (`td_physics.c:102-116`); caller `td_server.c:11082-11083` (`if(set_crouch(...)) input.crouch = wanted;`) matches that. `try_uncrouch` returns 1 on success (including the airborne branch at `td_physics.c:87-90`, which does not move `pos`) and 0 on refusal (79-99). Fall thresholds are strict: `fell_at > TD_P_FALL_SLOW` (307) and `> TD_P_FALL_DAMAGE_VELOCITY` (311), damage `(int)(over*over*4096.0f)` truncating (312-313), no saturation (bounded in practice by terminal velocity, not by contract).
- Trigger/test: None needed for the above; remaining risk is only a future caller misreading the header. Contradictory-input precedence still only in impl.
- Effect if wrong: Documentation-only today; no inverted/stuck crouch echo found.
- Suggested fix: One line per function in the header: "returns 1 iff …", plus threshold inclusivity and the damage formula/range.

### [S2] [Downgraded/resolved in pass 1] Fixed-step path bypassed, but step size matches — Severity: Low (was Medium); Category: dead code
- Location: lines 105-108, 120-128.
- Evidence: "One fixed slice, the constant everyone steps at. Leftovers…never run as a short step: friction is per-step and does not compose." Only step calls are `td_server.c:9783/9800: td_physics_step(..., (float)TD_TICK)` and `td_physics_advance` has no callers.
- Resolution: The original Medium frame-rate/tunneling risk rested on `TD_TICK` possibly differing from 1/60. It does not: `td_server.c:139: #define TD_TICK (1.0 / 60.0)`, whose float cast is the same value as `TD_P_FIXED_STEP (1.0f/60.0f)`. So per-step friction/gravity/thresholds run at the reference rate and dt cannot spike at these call sites. Remaining, much smaller: `advance`/carry is dead code (see F2), and whether the tick loop coalesces/drops ticks under lag (no carry anywhere) was not verified.
- Test: Only if tick coalescing matters: stall the server loop >1 tick and check whether bodies step once or catch up.
- Suggested fix: Either route callers through `advance` with a per-body carry, or delete `advance` and rewrite lines 105-107 to state the real fixed tick is `TD_TICK` in td_server.c.

### [S3] No body initializer (narrowed in pass 1: known spawns init manually) — Severity: Low; Category: uninitialized state (suspected)
- Location: lines 81-96, 130-131.
- Evidence: `ori; /* unit facing; ori.z >= 0.5 disables climbing */`, `eye` "NOT the position", `since_climb`; only `td_physics_input_clear` exists, no `td_physics_body_clear/init`.
- Why suspected, narrowed: The original zeroed-body spawn glitch is disproved for the player: `td_server.c:2206-2214` memsets the body, then sets `pos`, `eye = pos`, `ori = (1,0,0)`, `since_climb = 1e9f`. Zombie spawn sets `pos`/`eye`/`ori = (-1,0,0)`/`since_climb = 1e9f` at `td_server.c:2440-2447`; whether the zombie slot's `vel`/`airborne`/`wade`/`crouching` were zeroed before that was not read. Remaining risk is duplication/future callers: a body that skipped this ritual would have non-unit `ori`, stale `eye`, and NaN `ori.z` would make `ori.z >= 0.5` false, silently enabling climbing; no header invariant states finite unit `ori`.
- Test: Grep zombie slot allocation for zeroing; assert at first step that `eye` is near `pos` and `ori` is finite/unit.
- Suggested fix: Add `td_physics_body_init(b,pos,ori)` setting vel/state/`since_climb`/`eye`, use it at both spawns, document that `ori` must be finite unit length.

## Gameplay / physics / feel risks
Cross-references only: dead server-side speed scale vs client-applied Light feet (F1), dead advance/carry with matching 1/60 step (S2 resolved), header-only crouch-return ambiguity (S1, impl/caller verified consistent), duplicated manual body init (S3). Coordinate/sign conventions themselves are consistently documented (z down, jump negative at line 54, wade `pos.z > 61.0` confirmed at `td_physics.c:222`, velocity scale multiplied at `td_physics.c:121,208`), and no sign error was found in this header.

## Suggestions (not bugs)
1. Parenthesize all macro values (e.g. `#define TD_P_FALL_SLOW (0.24f)`) for consistency with `TD_P_JUMP_VELOCITY`/`TD_P_FIXED_STEP`; zero risk, prevents future expression-context surprises. Add `_Static_assert`s pinning the exact constants the comment says must not drift.
2. Add `extern "C"` guards: only C includers exist today (`td_physics.c:25`, `td_server.c:100`), but a C++ test/tool including this header would fail to link. Low effort.
3. Attach the orphaned `move_scale` comment (63-65) to the field, state who owns Light feet (server vs client, F1) and its valid range (finite, ≥0, sane cap) — a negative/NaN scale currently has no documented meaning.
4. Consider `_Bool`/`uint8_t` for the ten input flags and three body/result flags (input is 44 bytes, body 64, result 12 as-is): smaller, self-documenting 0/1. Risk: any code relying on int-typed fields or struct layout; do only with a full rebuild and no wire-format use (none found).

## Cross-file checks
Batched greps over `/mnt/data/game_src_audit/src`, hit lines plus targeted impl/caller slices only, no whole other files read:
- Includers: `td_physics.c:25`, `td_server.c:100` — both C (extern-"C" assessment).
- `td_physics_step`: definition `td_physics.c:234`; only callers `td_server.c:9783,9800` with `(float)TD_TICK`, and `TD_TICK` is `(1.0/60.0)` at `td_server.c:139` (S2 resolved). `td_physics_advance`: definition `td_physics.c:319` only, zero callers (F1, F2, S2).
- `move_scale`: `td_physics.c:270` (multiply), `344` (clear sets 1); `td_server.c:9782,9799` force `1.0F` before stepping; no other assignments. Store: items `td_server.c:402-403`, handlers `4387-4390`/`4462-4465` return 1 with client-owns-feet comment (F1).
- `TD_P_PROBE_STEP`: 0 hits outside header; `TD_P_HALF_WIDTH` used only `td_physics.c:80-81`; other probe sites use literal `0.45f`/`0.9f` (F3).
- `td_physics_advance` impl `td_physics.c:319-337`: `left = seconds + *carry`, `while(left >= TD_P_FIXED_STEP)`, max/OR aggregation, `*carry = left`; no null/finite guards (F2). `td_physics_step` dt guard `td_physics.c:242` is `dt <= 0.0f` (NaN passes).
- `clip_box` impl `td_physics.c:36-51`: side/z<0 checks, `(int)z` at 42 before `sz>=64` at 47, `(int)x/(int)y` at 51, no finite guard (F4). `TD_P_WADE_Z` use `td_physics.c:222` (`pos.z >`); `TD_P_VELOCITY_TO_BLOCKS` uses `td_physics.c:121,208` (multiplied — direction correct).
- Crouch impl `td_physics.c:79-116` return semantics and fall impl `td_physics.c:307-313` strict thresholds/formula (S1); `set_crouch` caller `td_server.c:11082-11083`.
- Body init: player `td_server.c:2206-2214`, zombie `2440-2447` (S3); bodies embedded `td_server.c:515,523`; `input_clear` callers `td_server.c:2199,2215,3047,3126,3668`; post-step finite checks `td_server.c:9786-9787,9805` (F4).
- Arithmetic: struct sizes input 44 / body 64 / result 12 bytes assuming 4-byte int/float.

## Coverage statement
Read every line 1-133 (5306 bytes) from numbered output; block table tiles 1-EOF with no gaps. Verified in pass 1 beyond the header: `TD_TICK` value, Light feet items/handlers, crouch/fall/clip_box/advance impl slices, and player/zombie spawn init. Still not verified: client-side application of the Light feet rung, zombie slot zeroing before `td_server.c:2440`, validation of network-set position/orientation before probing, tick-loop coalescing under lag, and impl bodies beyond the slices cited.

## Verification pass 1
- Source lines re-read: 133; findings checked: 7 (F1-F3, S1-S4); corrections: 7 — (1) F1 effect/severity corrected: Light feet items exist and handlers say client-applied, so proven defect is dead/contradictory server `move_scale`, not "perk does nothing"; (2) S2 resolved by `TD_TICK=(1.0/60.0)` at td_server.c:139, tunneling/friction-mismatch claim removed; (3) S3 narrowed: player spawn init proven (td_server.c:2206-2214), zombie fields set (2440-2447); (4) S1 impl semantics verified (crouch returns, strict fall thresholds, damage formula, caller consistent); (5) S4 promoted to F4 with huge-finite-x/y claim corrected (safe; NaN x/y and NaN/Inf/huge z are the UB casts); (6) F2 gained advance aggregation (max fall_damage/OR flags) and step-dt NaN note; (7) header verdict, coverage rows, gameplay, suggestion 3, cross-file checks and coverage statement made consistent.
- False positives removed/downgraded: 1 — S2 as a Medium frame-rate/tunneling risk (removed; retained only as Low dead-advance note). Partial overstatements in F1/S3 corrected in place, core findings retained.
- Missed findings added: none (F4 is a promotion of S4, not new; advance aggregation folded into F2).
- Promoted: 1 (S4 -> F4). Downgraded: 3 (F1 Medium->Low, S2 Medium->Low/resolved, S4/F4 Medium->Low latent reachability).
- Coverage fixes: none needed for tiling (1-133 contiguous); row verdicts updated for S1/S2/S3/F4.
- Remaining unverified: client application of Light feet rung; zombie slot zeroing before td_server.c:2440; network position/orientation validation before probing (F4 reachability); tick-loop coalescing under lag; impl bodies beyond cited slices.
