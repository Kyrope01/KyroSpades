# Audit: src/flashlight_glare.h

- **Lines/bytes:** 13 lines, 538 bytes.
- **Role:** Public interface for the Flashlight V1 lamp-glare effect (referencing `aosprotocol extensions/flashlight.md`). It declares exactly three operations: capture the scene matrices, render the additive glare with a frame delta, and reset fade state. It contains no types, constants, inline code, or state.
- **Overall risk verdict:** **Low.** 1 confirmed bug (C1, Low, documentation/API-contract only) and 2 suspected issues (S2-S3). The declarations themselves are correct and match the definitions/call sites found by cross-file grep. There is no executable code in this file, so no direct memory, GL, or physics bug can originate here. The residual risk is contractual: the render-timing comment is demonstrably inconsistent with capture/the implementation (C1), and `dt` units plus reset/capture-validity semantics are under-specified (S2-S3), which could mislead a future caller/maintainer into misplaced, missing, or stale glare.

## Block-by-block coverage

| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1 | File comment | Names feature/spec: `Flashlight V1 lamp glare (aosprotocol extensions/flashlight.md)` | OK; see Suggestion 3 |
| 2-4 | Include guard + include | `#ifndef/#define FLASHLIGHT_GLARE_H`, includes `<stdbool.h>` | OK; `stdbool.h` unused by declarations — Suggestion 1 |
| 5 | Blank line | Separation | OK |
| 6-7 | `flashlight_glare_capture(void)` | Comment: capture real scene matrices before viewmodel/HUD work | Declaration OK; frequency/validity contract incomplete — S3 |
| 8-10 | `flashlight_glare_render(float dt)` | Comment: draw additive glare over finished world frame, once per frame, while scene matrices still belong to main camera | Declaration OK; timing wording contradicts capture/implementation — C1; `dt` units/range unstated — S2 |
| 11-12 | `flashlight_glare_reset(void)` | Comment: clear fade state on connection/map changes | Declaration OK; side effects under-stated — S3 |
| 13 | `#endif` | Closes include guard | OK |

## Confirmed bugs

### [C1] (formerly S1) Render-timing comment contradicts capture purpose and implementation — Severity: Low; Category: API contract / documentation
- **Location:** lines 6-10.
- **Evidence:** `/* Capture the real scene matrices for projection before viewmodel/HUD work. */` vs. `/* Draw the additive glare over the finished world frame. Call once per frame while the scene matrices still belong to the main camera. */` Cross-file grep: capture copies live matrices (`matrix_load(glare_view, matrix_view); matrix_load(glare_proj, matrix_projection); glare_valid = true;`, `src/flashlight_glare.c:107-109`), projection uses the captured `glare_view` (`src/flashlight_glare.c:114`), and render only saves the live matrices, replaces them with identity, and restores them (`src/flashlight_glare.c:258-263, 309-310`) — those plus capture are all `matrix_view`/`matrix_projection` occurrences in that file, so render does not need live main-camera matrices. The caller likewise captures at `src/main.c:1206` (comment at 1208-1211: view-model/HUD work will overwrite the live matrices) and renders later at `src/main.c:1770`.
- **Why confirmed:** Line 9's precondition is demonstrably unnecessary and inconsistent with why capture exists; this is a documentation/contract defect only, not a defect in the declarations or current call ordering.
- **Trigger/specific case:** A maintainer trusts line 9 and moves `flashlight_glare_render()` before viewmodel/HUD rendering, or deletes the capture call as dead weight.
- **In-game/runtime effect:** Glare drawn under the viewmodel/HUD instead of over the finished frame; or, if capture is deleted, `glare_valid` is never set true and render's gate (`src/flashlight_glare.c:163`) suppresses glare entirely. Visual only, no crash expected.
- **Suggested fix:** State the real invariant, e.g. "Call once per frame after the world frame is finished; uses matrices saved by `flashlight_glare_capture()`, so live matrices may already belong to viewmodel/HUD."

No executable-code bug was found in this header. Why confident at the declaration level: (a) the include guard is correctly paired (lines 2-3, 13) and the guard macro occurs nowhere else in `src/`; (b) all three prototypes use explicit `(void)` / a named `float dt` parameter, so there is no old-style unspecified-argument hazard; (c) cross-file grep shows definitions with matching signatures — `flashlight_glare_reset(void)`, `flashlight_glare_capture(void)`, `flashlight_glare_render(float dt)` in `src/flashlight_glare.c` — and call sites with matching arity (`flashlight_glare_capture()`, `flashlight_glare_render(dt_float)`, `flashlight_glare_reset()`); (d) the file defines no macros (other than the guard), types, globals, or inline functions, so it cannot itself cause OOB/UAF/leaks, GL state leakage, or frame-rate-dependent behaviour.

