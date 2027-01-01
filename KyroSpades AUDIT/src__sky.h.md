# Audit: src/sky.h
- Lines/bytes: 16 lines, 437 bytes.
- Role: Declaration-only public interface for sky rendering/teardown and weather lightning (update, flash intensity query, 3D bolt rendering). It contains no types, constants, macros (beyond the include guard), inline code, or state.
- Overall risk verdict: Low direct risk — the header itself cannot crash, leak, or corrupt memory. The residual risk is contractual: several preconditions and value ranges that callers and the implementation must agree on are not stated, so correctness depends entirely on `sky.c` and call sites behaving as the author intended.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-2 | Include guard open (`#ifndef SKY_H` / `#define SKY_H`) | Prevents multiple inclusion | OK; generic guard name, see Suggestions 2 |
| 3-4 | Blank line, `#include <stdbool.h>` | Supplies `bool` used at line 7; header is self-contained for its own declarations | OK |
| 5-8 | `sky_render` / `sky_deinit` declarations + comment (lines 6-7) | `bool sky_render(void)` draws using current scene projection/view, `false` leaves old sky intact; `void sky_deinit(void)` tears down | No code defect; contract gaps S3, S4 |
| 9-14 | Lightning declarations + comment (lines 10-11) | `lightning_update(float dt)`, `float lightning_flash_intensity(void)`, `void lightning_render_3d(void)` | No code defect; contract gaps S1, S2, S3 |
| 15-16 | Blank line, `#endif` | Closes include guard | OK |

Notes applying to all declaration blocks: every function uses an explicit `(void)` parameter list (no old-style unspecified-argument declarations), there are no pointer parameters (so no ownership/lifetime/nullability surface in this header), no varargs, no function-like macros with multiple-evaluation hazards, and no integer types that could overflow. Nothing here is vendored code.

## Confirmed bugs
None found. Confidence basis: the entire file is 16 lines read in full; it contains only an include guard, one standard include that correctly provides the one non-builtin type used (`bool`), and five prototypes. A symbol grep (see Cross-file checks) shows each prototype has a matching definition in `sky.c` with an identical signature, so there is no declaration/definition mismatch, no missing declaration for a called function, and no declared-but-undefined function among the five. All remaining concerns are about unspecified contracts, which cannot be confirmed as bugs from this file alone and are therefore listed as suspected.

## Suspected issues / needs runtime test

### [S1] `lightning_update` dt contract unspecified (units, sign, NaN/Inf, huge values) — Severity: Medium if mishandled; Category: edge cases / frame-rate dependence; Location: line 12
- Evidence: `void lightning_update(float dt);` with comment only "updates strikes" (lines 10-11).
- Why suspect: The header does not state that `dt` is in seconds, nor whether zero, negative, NaN, infinite, or very large values (alt-tab/pause hitch, debugger break) are tolerated, clamped, or ignored. If the implementation integrates timers with `dt` unchecked, a NaN could poison strike/flash state permanently (comparisons against NaN are false, so a countdown may never fire or never expire), a huge `dt` could skip or mass-trigger strikes, and a negative `dt` could rewind timers.
- Trigger/specific case: Frame hitch or resume-from-pause producing a multi-second `dt`; any caller bug producing NaN.
- In-game/runtime effect: Lightning permanently stuck on/off, flash frozen, or burst of strikes after a hitch. Caller found: `main.c:3077: lightning_update(dt_float);` — the grep line alone does not show whether `dt_float` is clamped before the call.
- How to test: Inspect the `sky.c` audit / implementation for clamping; in a harness call `lightning_update` with `0`, `-1`, `NaN`, `INFINITY`, and `1e6`, then verify `lightning_flash_intensity()` stays finite and strikes resume normally on subsequent normal steps.
- Suggested fix: Document "dt in seconds; values outside [0, X] are clamped/ignored" in the header and enforce it in the implementation (e.g. `if (!(dt > 0.0f)) return;` plus an upper clamp), which also rejects NaN.

