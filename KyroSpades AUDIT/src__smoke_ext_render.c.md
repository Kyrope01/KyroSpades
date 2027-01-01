# Audit: src/smoke_ext_render.c
- Lines/bytes: 225 lines, 9021 bytes.
- Role: Client-side renderer for the smoke protocol extension. It ages stored smokes via `smoke_ext_update`, converts each active smoke into rate-limited smoke particles (opacity/fade paid as emission rate, wire `x, 64-z, y` mapped to client axes), and redraws server path trails as sliding cube "crumb" knots spaced 2 blocks apart under a global 1280-knot budget, with per-connection state keyed on `smoke_ext_generation()`.
- Overall risk verdict: Low–Medium. No memory unsafety is reachable (`id` is `uint8_t` into 256-entry arrays; the parser bounds `point_count <= 255`; the sole caller passes a fixed `dt`), but there are two plainly confirmed visual bugs (short paths vanish for part of each cycle, F1; stale trail crumbs survive a reconnect with no new paths, F4), two Low trail-allocation/continuity defects (F2, F3), and unclamped server-sent smoke magnitudes/coordinates (S4).

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1–15 | Header comment, includes | Documents axis mapping (client `x, 64-z, y`) and opacity-as-rate design; includes math/string, common/particle/smoke_ext headers | OK; mapping applied consistently at 90–99, 113–115, 193–197 |
| 16–37 | File state | `smoke_accum[SMOKE_MAX]`, `seen_generation`, trail constants (`TRAIL_FLOW 1.0`, `TRAIL_CRUMB_MAX 1280`), `trail_clock`, `struct path_marks` fingerprint, `path_seen[SMOKE_MAX]` | S6 (clock precision); fingerprint weakness masked, see Suggestions |
| 38–54 | `path_marks_read` | Zeroes fingerprint; if path live, records count, colour, first/second/last points, coordinate sum | OK; parser bounds `point_count <= 255` (`smoke_ext.c:162–163`) |
| 55–61 | `path_marks_differ` | Field-wise fingerprint comparison | OK as far as it goes; interior-point changes preserving sum/first/second/last are invisible to it (masked by per-frame redraw) |
| 62–67 | `path_knot` | Emits one crumb cube raised by `size/2` so its bottom rides the ground face | OK; S5 for horizontal centring |
| 68–153 | `path_marks_draw` | Clears all crumbs, walks every path at 2-block spacing with clock-phased slide, per-id girth/drum variation, start/end anchors, global budget | F1, F2, F3, S5 |
| 154–163 | `fade_weight` | 1.0 until fade window, then linear `seconds_left/fade_seconds`, 0 at expiry | OK; parser inputs are integer tenths, finite |
| 164–175 | `smoke_ext_render` prologue | Ages smokes, resets accumulators/fingerprints/clock on generation change, early-returns if not negotiated | F4 (crumbs not cleared on generation change / not-negotiated) |
| 176–199 | Smoke emission loop | Per smoke: radius clamp-min/column shrink, rate `4+0.25r` capped 16, scaled by fade×opacity, fractional accumulator → whole puffs, ground hug offset, `particle_create_smoke` | S4 (radius/style/coordinate magnitude) |
| 200–225 | Path change detection + redraw gate | Builds `now[]` fingerprints, compares with `path_seen`, redraws if any live (always, since `TRAIL_FLOW>0`) or if changed-to-empty, advances `trail_clock` | F4, S6; `changed` effectively dead when any path live (Suggestions) |

