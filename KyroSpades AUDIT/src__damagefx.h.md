# Audit: src/damagefx.h
- Lines/bytes: 41 lines, 1584 bytes.
- Role: Declaration-only header for local-player damage feedback. It declares five functions: registering a hit/death, per-frame decay, reset, and reading a smoothed 0..1 red-vignette intensity for the post-process shader. It contains no types, macros (beyond the include guard), inline code, or state, so almost all risk is contract/documentation mismatch with `damagefx.c` and its callers in `main.c`/`network.c` (plus `cameracontroller.c`/`config.c` for the shake/toggle).
- Overall risk verdict: **Low.** No memory, crash, or logic bug can originate in this header itself (it is self-contained: only `float`/`void` in signatures). The camera shake is present (via `cameracontroller_add_damage_shake()` called from `network.c`), but the settings toggle gates only that shake, not the vignette (F1); the other confirmed issue is underspecified parameter contracts (units/finiteness) that the implementation only partially defends against (F2).

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-18 | License banner | GPL-3.0-or-later copyright notice | OK |
| 19-21 | Include guard (open) | Blank line, `#ifndef DAMAGEFX_H` / `#define DAMAGEFX_H`; non-reserved name, correct form | OK |
| 22-28 | Module doc comment | Describes toggleable red vignette + "mild camera shake", names `network.c`/`main.c` callers and shader consumption | F1 (toggle gates shake only); shake verified present via `network.c:1340` |
| 29-31 | `damagefx_hit(float amount)` | Declares hit registration; comment says amount is HP lost, 1..100 | F1, F2, S1 |
| 32-33 | `damagefx_death(void)` | Declares one-shot full flash on local-player death | F1 (ungated by toggle); ~70 ms ramp wording nit in Gameplay |
| 34-35 | `damagefx_update(float dt)` | Declares per-frame decay taking "the frame delta" | F2 (units), S1 |
| 36-37 | `damagefx_reset(void)` | Declares clearing effect on respawn/new connection | OK |
| 38-39 | `damagefx_vignette(void)` | Declares smoothed intensity getter, documented 0..1 | F1, S1, S2 |
| 40-41 | Include guard (close) | Blank line, `#endif` (no trailing comment naming the guard) | OK |

## Confirmed bugs

### [F1] "Damage feedback" toggle gates only the camera shake, not the vignette — Severity: Low; Category: feature silently not working / accessibility; Location: lines 23-24 (ungated API lines 31-39)
- Evidence: `Local-player damage feedback (toggleable in settings, "Visual Effects"):` / `a red screen vignette with smooth fade animations, rendered by the post-process pass, plus a mild camera shake.` The corresponding `damage_feedback` setting's help likewise promises both halves: `config.c:1611` "Red screen vignette and mild camera shake when you take damage" (category "Visual Effects", `config.c:1613`; field comment `config.h:215`).
- Why wrong: The shake half works and is gated — `network.c:1339-1340` calls `cameracontroller_add_damage_shake(0.05F + (float)damage * 0.0035F)` beside `damagefx_hit()`, and `cameracontroller.c:83-85` returns early when `!settings.damage_feedback` (applied at `cameracontroller.c:499-505`). The vignette half is gated nowhere: an exhaustive grep for `damage_feedback` across `src/` finds only config persistence/import (`config.c:465,714`), the settings-UI entry (`config.c:1607`), the default (`main.c:2660`), `config.h:215`, and the two `cameracontroller.c` uses (84, 499). Neither caller checks it (`network.c:1338` hit, `network.c:1129` death), neither consumer checks it (`main.c:655` pass-alive test, `main.c:1697` shader uniform), and `damagefx.c` cannot check it (it includes only `<math.h>`/`damagefx.h`, lines 20-22, and hit/death/vignette at 32-64 contain no settings test). The header also never names the actual setting or says where enforcement lives.
- Trigger/specific case: Disable "Damage feedback" in Visual Effects, then take damage or die.
- In-game/runtime effect: Camera shake stops but the red vignette (including the full death flash) still appears, contrary to the header and the setting's own help text — a broken opt-out for a full-screen flash (photosensitivity/accessibility concern), and a maintainer trap since the toggle looks half-wired.
- Suggested fix: Centralise enforcement in this module, e.g. add `void damagefx_set_enabled(int enabled);` making hit/death no-ops and `damagefx_vignette()` return 0 (resetting state on disable so an already-active flash does not linger ~1 s), wired from the settings-apply path; or gate both consumption sites (`main.c:655` and `main.c:1697`) and both call sites. Document the setting name ("Damage feedback") in the module comment either way.

