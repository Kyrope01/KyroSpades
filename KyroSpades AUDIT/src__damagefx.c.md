# Audit: src/damagefx.c

- Lines/bytes: 64 lines, 1895 bytes.
- Role: Local-player damage feedback state machine. `damagefx_hit()`/`damagefx_death()` (called from `network.c`) raise a capped envelope; `damagefx_update(dt)` (called per frame from `main.c`) decays it exponentially and low-pass-filters it into `dmg_value`; `damagefx_vignette()` feeds that 0..1 intensity to the post-process shader uniform. No allocation, I/O, GL, or pointers.
- Overall risk verdict: **Low.** For finite inputs the state provably stays in [0,1] with no overshoot, overflow, or memory risk. Only issues are frame-rate-dependent smoothing feel, a longer-than-documented tail, and a hypothetical non-finite `dt` (the main caller sanitises NaN, see S1).

## Block-by-block coverage

| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1–18 | License header | GPLv3 notice | OK |
| 19–22 | Includes | `<math.h>`, `damagefx.h` | OK |
| 23–30 | Design comment + state | `dmg_envelope`, `dmg_value` statics, zero-initialised | OK; see S2 (shared mutable state) |
| 31–40 | `damagefx_hit(amount)` | Ignores `amount <= 0`; adds `max(0.12, amount*0.028)`, caps envelope at 1.0 | OK for finite/Inf amount; feel notes G2 |
| 41–44 | `damagefx_death()` | Sets envelope to 1.0 (value still ramps via update) | OK |
| 45–55 | `damagefx_update(dt)` | Ignores `dt <= 0`; envelope `*= exp(-2.5*dt)`; value lerps toward envelope by `min(16*dt,1)`; snaps both to 0 below 0.001 | F1, F2, S1 |
| 56–60 | `damagefx_reset()` | Zeroes both state floats | OK (only NaN recovery path, S1) |
| 61–64 | `damagefx_vignette()` | Returns `dmg_value` | OK; 0..1 invariant holds for finite inputs |

Invariant check (finite inputs): envelope ∈ [0,1] after hit (positive add, capped), death (=1), and update (decay factor `exp(-2.5dt)` ∈ (0,1) for dt>0). Lerp factor `min(16dt,1)` ∈ (0,1], so `dmg_value` is always a convex combination of its previous value and the envelope — it can never overshoot, oscillate, or leave [0,1], at any frame rate. `amount=+Inf` or huge finite (product overflows to Inf) is caught by the `> 1.0F` cap; `amount=NaN` yields `fmaxf(0.12F, NaN) = 0.12F` per C99 `fmax` semantics (a minimum flash, not poisoning). `dt=+Inf`/huge: `expf` underflows to 0, lerp factor caps at 1, both snap to 0 — flash ends, which is correct for a huge elapsed interval. No div-by-zero, indexing, allocation, or uninitialised reads anywhere.

## Confirmed bugs

### [F1] Value smoothing is frame-rate dependent and vanishes below ~16 fps — Severity: Low; Category: gameplay/feel, dt handling; Location: line 50
Evidence: `dmg_value += (dmg_envelope - dmg_value) * fminf(dt * 16.0F, 1.0F);`
Why wrong: The envelope decay (line 49) uses the exact exponential and is frame-rate independent, but the chase uses a linear Euler factor `16*dt` instead of the matching exact form `1 - exp(-16*dt)`. The Euler factor over-weights each step (60 fps: 0.267 vs exact 0.234; 30 fps: 0.533 vs 0.413) and saturates at 1.0 for any `dt >= 62.5 ms`, at which point `dmg_value` snaps straight to the envelope in one frame — the anti-pop smoothing the header comment promises disappears exactly when frames are longest. Compounding this, line 49 decays the envelope *before* line 50 samples it, so a hit registered between frames loses a full frame of decay before ever being displayed (at dt=100 ms, ×0.779).
Trigger/specific case: Simulated single 10 HP hit (envelope 0.28): peak vignette 0.218 at 10 fps vs 0.205 at 30 fps vs 0.199 at 240 fps (~10% relative spread), time-to-peak 100 ms vs 133 ms. A single 70 ms hitch frame during a hit makes the vignette jump discontinuously to the (already decayed) envelope.
In-game/runtime effect: Same hit flashes slightly stronger/faster on low-fps machines; visible pop on frame hitches. No instability (factor capped at 1).
Suggested fix: `float k = 1.0F - expf(-dt * 16.0F); dmg_value += (dmg_envelope - dmg_value) * k;` — one extra `expf` per frame, exact at all dt, never saturates abruptly.