### [S2] `lightning_flash_intensity` return range/finiteness unspecified — Severity: Medium if unbounded; Category: unvalidated value propagation; Location: line 13
- Evidence: `float lightning_flash_intensity(void);` with comment "provides the light boost" (line 10), no range stated.
- Why suspect: Callers cannot know whether the result is normalized (e.g. 0..1), can exceed 1, can be negative, or can be NaN if internal state is poisoned (see S1). The one caller found computes `return daylight + lightning_flash_intensity() * 0.85F;` (`lighting.c:43`), so any out-of-range or NaN value flows directly into scene lighting with no clamp visible at that line.
- Trigger/specific case: Overlapping strikes summing intensity, decay overshoot below zero, or NaN state from S1.
- In-game/runtime effect: Overbright/washed-out scene, negative light contribution, or NaN lighting (typically black or flickering geometry) for as long as the bad value persists.
- How to test: Sweep storm conditions over several minutes, log min/max of the return value, assert finite and within the intended bound; repeat after the S1 hostile-dt sequence.
- Suggested fix: State the guaranteed range in the header (e.g. "finite, in [0, 1]") and clamp at the source in `sky.c` so every present and future caller is safe.

### [S3] GL/context preconditions and state-restoration contract unstated for render/deinit — Severity: Medium if violated; Category: GL/resource state; Location: lines 7-8, 14
- Evidence: `bool sky_render(void);`, `void sky_deinit(void);`, `void lightning_render_3d(void);`; only precondition documented anywhere is "Draw with the current scene projection/view" (line 6), and that is attached to `sky_render`, not to `lightning_render_3d`.
- Why suspect: The header does not state: whether a current GL context is required for each call (including `sky_deinit` at shutdown, after possible context destruction); whether `sky_deinit` is idempotent, safe before any `sky_render`, and whether `sky_render` after `sky_deinit` re-initializes; whether the render calls restore blend/depth/cull/program/VAO/texture state they change; what draw order relative to opaque/translucent geometry and to each other is expected (bolt vs. cloud layer); or any threading/reentrancy constraint. There is also no `sky_init`, implying lazy initialization inside `sky_render`, which makes the deinit/re-render cycle question real rather than theoretical.
- Trigger/specific case: Shutdown ordering calling `sky_deinit()` twice or after context teardown; settings toggle causing deinit then re-render; bolt drawn in a pass with different depth/blend state than assumed. Callers found: `main.c:507: lightning_render_3d();`, `main.c:1233: bool sky_drawn = (settings.sky_gradient || settings.sky_clouds) && sky_render();`, `main.c:2358: sky_deinit();` — grep lines do not show surrounding pass/state context.
- In-game/runtime effect: GL errors, leaked or double-freed GPU resources, sky/bolt drawn with wrong depth or blending (bolt visible through terrain or hidden by clouds), or state leakage corrupting subsequent draws.
- How to test: Snapshot relevant GL state before/after each render call and diff; call `sky_deinit()` twice, before any render, and render again after deinit, checking for errors/leaks; verify bolt occlusion against terrain and clouds from several camera angles.
- Suggested fix: Document per-function preconditions and postconditions in the header (context required, state restored or deliberately left, idempotence, re-init behaviour, expected pass/order), matching whatever `sky.c` actually guarantees.

### [S4] `sky_render` `false` semantics ambiguous; retry cost and partial-draw guarantee unstated — Severity: Low; Category: ignored/ambiguous error signalling, hot-path performance; Location: lines 6-7
- Evidence: `/* Draw with the current scene projection/view; false leaves the old sky intact. */` / `bool sky_render(void);`
- Why suspect: "Leaves the old sky intact" implies the caller must draw a fallback sky when `false` is returned (the caller at `main.c:1233` does capture the result into `sky_drawn`), but the header does not explicitly promise that a `false` return means nothing was drawn and no GL state was changed (vs. partial draw then failure), why it can fail (resource/shader failure vs. feature disabled), or whether failure is cached. If failure is permanent (e.g. shader compile error) and uncached, calling every frame could retry expensive initialization each frame.
- Trigger/specific case: GPU/driver where sky shader/resources fail to initialize; settings enabling gradient/clouds (the gate at `main.c:1233`).
- In-game/runtime effect: Fallback sky drawn over a partially drawn new sky (visual artefacts), or a per-frame hitch from repeated failed initialization.
- How to test: Force initialization failure (e.g. break the shader source in a test build), capture the frame and GL state on `false`, and profile repeated `sky_render()` calls after failure.
- Suggested fix: Document "`false`: nothing drawn, GL state unchanged, caller should draw fallback; failure is cached and retry is cheap" (or the true guarantees) in the comment.