## Confirmed bugs
### [F1] Paths shorter than the 2-block spacing disappear for part of every slide cycle — Severity: Medium; Category: logic / feature silently not working
- Location: lines 95–110, 112–132, 135–150.
- Evidence: `const float slide = fmodf(trail_clock * TRAIL_FLOW * drum, 1.0f) * spacing;` … `float next_s = slide;` … anchors gated on `if(drew_any && budget > 0)`.
- Why wrong: The first walking knot is placed at arc-length `slide ∈ [0,2)`. For a path of total length `L < 2`, whenever `slide > L` the `while(next_s <= walked + len …)` loop never fires, `drew_any` stays false, and both end anchors — the very things meant to guarantee "both ends anchored" (comment lines 68–70) — are suppressed by the `drew_any` gate. The single-point case is special-cased (89–94) but the short-segment case is not. A zero-length path (duplicate waypoints) is invisible except at the exact `slide == 0` instant.
- Trigger/specific case: Any 2-point path of length 1.0: knots exist only while `slide ≤ 1.0`, i.e. roughly half of each ~1 s drum period; length 0.2 ⇒ missing ~90% of the time. Verified by arithmetic on the code path; no external state needed.
- In-game/runtime effect: Short horde-path stubs (e.g. a final approach segment, a door-to-core hop) blink in and out rhythmically instead of standing as marks, exactly contrary to the stated design.
- Suggested fix: Draw start/end anchors unconditionally (subject to budget and the >0.5² distance test against the nearest walking knot, treating "no walking knot" as infinite distance), or clamp the phase per path: `slide = fminf(slide, total_length)` after a pre-pass. Minimal patch: change both anchor gates to `if(budget > 0)` and initialise `fx…/lx…` so the distance test passes when `!drew_any` (e.g. set `fx = x0 + 1.0f` sentinel, or test `!drew_any || dist2 > 0.25f`).

### [F2] Global knot budget lets early/long paths silently starve all later paths — Severity: Low; Category: logic / resource cap fairness
- Location: lines 80–85, 112, 118.
- Evidence: `int budget = TRAIL_CRUMB_MAX;` shared across the whole `for(i … smoke_ext_path_count() && budget > 0)` loop; knots are consumed in path order with no per-path reservation.
- Why wrong: A global cap is intended (line 26), but allocation is purely first-come in path-index order with no per-path reservation. Once cumulative walked length exhausts the budget, every subsequent path draws nothing at all — not even its single anchored start knot — and a path truncated mid-walk gets no end anchor (budget check, lines 144–149). Starved paths also never get recorded into `path_seen` (loop exits at line 81); that fingerprint gap is currently moot because redraw is unconditional while any path is live (line 219), latent only if `TRAIL_FLOW` were set to 0.
- Trigger/specific case: Paths whose cumulative length before a given path reaches ~2560 blocks (several map-crossing or zigzag routes; a single such path also suffices given int16 waypoint coordinates): later paths permanently invisible while the earlier ones are up.
- In-game/runtime effect: Whole approach routes missing from the trail display depending on server path ordering/length; players see a partial wave picture with no indication of truncation.
- Suggested fix: Two-pass allocation — first reserve 1–2 anchor knots per live path, then distribute the remainder proportionally (or cap knots per path at `TRAIL_CRUMB_MAX / live_paths`), or increase spacing adaptively when total length exceeds budget. At minimum record fingerprints for all paths before the budget-limited walk so change detection stays honest.

### [F3] Start anchor knot pops in as the slide crosses the 0.5-block threshold — Severity: Low; Category: gameplay feel / animation continuity
- Location: lines 105–110, 135–141 (contrast far-end anchor, lines 144–150).
- Evidence: Start anchor drawn only `if(ex*ex + ey*ey + ez*ez > 0.25f)` from the first walking knot, whose distance from the start is `slide`.
- Why wrong: As `slide` grows past 0.5 the start anchor suddenly appears at the endpoint, 0.5+ blocks behind the first walking knot — a new cube (size ~0.36–0.44, so centres 0.5 apart) popping in once per drum period. The other transitions are continuous replacements, not pops: at slide wrap the start anchor vanishes only as a walking knot arrives near the start, and the far-end anchor appears/disappears as the last walking knot crosses the end / its residual crosses 0.5. So this is a start-end-only discontinuity, narrower than a both-ends claim.
- Trigger/specific case: Every path longer than ~2 blocks, once per drum period (~0.88–1.15 s), at `slide = 0.5`.
- In-game/runtime effect: Subtle rhythmic pop-in at the start of every trail; most noticeable on short, static-looking trails.
- Suggested fix: Draw the start anchor whenever `drew_any` and scale its `size` by `clamp(dist/0.5, 0, 1)` so it grows in as the first knot leaves (scaling alone under the current `>0.25f` gate would do nothing, since dist is already >0.5 there), or drop the anchor and pin phase instead.