### [F2] Effect tail lasts ~2.3–2.8 s, not the documented ~1 s — Severity: Low; Category: logic/comment mismatch, minor perf; Location: lines 49, 51
Evidence: `dmg_envelope *= expf(-dt * 2.5F); /* flash decays over ~1 s */` and snap only below `0.001F`.
Why wrong: With rate 2.5/s, at t=1 s the envelope is still `exp(-2.5) ≈ 0.082` (value similar, slightly above envelope while chasing down) — clearly visible. It crosses 0.003 (the threshold `main.c:655` uses to keep the post-process pass alive, per cross-file grep) at `ln(1/0.003)/2.5 ≈ 2.32 s`, and the 0.001 snap at ≈2.76 s. So after every saturating hit/death the fullscreen post-process pass stays enabled roughly 1.3 s longer than the "~1 s" both this file and `main.c:636` describe.
Trigger/specific case: Any hit ≥36 HP or death, then no further hits: vignette > 0.003 for ~2.3 s.
In-game/runtime effect: Longer lingering red tint than designed (may read as "still being hurt"), plus ~1.3 s of extra fullscreen pass per major hit — trivial on desktop GPUs, non-zero on integrated ones. If the long tail is actually desired feel, this is only a comment bug.
Suggested fix: Either raise decay to ~5.8/s (`ln(333)/1s`) if ~1 s is the intent — note that also lowers peak value, so re-tune hit gains — or keep 2.5/s and correct both comments to ~2.5 s. A cheaper partial fix: raise the snap threshold to 0.003 to match the consumer threshold.

## Suspected issues / needs runtime test

### [S1] NaN `dt` would permanently poison both state floats, but main caller sanitises NaN — Severity: Low (suspected, downgraded); Category: edge case / non-finite input; Location: lines 47–54
Evidence: `if(dt <= 0.0F) return;` — false for NaN, so NaN flows into `expf(-NaN)`; envelope and value become NaN; the snap test `dmg_envelope < 0.001F && dmg_value < 0.001F` is false for NaN forever.
Why suspected: The poisoning itself is certain if NaN reached this function (`fminf(NaN,1.0F)=1.0F`, so the value also becomes NaN; `damagefx_hit` cannot recover it, and `damagefx_death` resets only the envelope to 1.0 while the NaN value persists, so only `damagefx_reset()` fully clears it). However, verification found `main.c:2919-2921` computes `dt = fmax(frame_start - last_frame_start, 0.0)` and `dt_float = (float)dt`; `fmax(NaN,0.0)=0.0`, so that path cannot yield NaN (Inf remains Inf and is handled as above). Remaining unverified: any other writer to the non-static `dt_float` outside main.c (the assignment grep was main.c-only). This is therefore defence-in-depth, not a demonstrated reachable bug.
Trigger/effect if real: One NaN frame → `damagefx_vignette()` returns NaN indefinitely; `main.c:655` (`> 0.003F`) would be false so the pass likely disables (flash silently dead until respawn/reconnect reset), and if the pass runs for another reason, a NaN `pp_dmg` uniform (`main.c:1697`) gives undefined shader output.
How to test / fix: Inspect `dt_float` computation in main.c for clamping; regardless, harden line 47 to `if(!(dt > 0.0F)) return;` which rejects NaN, zero, and negatives in one test. Same idiom at line 33 would make NaN amount a no-op instead of a 0.12 flash.