## Gameplay / physics / feel risks
No physics, input, or gameplay logic exists in this header. Feel-relevant risks are indirect and cross-referenced, not duplicated: lightning cadence/flash behaviour under frame hitches (S1, S2), bolt-vs-terrain/cloud occlusion and draw ordering (S3), and fallback-sky popping or per-frame retry hitches if `sky_render` fails (S4).

## Suggestions (not bugs)
1. Expand the two comments into a small contract block per function (units/ranges, preconditions, state restoration, idempotence, failure semantics from S1-S4). Benefit: prevents caller/implementation drift as more call sites appear. Risk/effort: trivial; must be written from `sky.c`'s actual behaviour, not aspiration.
2. Rename the include guard from the generic `SKY_H` to a project-prefixed name (e.g. `GAME_SKY_H`) and annotate `#endif /* SKY_H */`. Benefit: avoids collision with any third-party header using `SKY_H`, which would silently make this header empty and turn the prototypes into implicit-declaration/unknown-`bool` errors. No other `SKY_H` was found in `src`, so this is preventive only. Risk/effort: trivial rename.
3. Add `extern "C"` guards if any C++ translation unit may ever include this header. All includers found are `.c` files, so this is not a current defect; benefit is future-proofing, risk is near zero but it is dead weight in a pure-C project — decide based on project direction.
4. Mark `sky_render` with a portability-wrapped `warn_unused_result`/`[[nodiscard]]` attribute, since ignoring `false` means no fallback sky is drawn. The one known caller already uses the result. Benefit: catches future callers that forget the fallback. Risk/effort: small; needs a compiler-portability macro.
5. Consider splitting the lightning declarations into `lightning.h` (or prefixing consistently), since `sky_*` and `lightning_*` are two subsystems sharing one header and includers such as `lighting.c` need only the flash query. Benefit: clearer dependencies, smaller rebuild surface. Risk/effort: moderate churn across includers for cosmetic gain; only worthwhile if lightning grows.

## Cross-file checks
One batched symbol grep over `/mnt/data/game_src_audit/src` for `sky_render`, `sky_deinit`, `lightning_update`, `lightning_flash_intensity`, `lightning_render_3d`, `SKY_H`, and `sky.h`. Hits consulted (grep lines only; no other file was read):
- `sky.c:14` includes `sky.h`; definitions match all five prototypes exactly: `lightning_update` at `sky.c:152`, `lightning_flash_intensity` at `sky.c:176`, `lightning_render_3d` at `sky.c:212`, `sky_render` at `sky.c:374`, `sky_deinit` at `sky.c:439`. Used to rule out declaration/definition mismatch and declared-but-undefined functions.
- `main.c:80` includes `sky.h`; call sites `lightning_render_3d()` at `main.c:507`, `sky_render()` result captured at `main.c:1233`, `sky_deinit()` at `main.c:2358`, `lightning_update(dt_float)` at `main.c:3077`. Used to check return-value usage (S4) and dt provenance limits (S1).
- `lighting.c:27` includes `sky.h`; `lightning_flash_intensity() * 0.85F` added to daylight at `lighting.c:43`. Used for S2 value-propagation analysis.
- No other `SKY_H` guard and no C++ includer appeared in the returned hits (basis for Suggestions 2-3 being preventive only).

## Coverage statement
Read in full: lines 1-16 of 16 (437 bytes), every line, via numbered output. Cross-file evidence is limited to the single grep described above; function bodies in `sky.c` and call-site context in `main.c`/`lighting.c` were not read, so dt clamping, flash-intensity bounds, GL state restoration, deinit idempotence, failure caching, and draw-order correctness could NOT be verified from this audit and are reported as suspected (S1-S4) rather than confirmed. No runtime, build, or GL testing was performed.

## Verification pass 1
- Source lines re-read: 16; findings checked: 9 (0 confirmed, 4 suspected S1-S4, 5 suggestions); corrections: None; false positives removed/downgraded: None; missed findings added: None; coverage fixes: None (table tiles 1-2, 3-4, 5-8, 9-14, 15-16 contiguously to EOF and matches source); remaining unverified: S1-S4 implementation behaviour (dt clamping in lightning_update, flash-intensity bounds, GL state restoration/deinit idempotence, sky_render failure caching/partial-draw) and call-site context beyond grep lines, plus runtime/GL behaviour — cross-file grep re-verified all claimed definition/call/include line numbers in sky.c, main.c and lighting.c exactly, with no other SKY_H.