### [F4] Stale path crumbs survive a reconnect/generation change when the new connection has no paths — Severity: Medium; Category: state lifecycle
- Location: lines 167–174, 204–224; clearing only happens inside `path_marks_draw` (line 77).
- Evidence: On generation change, `memset(path_seen, 0, …)` and, if not negotiated, immediate `return` — `particle_clear_crumbs()` is never called. If the new connection is negotiated but has no paths, `now[]` and the just-zeroed `path_seen[]` compare equal, so `changed == false`, `any_live == false`, and the `else if(changed)` clear at 222–224 never runs. Cross-file: `smoke_ext_reset_connection` (`smoke_ext.c:71–87`) bumps the generation, clears stored paths and sets `negotiated=false`, and `smoke_ext_set_negotiated` (90–93) resets before enabling; `particle_clear_crumbs` has no caller anywhere in `src/` except line 77, and crumbs are explicitly non-fading — "no rise, no drift, no fade; the trail's own redraw is what takes them" (`particle.c:711–713`).
- Why wrong: The generation mechanism exists precisely to drop per-connection state (comment lines 16–18), but the already-emitted crumb particles are the one piece of trail state it does not drop, and the change detector is blinded by zeroing `path_seen` before comparing.
- Trigger/specific case: Join server A with visible trails, then reconnect/re-handshake to a server (or state) that is not negotiated or sends no paths: A's knots stand in the new world indefinitely, until some live path finally triggers `path_marks_draw`.
- In-game/runtime effect: Misleading leftover route marks from a previous server/session presented as current information.
- Suggested fix: Call `particle_clear_crumbs()` in the generation-change block (lines 167–172); that also covers the not-negotiated return, since negotiation changes bump the generation.

## Suspected issues / needs runtime test
### [S4] Server-sent smoke magnitude/style/coordinates barely sanitised — Severity: Low (suspected); Category: untrusted input / visual DoS
- Location: lines 180–197; parser `smoke_ext.c:128–139`.
- Evidence: The parser assigns `s.style = body[1]`, `s.x/y/z = read_f32le(...)`, `s.radius = body[14]` with no validation shown. Here `radius` is clamped only from below (`< 0.5f → 0.5f`), so radius 255 passes to `particle_create_smoke`, which itself only lower-clamps (`particle.c:766–779`: `radius < 0.1F`, puff size `radius*(0.4–0.8)`, ball offset up to `radius`); for `SMOKE_STYLE_GROUND` the centre is sunk by `radius * 0.4f` ≈ 102 blocks. Unknown styles (>4) and BLAST/SPRAY fall through to plain-cloud behaviour (only COLUMN/GROUND alter rendering, lines 182/194) and the `hiss` flag is unused in this file. Wire floats can also be NaN/Inf, passed through as `s->x, 64 - s->z, s->y`.
- Why suspected, not confirmed: Radius 255 is representable in the protocol (`uint8_t`, `smoke_ext.h:53`) and no design maximum is stated, a style fallback to cloud is benign, blast/spray character may come from server-chosen parameters, and the downstream effect of a NaN-position particle was not verified. No memory unsafety is shown (rate/puff count stay bounded).
- Test: Send radius 255 / style 200 / NaN or far-away coordinates from a test server; observe puff size, ground sink, frame cost, and whether NaN puffs corrupt the particle batch.
- Suggested fix: Clamp render radius to a design max (e.g. 12) after the column shrink, reject or clamp non-finite coordinates (`isfinite`) in parser or renderer, and explicitly map/ignore unknown styles.

### [S5] Path knots may sit on cell corners rather than cell centres — Severity: Low (suspected); Category: coordinate convention
- Location: lines 90–91, 97–99, 113–115.
- Evidence: Integer waypoint coordinates are used verbatim as client `x` and `z` (`(float)p->x[0]`, `(float)p->y[0]`), while the vertical axis gets deliberate treatment (`64 - z`, plus `size/2` lift in `path_knot`). If wire waypoints name cells (as turret `x,y` "the pillar's own column" in smoke_ext.h:80 suggests for that sub), knots of size ~0.4 centred on the corner straddle four cells and the whole trail is offset half a block diagonally from the cells it marks.
- Why suspected: Integer turret coordinates elsewhere are cell coords centred with `+0.5f` (`smoke_ext_turrets.c:64–66`), which strengthens the cell reading, but the path-sending side was not read and the server might already send corner/centre-ish path coordinates deliberately.
- Test: Compare a trail over a known 1-wide bridge/doorway against the core/turret markers; check for a consistent 0.5/0.5 offset.
- Suggested fix: If cells, add `+0.5f` to client x and z at the three conversion sites (or once per waypoint load).