## Suspected issues / needs runtime test

### [S2] `dt` units and valid range are undocumented — Severity: Low; Category: API contract / edge cases
- **Location:** line 10.
- **Evidence:** `void flashlight_glare_render(float dt);` with no unit/range note in lines 8-9.
- **Why suspect:** The definition (cross-file snippet, `src/flashlight_glare.c:160-161`) defensively clamps: non-finite or negative `dt` becomes `0`, and `dt > 0.25F` becomes `0.25F`. That implies seconds and a fade integration, but the header never says so. The current caller passes `dt_float`, consistent with that assumption; nothing in the header stops a future caller passing milliseconds or an unclamped hitch delta.
- **Trigger/specific case:** New call site passes `dt` in milliseconds (e.g. `16.7`), or passes `0`/negative/NaN expecting the effect to advance.
- **In-game/runtime effect:** Millisecond input saturates at the 0.25 s clamp every frame, so fade-in/out becomes effectively instant (glare pops rather than fades); NaN/negative input freezes fade progression for that frame. No crash, given the implementation-side clamp.
- **How to test:** Confirm `dt_float`'s unit at its definition in `src/main.c`; in a test build, call render with `dt = 16.7F` vs `0.0167F` and observe fade speed.
- **Suggested fix:** Document on line 8-9: "`dt` is frame time in seconds; non-finite/negative values are treated as 0 and values above 0.25 s are clamped" (matching the implementation), or rename the parameter to `dt_seconds`.

### [S3] Capture frequency, stale-capture reuse, and reset side effects are under-specified — Severity: Low; Category: API contract / stale state
- **Location:** lines 6-12.
- **Evidence:** Capture comment gives no required frequency; reset comment says only `/* Clear fade state on connection/map changes. */`
- **Why suspect:** Cross-file snippets show reset also invalidates the captured matrices (`glare_valid = false`, `src/flashlight_glare.c:102-103`), capture sets validity (`glare_valid = true`, lines 107-109), and render gates on that validity (line 163). The header does not state: capture must be called once per frame before render; that render does not consume/invalidate the capture; what happens if render is called in a frame where capture was skipped (menu, HUD-only, scoped, paused paths); or that reset between capture and render suppresses that frame's glare entirely, not just its fade. Grep shows the only `glare_valid` assignments are `false` in reset (line 103) and `true` in capture (line 109), so a skipped capture would silently reuse the previous frame's projection. Kept suspected because no current caller path that renders without capturing was proven.
- **Trigger/specific case:** A frame path calls render without a preceding capture after camera movement/map change without reset; or a reset is added mid-frame expecting only fade to clear.
- **In-game/runtime effect:** Glare projected from a stale camera (offset/swimming glare for one or more frames) or unexpectedly absent for a frame. Visual only.
- **How to test:** Runtime-test by skipping capture for one frame while turning the camera and by calling reset between capture and render; also audit frame paths for render-without-capture.
- **Suggested fix:** Document the lifecycle in one place, e.g. "capture once per frame before viewmodel/HUD; render once after the world frame (it does not consume the capture, so capture is required every frame); reset clears fade *and* invalidates any captured matrices, so render is a no-op until the next capture" — or change the implementation to consume the capture and document that instead.

## Gameplay / physics / feel risks

No direct gameplay/physics risk: this header declares a purely visual overlay with no collision, movement, or input semantics. The only feel-adjacent risks are visual — glare layering/projection (C1), fade popping or freezing from `dt` misuse (S2), and one-frame stale/missing glare (S3). No dt-dependence bug is present in the header itself; fade integration lives in the implementation file.

## Suggestions (not bugs)

