# Audit: src/snowstorm.h

- Lines/bytes: 11 lines, 321 bytes.
- Role: Public interface for the client-side snowstorm weather effect. It declares four functions — per-frame update, render, reset, and teardown — and documents the intended look (fast, wind-driven billboard flakes with slanted/horizontal trajectories and gusty direction changes). All state, physics, allocation, and GL work necessarily lives in the implementation file, not here.
- Overall risk verdict: **Low risk in this file itself.** There is no executable code, no types, no macros beyond the include guard, no inline functions, and no globals. The only real exposure is contractual: `dt` semantics, lifecycle ordering, threading/reentrancy, and render-state preconditions are all unspecified, so correctness depends entirely on conventions in the `.c` file and its callers that this header does not state or enforce.

## Block-by-block coverage

| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1–2 | Include guard open (`#ifndef SNOWSTORM_H` / `#define SNOWSTORM_H`) | Prevents multiple inclusion in one translation unit | OK; see Suggestion 3 (generic guard name) |
| 3 | Blank line | Spacing | OK |
| 4–5 | Block comment | Describes effect: client-side, billboard flakes, slanted/horizontal trajectories, random gusts | OK as intent; states no contract (S1, S2, S4) |
| 6 | `void snowstorm_update(float dt);` | Declares simulation step taking a float delta | Prototype well-formed; `dt` units/range/clamping unspecified (S1) |
| 7 | `void snowstorm_render(void);` | Declares draw entry point, no parameters | Correct `(void)` prototype; assumed GL/camera state unspecified (S4) |
| 8 | `void snowstorm_reset(void);` | Declares state reset | Correct prototype; legal call states unspecified (S2, S3) |
| 9 | `void snowstorm_deinit(void);` | Declares teardown | Correct prototype; idempotence / use-after-deinit unspecified (S2) |
| 10 | Blank line | Spacing | OK |
| 11 | `#endif` | Closes include guard | OK; no trailing comment naming the guard (cosmetic only) |

## Confirmed bugs

None found in this file. Confidence basis:

- Every line was read; the file contains only a matched include guard (lines 1–2, 11), a comment (4–5), and four declarations (6–9). There is no code path in which a logic, memory, overflow, division, or GL-state bug could execute.
- All four prototypes use explicit parameter lists — `(float dt)` and `(void)` ×3 — so there is no old-style unspecified-argument declaration that would silently accept wrong argument counts/types from C callers.
- No header-defined variables, `static` state, struct layouts, enums, or function-like macros exist to create ODR/linkage, ABI, or macro-expansion hazards.
- Cross-file grep (below) shows a matching definition line for each declaration in `src/snowstorm.c` with the same signature text, and call sites whose visible argument counts match the prototypes (`snowstorm_update(step)`; zero-argument calls for the other three). No declared-but-undefined or signature-mismatched function was found by that check.
- The header needs no `#include` of its own: it references only `float` and `void`, so it is self-contained and include-order independent.

## Suspected issues / needs runtime test

### [S1] `dt` contract unspecified — units, sign, NaN/Inf, and clamping ownership unknown — Severity: Low (suspected); Category: API contract / frame-rate dependence; Location: line 6