### [S6] `trail_clock` float precision degrades slide smoothness in long sessions — Severity: Low (suspected); Category: numerical / feel
- Location: lines 27, 96, 221.
- Evidence: Unbounded `float trail_clock` accumulated by `dt`; slide derived via `fmodf(trail_clock * TRAIL_FLOW * drum, 1.0f)`.
- Cases: Float ULP at 65536 s (~18.2 h) is 0.0078 s — half a 60 fps frame — so slide advances unevenly; at 262144 s (~3 days) ULP is 0.031 s, knots visibly step every other frame. Generation resets (reconnect) zero it, so this needs a very long single connection.
- Test: Set `trail_clock` near 2^17 in a debugger/harness and watch knot motion.
- Suggested fix: Make `trail_clock` a `double` (phase via `fmod` in double, cast the slide to float). Wrapping the float clock at e.g. 1024 s would instead phase-jump every path, since per-id `drum` makes `1024*drum` a non-integer number of cycles.

## Gameplay / physics / feel risks
- F1 (short trails blinking out), F3 (start-anchor pop-in), and F4 (stale trails after reconnect) are the main feel defects; they fight the file's stated "stands as long as it stands / wrap the eye cannot catch" intent.
- F2 means the trail picture can silently omit entire routes — a readability/fairness issue in a horde-defence read-the-wave context, not just cosmetics.
- Knot interpolation is straight-line in 3D between waypoints (lines 116–120): on stepped terrain the line cuts through rises and floats over drops, since only waypoint heights are known. Probably acceptable, but worth a visual pass on stairs/ramps (related to S5).
- Emission is frame-step quantised by design (whole puffs, lines 188–191); at low physics rates a faint smoke (opacity-scaled rate ≪1/step) puffs in sparse singletons rather than a thin continuous wisp — inherent to the no-alpha tesselator tradeoff documented at lines 4–6.
- No distance/visibility culling in this file: off-screen smokes still emit and all trails redraw every step (see Suggestions). No dt-dependence in spacing/slide other than S2/S6; slide speed is correctly time-based via `trail_clock`.

## Suggestions (not bugs)
- Remove or repurpose the dead change-detection: with `TRAIL_FLOW` a compile-time `1.0f`, line 219 redraws every step whenever any path is live, so the fingerprint machinery (lines 28–60, 204–217) only matters for the live→empty transition. Either keep it as a cheap clear-trigger and say so, or gate redraw on phase quantisation. Benefit: less confusion, ~2× `path_marks_read` cost per path per frame eliminated (it runs at line 209 and again at line 85, each O(point_count) with a coordinate-sum loop; worst case 256 paths × 255 points × 2 ≈ 130k iterations/step plus two `memset`s of ~14 KB `path_marks` arrays and recreation of up to 1280 crumbs per step). Risk: low; behaviour identical if the live→empty clear is preserved.
- Cache `smoke_ext_count()` / `smoke_ext_path_count()` outside loop conditions (lines 81, 176, 206) instead of re-calling per iteration: each count call rescans all 256 slots (`smoke_ext.c:438–458`), as does each `smoke_ext_get/path_get(i)`, so the loops are O(active × 256) as written. Benefit: removes one 256-scan per iteration (the `get` rescans remain). Risk: none if counts cannot change mid-loop (they cannot in single-threaded render).
- Reset `smoke_accum[id]` when a smoke id is seen newly active, not only on generation change, so a reused id does not inherit up to <1 puff of credit (lines 167–172, 188). Benefit: exact per-smoke rates. Risk/effort: needs a seen-active bitmap; impact is sub-puff, purely cosmetic.
- Consider spacing >2 or a smaller `TRAIL_CRUMB_MAX` if crumb recreation cost shows up in profiles; conversely the cap is the only thing bounding per-step particle churn. Benefit: frame-time headroom. Risk: sparser trails (feel).
- Name the magic numbers (0.25 anchor threshold, 0.4 girth base, 1/60 girth step, 0.13 drum depth, 2.399 drum hash) as defines with the existing comment style. Benefit: tuning without archaeology. Risk: none.