### [S2] Unsynchronised shared state if network callbacks run off the main thread — Severity: Low (suspected); Category: concurrency; Location: lines 29–30, all functions
Evidence: Plain `static float` globals written by `damagefx_hit/death/reset` (called from `network.c:560,1129,1338,1361`) and read/written by `damagefx_update/vignette` (called from `main.c:3075,1697,655`), no atomics/locking.
Why suspected: If `network.c` handlers execute on a receive thread, concurrent read-modify-write of `dmg_envelope` (line 37 vs line 49) is a C data race (UB, lost updates in practice). If networking is polled on the main thread — common in this genre — there is no issue at all. Verification grep found no `pthread_create`/`CreateThread`/`SDL_CreateThread`/`thrd_create` in network.c or main.c, which lowers the likelihood, but other threading APIs/files were not checked, so caller threading remains unverified.
How to test: Check whether `network.c` packet handlers run on a spawned thread or in the main loop. If threaded, make the envelope `_Atomic float` with relaxed ops or queue hit events to the main thread.

### [S3] Pause / settings-toggle behaviour depends entirely on callers — Severity: Low (suspected); Category: stuck-state / feature wiring; Location: whole file (no enable flag, no pause handling)
Evidence: Header (`damagefx.h:23`) says the effect is toggleable via "Visual Effects", but this file has no enable state; likewise `damagefx_update` freezing on `dt <= 0` means the flash freezes if the caller passes 0 while paused, or keeps decaying in menus if the caller passes real dt.
Why suspected: Both behaviours may be correctly handled in `main.c` (e.g. skipping the pass/uniform when disabled); only the call sites were grepped; verification context shows `main.c:655` ORs `damagefx_vignette() > 0.003F` independently of `settings.enhanced_visuals` at `main.c:653`, so that setting does not gate the pass-alive test, but whether it is the header's "Visual Effects" toggle was not verified. Failure modes if not: toggling the setting on mid-decay reveals a stale flash; flash visibly persists across a pause menu or, conversely, is gone after unpausing.
How to test: In-game — take a large hit, immediately pause 3 s, unpause (flash should arguably be frozen or gone, consistently); toggle Visual Effects off/on during a flash.

## Gameplay / physics / feel risks

- [F1] Low-fps/hitch popping and ~10% peak-intensity spread across frame rates.
- [F2] ~2.3 s visible tail may overstate ongoing damage after a single big hit.
- G1 (design, not a bug): Gain curve saturates early — `amount*0.028` reaches the 1.0 cap at ~35.7 HP, so 36 HP and 100 HP hits are indistinguishable, despite the line 35 comment framing saturation as a "full-HP loss" event. Below ~4.3 HP the 0.12 floor makes 1 HP and 4 HP identical, and nine rapid 1 HP ticks saturate fully. All consistent with the stated "burst piles up" intent; flagging only so tuning is a conscious choice.
- G2: Ramp comment (lines 27–28) claims ~70 ms ramp-up; simulated time-to-peak is ~117 ms at 60 fps / ~133 ms at 240 fps because the envelope decays while the value chases it (peak value is only ~71% of initial envelope). Feel is fine, comment is optimistic.
- Death flash (line 43) only raises the envelope, so it still ramps over ~100 ms and then fades over ~2.3 s rather than holding — matches header's "one-shot full flash", but if a respawn `damagefx_reset()` follows quickly the flash may be cut short; ordering at the network.c call sites was not verified.

## Suggestions (not bugs)