### [F2] Parameter contracts omit units and valid ranges that the implementation assumes — Severity: Low; Category: API contract / documentation; Location: lines 30-31, 34-35
- Evidence: `/* Register a hit; amount is HP lost (1..100). */` / `void damagefx_hit(float amount);` and `/* Per-frame decay; call once per frame with the frame delta. */` / `void damagefx_update(float dt);`
- Why wrong: (a) `dt` units are never stated; `damagefx.c:49-50` treats it as **seconds** (`expf(-dt * 2.5F)`, `fminf(dt * 16.0F, 1.0F)`). A caller passing milliseconds — a perfectly reasonable reading of "frame delta" — would decay the effect to zero in one frame. (b) Out-of-contract behaviour is undocumented: the implementation silently ignores `amount <= 0` (`damagefx.c:33-34`), a single hit from zero saturates at >=~36 HP via `dmg_envelope += fmaxf(0.12F, amount * 0.028F)` and the 1.0 cap (37-39; less if the envelope is already raised), gives even a sub-1-HP hit a minimum 0.12 envelope *increment* (37), and no-ops on `dt <= 0` (47-48) — none of which a caller can learn from this header. (c) Finiteness is not required (see S1). The current callers happen to comply (`network.c:1338` passes `(float)damage` only when `damage > 0`; `main.c:3075` passes `dt_float`, assigned at `main.c:2921` from the `window_time()` frame delta `fmax(frame_start - last_frame_start, 0.0)` at `main.c:2919`, consistent with seconds), so this is latent, not active.
- Trigger/specific case: A future caller passes `dt` in ms, or relies on small hits being proportional (they are floored at 0.12), or passes a fractional/over-100 amount expecting the documented 1..100 behaviour.
- In-game/runtime effect: Vignette instantly vanishing (ms case) or unexpectedly strong small-hit flashes; debugging time lost because the header is the only contract most callers read.
- Suggested fix: Rename/document parameters, e.g. `void damagefx_update(float dt_seconds);` with comment "dt_seconds: frame delta in seconds, finite, >= 0; non-positive values are ignored", and "amount: HP lost; <= 0 ignored, effect saturates at 1.0, minimum visible flash for any positive hit".

## Suspected issues / needs runtime test