1. **Drop or justify `<stdbool.h>` (line 4).** No declaration uses `bool`. Removing it reduces transitive-include coupling, but first check the four includers (`demo.c`, `flashlight_glare.c`, `main.c`, `network.c`) don't rely on it transitively; if they do, that reliance should move to their own includes. Low effort, tiny compile-time/clarity benefit.
2. **State threading/GL-context expectations.** Render presumably must run on the render thread with a current GL context, whereas capture only copies matrices and sets validity (`src/flashlight_glare.c:107-109`) and reset is called from network/demo paths; the header should state the actual thread affinity of each entry point rather than leaving a future off-thread call to guess. Documentation-only, no behaviour risk.
3. **Make the spec reference durable.** Line 1 cites an external path (`aosprotocol extensions/flashlight.md`) and "V1" with no version/date; if that document moves or is revised, the contract this header implements becomes ambiguous. Pinning a revision or summarising the V1 behaviour in the header is cheap insurance. (Relatedly, the non-prefixed guard name `FLASHLIGHT_GLARE_H` is fine today — grep shows no collision — a project prefix would only matter if third-party headers are added.)
4. **Consider `extern "C"` guards only if C++ inclusion is ever planned.** All current includers are `.c` files, so this is not a present defect; adding the standard `#ifdef __cplusplus` wrapper pre-emptively is harmless but unnecessary churn if the project is C-only by policy.

## Cross-file checks

One batched grep over `/mnt/data/game_src_audit/src` for the three symbols, the guard macro, and the header name; only the snippets below were consulted, no other file was read in full:

- `src/flashlight_glare.c:101-110` — reset/capture definitions; why: verify signature match and reset/capture validity side effects (S3).
- `src/flashlight_glare.c:159-164` — render definition head; why: verify signature, `dt` clamping (S2), and validity gating (S3).
- `src/flashlight_glare.c:34, 103, 109, 114, 258-263, 309-310` — all `glare_valid` assignments, captured-matrix projection, and live-matrix save/identity/restore; why: prove render needs no live main-camera matrices (C1) and does not consume the capture (S3).
- `src/main.c:1204-1211` — capture call site and its matrix-overwrite comment; why: ordering contract (C1).
- `src/main.c:1768-1775` — render call site `flashlight_glare_render(dt_float)` before `hud_active->render_3D()`; why: call ordering and `dt` argument (C1, S2).
- `src/demo.c:646-653`, `src/network.c:830-837, 2184-2191, 2310-2317, 2432-2439, 2613-2620` — reset call sites on seek/connection/map paths; why: confirm reset contract usage matches line 11.
- Includers of `flashlight_glare.h`: `src/demo.c:23`, `src/flashlight_glare.c:17`, `src/main.c:71`, `src/network.c:46`; guard macro `FLASHLIGHT_GLARE_H` occurs only in this header.

## Coverage statement

Read all 13 lines (538 bytes) of `src/flashlight_glare.h` with line numbers; the block table tiles lines 1-13 contiguously with no gaps. Cross-file verification was limited to the grep snippets listed above. Verified by grep that render does not consume the capture and does not read live scene matrices for projection (C1/S3). Not verified: the rest of the `flashlight_glare_render` body beyond the grep hits above, the definition/unit of `dt_float` in `src/main.c` (S2), whether any caller path renders in a frame where capture was skipped (S3), and any runtime/GL behaviour. No coverage of other files is claimed.

## Verification pass 1
- Source lines re-read: 13; findings checked: 7 (0 confirmed and 3 suspected originally, plus 4 suggestions); corrections: (1) promoted S1 to confirmed C1 — grep proves render projects from captured matrices and only saves/identities/restores live matrices (`src/flashlight_glare.c:107-114, 258-263, 309-310`), so line 9's live-main-camera precondition is wrong, and deleting capture would suppress glare via the `glare_valid` gate rather than misproject it; (2) S3 updated — the only `glare_valid` assignments are reset=false/capture=true, so render provably does not consume the capture and stale reuse would occur if capture were skipped (kept suspected: no such caller path proven), and its suggested fix no longer claims render consumes the capture; (3) Suggestion 2 corrected — capture is a matrix copy, not GL-context work, and no threading model was evidenced; (4) verdict/counts, coverage-table, gameplay, cross-file, and coverage-statement references updated for C1 and the newly verified matrix/validity facts.
- False positives removed/downgraded: None.
- Missed findings added: None — re-scanned all 13 lines; no executable code, types, or constants exist in the header, and remaining contract gaps are already covered by C1/S2/S3 and Suggestions 1-4.
- Coverage fixes: No range fixes (table already tiled 1-13 contiguously); only the lines 8-10 finding reference changed S1 to C1.
- Remaining unverified: `dt_float` definition/unit in `src/main.c` (S2); render body beyond the cited grep hits; whether any frame path renders without capture (S3); runtime/GL behaviour.