1. Early-out in `damagefx_update` when both floats are 0 (after the dt check): skips one `expf` per idle frame. Benefit negligible (1 expf/frame), risk nil; mainly documents idle state. Effort: 2 lines.
2. Named constants for the five magic numbers (0.12, 0.028, 2.5, 16.0, 0.001) with units (per-HP, /s, /s). Benefit: tuning F2/G1 without archaeology. Risk: none.
3. `if(!(dt > 0.0F))` / `if(!(amount > 0.0F))` guards (see S1) even if callers currently guarantee finite input — cheap defence at the module boundary, although verification shows the sole `damagefx_hit` caller found in src/ is `network.c:1335-1338`, where `damage` is an `int` guarded by `damage > 0` before the float cast, so NaN/Inf `amount` is not reachable there; this is belt-and-braces for future callers.
4. Consider exposing envelope vs value separately if camera shake (mentioned in `damagefx.h:25`, not implemented here) wants the spikier signal; currently only the smoothed value is readable.

## Cross-file checks

One batched grep for `damagefx` across `src/` plus full read of `damagefx.h` (41 lines) and arithmetic simulation of the envelope/value recurrence at 10–240 fps. Snippets consulted:
- `damagefx.h:23–39` — contract: amount is HP lost 1..100, update per frame, vignette 0..1, toggleable in settings. Used to judge F1/F2/S3 and the invariant.
- `main.c:636,655` — comment "~1 s" and pass-alive threshold `damagefx_vignette() > 0.003F`. Used for F2 tail computation.
- `main.c:1697` — vignette fed to `pp_dmg` shader uniform. Used for S1 effect.
- `main.c:3075` — `damagefx_update(dt_float)`; verification: `main.c:2919-2921` computes `dt = fmax(frame_start - last_frame_start, 0.0)` then casts to float, sanitising NaN to 0 (S1 downgraded).
- `network.c:560,1361` — `damagefx_reset()`; `network.c:1129` — `damagefx_death()`; `network.c:1338` — `damagefx_hit((float)damage)`; verification context `network.c:1335-1337` shows int `damage` guarded `> 0`. Threading only partially checked (no common thread-create calls in network.c/main.c) and toggle/pause wiring unverified (S2/S3).
- `CMakeLists.txt:245` — `damagefx.c` is in `CLIENT_SOURCES` (build inclusion confirmed; `-lm` linkage not checked).

## Coverage statement

Read all 64 lines of `src/damagefx.c` (numbered dump, single chunk) and all 41 lines of `damagefx.h`; every block in the table above was inspected line by line. Recurrence behaviour was verified by numeric simulation, not by compiling/running the game. NOT verified: any writer to `dt_float` outside main.c, handler threading beyond common thread-create calls in network.c/main.c, settings-toggle identity and pause wiring, shader handling of `pp_dmg`, and `-lm` linking. (`dt_float` derivation in main.c and the int/`>0` damage guard at the hit caller were verified in pass 1.) Findings depending on those are labelled suspected (S1–S3) rather than confirmed.

## Verification pass 1
- Source lines re-read: 64; findings checked: 5 (F1, F2, S1-S3), plus G1/G2 and 4 suggestions; corrections: (1) coverage table ranges extended to include blank separator lines 23, 31, 41, 45, 56, 61 so it tiles 1-64 contiguously; (2) header verdict softened on non-finite dt; (3) S1 downgraded with main.c:2919-2921 fmax NaN-sanitisation evidence; (4) S1 recovery mechanism corrected (death resets envelope only, NaN value persists; fminf(NaN,1)=1); (5) S2 updated with negative common thread-create grep in network.c/main.c; (6) S3 updated with main.c:653-655 enhanced_visuals/vignette OR observation; (7) Suggestion 3 corrected: sole hit caller uses int damage guarded >0, so NaN/Inf amount unreachable there; (8) cross-file checks and coverage statement updated for verified dt/damage handling.
- False positives removed: none; downgraded: S1 (poisoning code correct, trigger sanitised in main caller); promoted: none.
- Missed findings added: none.
- Coverage fixes: blank-line gaps at 23, 31, 41, 45, 56, 61 closed (see correction 1); no other gaps/overlaps.
- Remaining unverified: any dt_float writer outside main.c; threading via other APIs/files; identity of the "Visual Effects" toggle and pause wiring; shader NaN handling; -lm linking; F1/G2 simulation values spot-checked arithmetically, not re-simulated.