## Cross-file checks
- `smoke_ext.h`: `SMOKE_MAX 256`, `SMOKE_PATH_MAX 255` (24–25); `struct smoke` — `uint8_t id/style/radius/opacity`, float position/timers, `hiss` (48–58); `struct smoke_path` — `uint8_t id`, `int point_count`, `int16_t x/y/z[255]` (62–69); style enum 0–4 (38–44); `smoke_ext_render` "call once per physics step" contract (101–103).
- `smoke_ext.c` parser/accessors (grep + context): path `count = body[4]`, rejected if `> SMOKE_PATH_MAX`, length-checked (159–176) — S3 disproven; smoke style/coords/radius assigned unvalidated from wire bytes/floats (128–140) — S4; generation bump + store clear + `negotiated=false` on reset, reset-before-enable on negotiate (71–93) — F4; `smoke_ext_count/path_count` scan active flags and `smoke_ext_get/path_get(index)` return the index-th active entry (438–468), so `get(i)` for `i < count()` cannot be NULL and the line-178 `break` is unreachable — S7 disproven.
- Sole caller: `main.c:2974` passes `PHYSICS_STEP_TIME`, defined `(1.0/60.0)` at `main.c:2961`; fade inputs are integer tenths (`smoke_ext.c:137–138`) — dt/NaN accumulator poisoning (former S2) is not reachable.
- `particle.c`: `particle_create_crumb` (714–729, non-fading type 251 per comment 711–713), `particle_clear_crumbs` (759–761; only caller in `src/` is this file line 77 — F4), `particle_create_smoke` lower-clamps radius only (766–792 — S4). `smoke_ext_turrets.c:64–66` centres integer cell coords with `+0.5f` (S5 evidence).
- Arithmetic checks: short-path invisibility fraction (F1); budget length threshold ~2560 blocks (F2); float ULP at 65536 s (S6).

## Coverage statement
- Read: all 225 lines of `src/smoke_ext_render.c` (numbered dump), plus cross-file material listed above.
- Not verified: downstream rendering/pool effect of NaN-position or huge-radius puffs in `particle.c`/entity system; protocol design maximum for radius and intended blast/spray/hiss rendering; server-side path coordinate convention (cell vs corner); `rgb()` definition (assumed channel packing from common.h). Findings depending on those are labelled Suspected with tests.
- No other files were read in full; no runtime testing was performed.

## Verification pass 1
- Source lines re-read: 225; findings checked: 10 (F1–F3, S1–S7).
- Corrections: (1) header verdict updated for promoted/removed findings; (2) F2 trigger corrected to cumulative length and spurious-`changed` consequence qualified as moot under unconditional redraw; (3) F3 narrowed to start-anchor pop-in only (wrap/far-end transitions are continuous replacements) and its size-scaling fix corrected to require drawing under the gate; (4) S4 strengthened with parser/`particle_create_smoke` evidence and NaN/Inf wire coordinates, blast/spray/hiss folded in; (5) S5 given turret `+0.5f` centring evidence; (6) S6 fix changed from float-clock wrap (would phase-jump per-id drums) to `double` clock; (7) cache-count suggestion corrected — count/get each rescan 256 slots; (8) cross-file checks and coverage statement updated with verified parser/caller/particle facts.
- False positives removed/downgraded: S2 removed (sole caller passes fixed `PHYSICS_STEP_TIME` 1/60, fade inputs finite integer tenths — dt/NaN poisoning unreachable); S3 removed (parser bounds `point_count <= 255`, `smoke_ext.c:162–163`); S7 removed (`break` on NULL unreachable given count/get contract; style/hiss part folded into S4).
- Promoted: S1 -> F4 (stale crumbs confirmed: `particle_clear_crumbs` has no other caller in `src/`, crumbs explicitly non-fading).
- Missed findings added: none (NaN/Inf smoke coordinates folded into existing S4 rather than a new ID).
- Coverage fixes: blank-line gaps closed so blocks tile 1–225 contiguously (16–37, 38–54, 55–61, 62–67, 68–153, 154–163, 164–175, 176–199); finding IDs in rows updated (S1->F4, S2/S3/S7 dropped).
- Remaining unverified: downstream NaN/huge-puff particle effects, protocol radius maximum and blast/spray/hiss intent, path cell-vs-corner convention, `rgb()` packing; no runtime test.