- Evidence: `void snowstorm_update(float dt);` with no accompanying comment.
- Why it matters: The header does not say whether `dt` is seconds or milliseconds, whether the caller or callee clamps large values (hitch/tab-out/loading spike), or what happens for `dt <= 0`, NaN, or Inf. A gust/trajectory integrator fed an unclamped multi-second step can teleport flakes, tunnel them through geometry, or produce a visible one-frame burst; a NaN step can poison particle state permanently if positions become NaN and are only reset on respawn.
- Trigger/specific case: Frame hitch or window refocus producing a large `step` at the sole call site (`src/main.c:3010`, `snowstorm_update(step);` — the value's provenance/clamping was not read, per audit scope).
- Runtime effect: One-frame visual pop, flakes vanishing/reappearing, or (worst case, NaN) effect silently dead until reset.
- How to test: Read the `step` computation around `src/main.c:3010` and the `dt` handling at `src/snowstorm.c:357`; runtime-test with forced 0, negative, 1.0s, and NaN steps and observe flake state.
- Suggested fix: Document in the header, e.g. `/* dt: seconds since last frame; caller clamps to [0, 0.1]; non-finite treated as 0. */` and enforce in whichever side owns it.

### [S2] Lifecycle state machine unspecified: no init, unclear reset/deinit ordering — Severity: Medium (suspected); Category: lifecycle / use-after-free risk by contract omission; Location: lines 6–9

- Evidence: The API offers `snowstorm_reset` and `snowstorm_deinit` but no `snowstorm_init`, and no comment states which calls are legal in which states.
- Why it matters: Absence of init implies lazy/implicit initialization inside update/render/reset, but the header does not say so. Unspecified cases: render or update before any reset; update/render after `snowstorm_deinit`; double `snowstorm_deinit`; `snowstorm_reset` after deinit (does it revive the effect or touch freed buffers?). If the implementation frees GL buffers/particle arrays in deinit and render-after-deinit is reachable (e.g. a final frame drawn during shutdown), that is a use-after-free / use-of-deleted-GL-object hazard that this interface neither prevents nor warns about. Grep shows reset is called from five sites in `src/network.c` plus internally, and deinit once from `src/main.c:2352`, so ordering is spread across subsystems — exactly where an unstated contract gets violated.
- Trigger/specific case: Disconnect/world-change path calls `snowstorm_reset()` after main shutdown called `snowstorm_deinit()`, or shutdown draws one more frame after deinit.
- Runtime effect: Crash, GL errors, or resurrected/leaked particle buffers; or silently fine if the implementation guards every entry point — unverifiable from this header.
- How to test: Inspect entry-point guards in `src/snowstorm.c` (definitions at lines 357, 539, 719, 734); runtime-test double-deinit and render-after-deinit under ASan/GL debug output.
- Suggested fix: Document the state machine in the header (e.g. "all entry points are safe in any order; deinit is idempotent; update/render after deinit are no-ops until next reset"), or add an explicit init and state that contract.

### [S3] Thread-safety / reentrancy unspecified while reset originates in networking code — Severity: Low (suspected); Category: concurrency contract; Location: lines 6–9

- Evidence: Four bare declarations; no threading note. Grep shows `snowstorm_reset()` called from `src/network.c` (lines 834, 2189, 2315, 2437, 2618) while update/render/deinit are called from `src/main.c` (3010, 506, 2352).
- Why it matters: If any network call site runs on a non-main thread, reset could mutate/free particle state concurrently with update/render. If everything is main-thread (common in this kind of codebase), there is no issue — but the header, the one place a future caller would look, does not say "main thread only."
- Trigger/specific case: A future or existing threaded packet handler invoking reset during a frame.
- Runtime effect: Data race, torn particle state, intermittent crash.
- How to test: Confirm the threading model of the `src/network.c` call sites; run with ThreadSanitizer while forcing disconnects during active snowfall.
- Suggested fix: One header line: `/* Main thread only; not reentrant. */` (or document whatever the real guarantee is).

### [S4] Render preconditions and error reporting absent — Severity: Low (suspected); Category: GL state contract / ignored errors; Location: lines 6–9

- Evidence: `void snowstorm_render(void);` and all other entry points also return `void`.
- Why it matters: Render takes no camera/projection/viewport parameters, so it implicitly assumes caller-established GL state (matrices, viewport, depth/blend state, bound program/VAO expectations) that is nowhere stated; a caller invoking it at the wrong point in the frame (before/after transparent pass, wrong projection) gets misplaced or incorrectly blended flakes with no diagnostic. Likewise, `void` returns mean allocation or GL-object creation failure inside reset/update/render cannot be reported through this API — failure can only manifest as a silently absent effect.
- Trigger/specific case: Render called while a different projection (e.g. UI ortho) is active; buffer allocation fails on a low-memory client.
- Runtime effect: Visual artifact or silently missing weather; hard to diagnose from callers.
- How to test: Read state save/restore around `src/snowstorm.c:539` and the call context at `src/main.c:506`; check GL state before/after a frame with a GL debugger.
- Suggested fix: Document assumed/restored GL state in the header; consider `int`/`bool` status return from reset if failure handling is ever needed.

## Gameplay / physics / feel risks

No physics or gameplay code exists in this header, so there is nothing to check for tunneling, collision, axis/sign, or interpolation errors directly. The feel-relevant risks are the contractual ones above: frame-rate/dt dependence and gust behavior are governed by the undocumented `dt` contract (S1), and effect visibility across world changes/disconnects depends on the undocumented reset lifecycle (S2). The comment's promised behavior (lines 4–5: slanted/horizontal trajectories, random gusty direction changes) cannot be verified from the header; whether the implementation matches it belongs to the `src/snowstorm.c` audit.

## Suggestions (not bugs)

1. **Add a contract comment block** covering S1–S4 (dt units/clamp, lifecycle, thread, GL state). Benefit: prevents the only realistic misuse class this file enables. Risk/effort: trivial, comment-only.
2. **Add `extern "C"` guards** (`#ifdef __cplusplus`) around lines 6–9. Benefit: header becomes safely includable from any future C++ translation unit; currently all three includers found are `.c` files, so this is preventive only. Risk/effort: trivial; must keep guard structure correct.
3. **Use a project-prefixed include guard** (e.g. `GAME_SNOWSTORM_H`) and annotate line 11 as `#endif /* SNOWSTORM_H */`. Benefit: `SNOWSTORM_H` is generic enough to collide with a third-party header, which would silently skip these declarations and surface as confusing implicit-declaration errors. No collision was found in-tree (grep: only lines 1–2). Risk/effort: trivial rename, no includer changes needed.
4. **Consider a query entry point** (e.g. `int snowstorm_active(void);`) if any UI/audio/gameplay system ever needs to know whether the storm is running; today the API is write-only, so consumers cannot react to storm state. Benefit: future-proofing. Risk/effort: small; only add when a real consumer exists — do not add speculatively.
5. **Consider `#pragma once` in addition to (not instead of) the guard** if the project's compilers all support it. Benefit: marginal compile-time/robustness. Risk/effort: low, but inconsistent with house style if other headers don't use it — check before adopting.

## Cross-file checks

One batched grep over `/mnt/data/game_src_audit/src` for the four symbols, `snowstorm.h`, and `SNOWSTORM_H` (hit lines only; no other file was read in full):

- `src/snowstorm.c:357` `void snowstorm_update(float dt) {`, `:539` `void snowstorm_render(void) {`, `:719` `void snowstorm_reset(void) {`, `:734` `void snowstorm_deinit(void) {` — why: confirm each declaration has a definition with matching signature text.
- `src/main.c:3010` `snowstorm_update(step);`, `:506` `snowstorm_render();`, `:2352` `snowstorm_deinit();` — why: confirm call argument counts and identify who owns dt/lifecycle.
- `src/network.c:834, 2189, 2315, 2437, 2618` `snowstorm_reset();`, plus internal calls `src/snowstorm.c:364, 735` — why: map reset callers for S2/S3.
- Includers: `src/main.c:63`, `src/network.c:49`, `src/snowstorm.c:41` (`#include "snowstorm.h"`) — why: confirm all current includers are C files (relevant to Suggestion 2).
- `SNOWSTORM_H` appears only at `src/snowstorm.h:1–2` — why: check guard collision in-tree (Suggestion 3).

## Coverage statement

Read in full: `src/snowstorm.h` lines 1–11 (entire file, 321 bytes) with line numbers. Cross-file evidence is limited to the grep hit lines listed above; function bodies, call-site context (including how `step` is computed/clamped at `src/main.c:3010`), threading model, GL state handling, and particle physics in `src/snowstorm.c` were **not** read and could not be verified — all findings depending on them are labelled suspected with a stated test. No build was run, so link-time behaviour is inferred only from matching declaration/definition signature text.

## Verification pass 1
- Source lines re-read: 11; findings checked: 9 (0 confirmed, 4 suspected S1-S4, 5 suggestions); corrections: None; false positives removed/downgraded: None; missed findings added: None; coverage fixes: None (table already tiles lines 1-11 contiguously with correct block ranges).
- Cross-file grep re-verified exactly: definitions src/snowstorm.c:357,539,719,734; calls src/main.c:506,2352,3010, src/network.c:834,2189,2315,2437,2618, internal src/snowstorm.c:364,735; includers src/main.c:63, src/network.c:49, src/snowstorm.c:41; SNOWSTORM_H only at src/snowstorm.h:1-2.
- Remaining unverified: Implementation bodies, dt clamping/provenance, lifecycle guards, threading model, and GL state handling in snowstorm.c/callers were not read (per scope); S1-S4 therefore correctly remain suspected/runtime-dependent, and no build was run.