### [S1] NaN `dt` permanently poisons the vignette (contract does not forbid it) — Severity: Low (latent; not reachable via the current caller); Category: edge case / NaN; Location: lines 34-39 (contract), via `damagefx.c:46-53,62-64`
- Evidence: Header imposes no finiteness precondition on `dt` and promises `damagefx_vignette()` returns 0..1 (line 38). Implementation guard is only `if(dt <= 0.0F) return;` (`damagefx.c:47-48`), which is false for NaN.
- Why suspected: With `dt = NaN`, `dmg_envelope *= expf(-NaN)` becomes NaN and `dmg_value += (envelope - value) * fminf(dt * 16.0F, 1.0F)` becomes NaN (note `fminf(NaN, 1.0F)` itself returns 1.0F, discarding the NaN; the NaN enters via `envelope - value`); the self-clear test `dmg_envelope < 0.001F && dmg_value < 0.001F` (line 51) is false for NaN, so it never recovers. `damagefx_hit` cannot fix it (NaN + x = NaN, cap test false) and even `damagefx_death` only resets the envelope, leaving `dmg_value` NaN; only `damagefx_reset()` recovers. `damagefx_vignette()` would then feed NaN to the shader uniform (`main.c:1697`) and the `> 0.003F` pass-alive test (`main.c:655`) would be false. By contrast `amount = +Inf` saturates at the cap and `dt = +Inf` cleanly zeroes the effect; `amount = NaN` is not a no-op, though: the `amount <= 0.0F` guard is false for NaN and `fmaxf(0.12F, NaN)` returns 0.12F, so it triggers a minimum flash. The current caller cannot supply a NaN `dt`: `main.c:2919` computes `dt = fmax(frame_start - last_frame_start, 0.0)` (`fmax` discards a NaN operand, yielding 0.0) and `dt_float` is assigned only there (`main.c:2921`; initialised 0.0F at `main.c:97`); even an infinite timer delta merely zeroes the effect and the next frame recovers. Hence Low/latent (future caller or unit test), not an in-game trigger.
- How to test: Unit-call `damagefx_hit(50); damagefx_update(NAN);` then check `damagefx_vignette()` and whether subsequent hit/death/update calls recover without reset. Current-caller reachability is already checked above; re-check only if `dt` production in `main.c` changes.
- Suggested fix: State "finite" in the header (F2) and harden the implementation: `if(!(dt > 0.0F)) return;` (rejects NaN and <= 0), optionally clamp `dt` to a sane maximum (e.g. 0.25 s) so hitches/tab-outs don't fully erase or, with the low-pass, snap the value.

### [S2] Thread-affinity of the API is unspecified while callers live in two subsystems — Severity: Low; Category: concurrency contract; Location: lines 25-28, 31-39
- Evidence: Header says `network.c` calls hit/death and `main.c` calls update/vignette, with no threading note. Implementation state is plain non-atomic file-scope floats (`damagefx.c:29-30`).
- Why suspected: If packet handling in `network.c` ever runs on a different thread from the frame loop in `main.c`, concurrent hit/update/vignette accesses are a C data race (UB, practically torn/stale vignette values). If everything is single-threaded (likely for this codebase style), this is a non-issue — but the header, as the contract, doesn't say so.
- How to test: Confirm the threading model (are `network.c:1129/1338` callbacks invoked on the main thread?), or run a ThreadSanitizer build through a damage-heavy session.
- Suggested fix: Add one line to the module comment: "All functions must be called from the main thread." (or add atomics/a lock if that isn't true).

## Gameplay / physics / feel risks
- Camera shake does happen: `network.c:1339-1340` calls `cameracontroller_add_damage_shake(...)` beside the vignette hit, applied in `cameracontroller.c:499-505`. F1 is the converse feel/accessibility issue: disabling the toggle stops that shake but not the vignette. Minor wording nit: `damagefx_death`'s "full flash" (line 32) ramps over ~70 ms per `damagefx.c:27-28`, so "full-intensity flash" would be more precise.
- Frame-rate independence is actually sound by design: exponential decay plus a `dt`-scaled low-pass in the implementation means the envelope/value behaviour is dt-correct for finite positive `dt` (subject to F2/S1), so no per-frame-rate jank is expected from this API's shape.
- Ordering (hit arriving after that frame's update, or reset-on-respawn truncating the death flash before its ~70 ms ramp completes) is not specified in the header; worst case is a one-frame delay or a shortened death flash. Worth a quick in-game death/respawn check, but not counted as a separate finding.
- No physics, collision, or interpolation concerns: this header moves nothing.

## Suggestions (not bugs)
1. Add `extern "C"` guards (`#ifdef __cplusplus`) around lines 31-39. Benefit: header becomes includable from any future C++ TU; currently all includers are `.c`. Risk/effort: trivial, zero runtime cost.
2. Document stacking and timescale in the module comment (hits pile onto a capped envelope; flash decays over ~1 s). Benefit: callers/settings UI can reason about intensity without reading `damagefx.c`. Risk/effort: comment-only.
3. Cache `damagefx_vignette()` once per frame in `main.c` instead of calling at both line 655 and line 1697. Benefit: guarantees the pass-alive test and the uniform use the identical value even if update ordering changes; negligible perf gain. Risk/effort: one local variable.
4. Name parameters self-documentingly (`amount_hp`, `dt_seconds`) per F2. Benefit: units visible at every call site via IDE hints. Risk/effort: none (parameter names don't affect ABI).
5. Add the guard name to the closing `#endif /* DAMAGEFX_H */` (line 41). Benefit: readability in a 182-file tree. Risk/effort: trivial.

## Cross-file checks
Batched greps for `damagefx*`/`DAMAGEFX`, `shake`, `visual`, `vignette`, `damage_feedback`, and `dt_float` assignments across `src/` (context <=8 lines/hit); no other file was read in full.
- `damagefx.c:20-22,29-30,32-39,42-44,46-53,57-64` — implementation of all five declared functions; used to verify signatures match the header exactly, state is two floats, clamping/NaN behaviour, and that the module itself has no settings access (F1, F2, S1).
- `main.c:88` (include), `main.c:636,655` (vignette pass-alive test), `main.c:1697` (shader uniform), `main.c:2919-2921` (`dt`/`dt_float` production), `main.c:3075` (`damagefx_update(dt_float)`) — confirms caller roles match lines 25-28 and no toggle gating at consumption (F1, S1).
- `network.c:64` (include), `network.c:560,1361` (reset), `network.c:1129` (death), `network.c:1335-1340` (`damage = local_player_health - p->hp`; hit plus adjacent damage shake) — confirms hit/death/reset callers and that shake exists (F1, F2, S2).
- `cameracontroller.c:83-88,499-505`, `config.c:465,714,1607-1613`, `config.h:215`, `main.c:2660` — exhaustive `damage_feedback` hits; the only gate is in `cameracontroller_add_damage_shake()` (F1).
- `CMakeLists.txt:245` — `damagefx.c` is in `CLIENT_SOURCES`, so the declared functions are actually linked (no missing-implementation risk).

## Coverage statement
Read all 41 lines (1584 bytes) of `src/damagefx.h` in full, numbered, in one pass; the block table tiles lines 1-41 contiguously with no gaps. Cross-file evidence is limited to the grep snippets listed above (at most ~8 context lines per hit). Verified in verification pass 1: shake implementation and toggle wiring (F1), `dt_float` production (S1 not reachable via current caller). Not verified: the threading model (S2), the exact range/type of `p->hp`/`damage` at `network.c:1335-1338`, and any shader-side handling of the vignette uniform. No runtime testing was performed.

## Verification pass 1
- Source lines re-read: 41; findings checked: 5 (F1, F2, S1, S2, S3) plus 5 suggestions and the coverage table.
- Corrections: (1) removed old F1 and rewrote verdict/coverage/gameplay/cross-file/coverage-statement for consistency; (2) promoted S3 to new F1 with exhaustive `damage_feedback` evidence; (3) corrected S1 reachability/severity and its `fminf`/NaN-`amount` mechanics; (4) corrected F2 minimum-increment/saturation precision and added `dt_float` caller evidence; (5) corrected S2 state line refs to `damagefx.c:29-30`.
- False positives removed/downgraded: old F1 removed — camera shake is implemented via `network.c:1339-1340` + `cameracontroller.c:83-88,499-505`, so "camera never shakes" was wrong. S1 downgraded Medium-if-triggered -> Low latent (`main.c:2919` `fmax` guard makes NaN `dt` unreachable via the current caller).
- Missed findings added: none new (the toggle defect was already present as S3 and was promoted to F1; death-flash ungating folded into F1).
- Coverage fixes: none to ranges (table already tiled 1-41 contiguously); only finding-ID cells updated (22-28, 29-31, 32-33, 38-39).
- Remaining unverified: threading model (S2), exact type/range of `p->hp` at `network.c:1335`, shader-side vignette handling; no runtime test.
