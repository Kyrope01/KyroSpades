# Audit: src/matrix.h
- Lines: 48; bytes: 1709. Role: public interface to the game's global transform state (`matrix_view/model/projection`) and 16 cglm wrapper functions (compose/load/push/pop/project/upload) used pervasively by rendering (e.g. 410 external `matrix_model` occurrences, 100 each for translate/upload, 93 for rotate). It contains no executable code; all risk is contract/type-safety risk. Overall risk: **Low in isolation, Low–Medium as an API** (mainly the S1 shared stack) — prototypes match `matrix.c`, but multiplication order, compose-vs-replace, angle units, stack sharing, and preconditions are nowhere stated, so a plausible-looking call silently produces wrong transforms.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-19 | Blank + GPL license | Copyright 2017-2020 ByteBit / KyroSpades | OK |
| 20-24 | Include guard + `#include <cglm/call.h>` | Guard `MATRIX_H`; pulls cglm types (`mat4`/`vec4`) and call API into every includer | S5, Suggestion 5 |
| 25-28 | `extern mat4 matrix_view/model/projection` | Mutable global view/model/projection matrices | S2, F4 |
| 29-39 | `matrix_multiply/load/rotate/translate/scale3/scale/identity/push/pop/vector` | In-place compose, copy, uniform/per-axis scale, shared-stack save/restore, in-place vector transform | F1, F2, F3, F4, S1 |
| 40-46 | `matrix_ortho/perspective/lookAt/upload/upload_p/pointAt` | Replace-style projection/view setup, GL upload of globals, aim helper | F2, S3, S4 |
| 47-48 | Blank + `#endif` | Closes guard | OK |

## Confirmed bugs
### [F1] `matrix_multiply(m, n)` computes `m = n * m`, opposite the natural reading — Severity: Low (downgraded in verification: no current caller is broken — both external sites, camera.c:761-762, rely on this order); Category: logic/API contract; Location: line 30
Evidence: `void matrix_multiply(mat4 m, mat4 n);` vs implementation `glmc_mat4_mul(n, m, m);` (matrix.c:38-40). Parameter names give no dest/src or order hint.
Why wrong: `multiply(m, n)` reads as `m = m * n`; it is `m = n * m`. Matrix multiplication is non-commutative, so the two differ for any rotate/translate mix. Current callers depend on the reversed order (`camera.c:760-762`: load model, multiply view, multiply projection → P·V·M, correct MVP), so this is a trap for the next caller, not a proven current visual bug — only 2 external call sites exist to get wrong.
Trigger: new code doing `matrix_load(mvp, projection); matrix_multiply(mvp, view); matrix_multiply(mvp, model);` expecting left-to-right composition gets M·V·P.
Effect: geometry transformed by inverse-order MVP — scene smeared/off-screen, picking/culling inconsistent with rendering.
Suggested fix: document in header `/* m = n * m (pre-multiply) */` and rename params `(mat4 dest_inout, mat4 premultiplier)`; do not flip implementation without fixing camera.c:761-762.

### [F2] Compose-vs-replace and degree units are inconsistent and undocumented — Severity: Low (downgraded in verification: degrees and compose-vs-replace match legacy-GL convention and no current caller is proven broken; risk is vs cglm habit); Category: API contract / coordinate error; Location: lines 32-43, 46
Evidence: declarations only; implementation shows `matrix_rotate`/`translate`/`scale*`/`pointAt` compose onto `m` in place, while `matrix_ortho`/`perspective`/`lookAt` overwrite `m` outright (matrix.c:46-64, 92-118), and `matrix_rotate`/`matrix_perspective` take **degrees** (`angle / 180.0F * GLM_PI`, `fovy / 180.0F * GLM_PI`, matrix.c:47,112) — the opposite convention to the cglm functions they wrap.
Why wrong: `glOrtho`/`gluPerspective`-style names suggest compose-onto-current; a caller who pre-transforms then calls `matrix_ortho` silently loses the prior transform. A caller passing radians (cglm habit) gets rotation/FOV 57.3× too small. All sampled callers pass degrees (90.0F, FOV constants), so no current breakage is proven.
Trigger: `matrix_translate(matrix_projection,...); matrix_perspective(matrix_projection, 1.2f /*rad*/, ...)` → translation discarded, ~1.2° FOV.
Effect: wrong FOV/aim/HUD projection; features appear broken with no error.
Suggested fix: header comment block per function: `/* in-place compose, angle in degrees */` vs `/* replaces m, fovy in degrees */`; optionally rename to `matrix_rotate_deg` with a compatibility alias.

### [F3] `matrix_vector` destructively divides by `v[3]`; direction vectors (`w=0`) yield Inf/NaN — Severity: Low; Category: edge case / div-by-zero; Location: line 39
Evidence: `void matrix_vector(mat4 m, vec4 v);` vs matrix.c:84-90 `glmc_mat4_mulv(m, v, v); v[0]/=v[3]; v[1]/=v[3]; v[2]/=v[3];` — `v[3]` itself is left un-normalised.
Why wrong: header does not state `v` is mutated, that a perspective divide happens, or that `w != 0` is required. The most natural non-point input, a direction with `w=0`, divides by zero; re-applying the function to its own output divides again by the stale `w`.
Trigger: `vec4 dir = {0,0,-1,0}; matrix_vector(matrix_model, dir);` → Inf/NaN components. Verified in pass 1: all 6 external call sites (map.c:577,589, muzzleflash.c:712,716, player.c:2641,2643) pass a `vec4` with `w=1` and `matrix_model`, so no current trigger — latent API edge only.
Effect: NaN position/aim for that entity; NaN can poison downstream AABB/culling tests (all comparisons false).
Suggested fix: document `/* v mutated; requires v[3] != 0 after transform; not for w=0 directions */`, or guard `if (v[3] != 0.0F)` and set `v[3] = 1.0F` after dividing in matrix.c.

### [F4] Array parameters decay, so size/type checking is absent (`vec3` accepted where `vec4` required) — Severity: Low; Category: memory safety / type safety; Location: lines 26-46, esp. 39
Evidence: every parameter is bare `mat4`/`vec4`; in C these adjust to pointers (`vec4` → `float*`, identical to `vec3` → `float*`; `mat4` → `float (*)[4]`, identical to a `float[2][4]` short buffer).
Why wrong: `matrix_vector(m, some_vec3)` compiles cleanly and the implementation reads/writes `v[3]` (matrix.c:85-89) — one float past a 3-float buffer. Likewise a short `float[2][4]` buffer passed as `mat4` is read/written as 16 floats with no warning (a plain `float*`/`float[16]` at least warns). No `const` on pure sources either (`matrix_load`/`multiply`/`push` source, line 30-31, 37), so const matrices cannot be passed warning-free and accidental source mutation is not caught. Verified in pass 1: no `const mat4/vec4/vec3` and no `vec3` argument to `matrix_vector` exists in `src/` today — latent, not current.
Trigger: any future call with a `vec3` direction/position.
Effect: OOB read/write, stack/heap corruption depending on the buffer.
Suggested fix: document required extents; consider `float v[static 4]` (warning only where the size is known) or wrapper structs if the codebase tolerates the churn — note `vec4 (*m)[4]`-style parameters would break every call site's syntax (`&m` required), so they are not drop-in; add `const` where cglm signatures permit (wrappers may need casts internally).

## Suspected issues / needs runtime test
### [S1] Push/pop use one shared depth-8 stack, not a per-matrix stack — Severity: Medium (suspected); Category: state corruption; Location: lines 37-38
Evidence: `matrix_push(mat4 m)` implies `m`'s own stack, but matrix.c:33-36,66-82 has a single `matrix_stack[8]` + index for all matrices; overflow/underflow call `log_fatal(...)` then `return`. 55 push / 57 pop external sites, including triple pushes (duststorm.c:758-760 pushes projection, view, model).
Why suspected: if `log_fatal` does not exit, a failed push leaves the matching pop to restore the *wrong* matrix (e.g. model popped into projection) and every later pop is off by one; if nesting ever exceeds 8 in a render path (chunk/model/HUD/shadow), same result. Pass 1 verified `log_fatal` does **not** exit: it is a macro to `log_log(LOG_FATAL, ...)` (log.h:33; log.c:81) and log.c contains no `exit`/`abort`, so the wrong-matrix restore mechanism is proven if overflow/underflow occurs; only max real nesting / whether depth 8 is ever exceeded remains unverified.
Test: instrument `matrix_stack_index` high-water mark over a full frame incl. HUD/shadow/tools; force 9 nested pushes and observe.
Fix sketch: expose `MATRIX_STACK_DEPTH` and the shared/LIFO contract in the header; make push/pop return `int` success.

### [S2] Globals are zero-initialised, not identity; no init contract — Severity: Low (suspected); Category: uninitialised state; Location: lines 26-28
Evidence: definitions `mat4 matrix_view;` etc. (matrix.c:29-31) are zero matrices; header declares no `matrix_init` and does not state who must set identity/projection before first `matrix_upload()`.
Trigger/effect: any draw/upload before view/model/projection are set collapses all vertices to origin (zero MVP) — invisible frame/geometry rather than a crash. Whether such a path exists (first frame, resize, error path) was not verified.
Test: log/assert at first `matrix_upload()` that diagonal entries are non-zero; check startup/resize ordering in main.
Fix sketch: initialise to identity in matrix.c or document required setup order in header.

### [S3] `matrix_upload`/`matrix_upload_p` ordering and GL state side effects differ by backend, undocumented — Severity: Low (suspected); Category: GL state; Location: lines 44-45
Evidence: on programmable path `matrix_upload_p()` is a no-op and projection only takes effect at next `matrix_upload()` (matrix.c:157-166); on fixed-function path it loads projection immediately and leaves `GL_MATRIX_MODE = GL_PROJECTION`, while `matrix_upload()` leaves `GL_MODELVIEW` (matrix.c:150-154,168-171). Neither is stated in the header; both return `void` (no failure signal if a uniform is missing — `glUniform*` with loc -1 is silently ignored; the no-program case is handled, as `matrix_upload()` auto-binds the default shader, matrix.c:131-134). On GLES < 2 the programmable branch falls through to the fixed-function path in both functions.
Trigger/effect: changing projection then drawing after only `matrix_upload_p()` renders with stale projection on programmable builds; code assuming matrix mode is restored mis-loads later fixed-function matrices.
Test: on each backend, change projection, call only `matrix_upload_p()`, draw; check `glGetIntegerv(GL_MATRIX_MODE)` after both calls.
Fix sketch: document `/* upload_p: fixed-function only; programmable: call matrix_upload() after changing projection */`.

### [S4] Degenerate inputs to lookAt/perspective/ortho/rotate have no stated domain; `lookAt` doubles silently narrow to float — Severity: Low (suspected); Category: NaN/Inf propagation; Location: lines 32, 40-43, 46
Evidence: no preconditions stated; implementation forwards to `glmc_ortho/perspective/lookat/rotate` (matrix.c:46-48,107-118), and `matrix_lookAt`'s `double` eye/center/up are packed into `vec3` (float) compound literals (matrix.c:117), discarding the precision the signature advertises.
Trigger: `aspect` from width/height with height 0 (hud.c:1834, verified: float division, so Inf aspect, or NaN if width is also 0 — Inf aspect alone mainly zeroes the x-scale rather than NaN-ing the matrix), `fovy` 0/180, `zNear<=0` or `>=zFar`, `left==right`, eye==center, up parallel to view dir (looking straight up/down), zero rotation axis. Expected result is Inf/NaN matrix entries, which then poison the globals and every subsequent upload until reset; cglm internals were not in-tree to confirm. `matrix_pointAt` (line 46; matrix.c:92-105) guards a zero direction (`if(l)`) so that case composes a 0° rotation, but `asin(dy)` after normalisation can receive `dy` a rounding-ulp above 1 for a near-pure-Y direction, yielding a NaN rotation.
Test: unit-call each with degenerate values and scan result for non-finite entries; in game, minimise window / look fully vertical.
Fix sketch: document valid domains; clamp aspect/fovy at call sites or in wrappers; change `lookAt` params to `float` or comment the narrowing.

### [S5] No `extern "C"` guard for C++ includers — Severity: Low (suspected); Category: portability; Location: lines 21-48
Evidence: plain declarations, no `#ifdef __cplusplus`. Pass 1 verified there are no `.cpp`/`.cc`/`.cxx`/`.hpp` files at all under `src/`, so no current C++ includer exists; whether cglm's own header handles its side remains unverified.
Trigger/effect: first `.cpp` includer gets mangled references and link errors for all 16 functions/globals.
Test: compile a one-line C++ TU including matrix.h and linking against matrix.o.
Fix sketch: wrap declarations in the usual `extern "C" { ... }` guards (zero cost in C).

## Gameplay / physics / feel risks
No physics in this file. Rendering-feel risk is via F1/F2 (MVP order, FOV/rotation units → wrong view), F3 (NaN aim/position), S1 (wrong matrix restored → displaced models/HUD), and S4 (vertical look / resize degenerates → NaN view). Cross-referenced only; not duplicated.

## Suggestions (not bugs)
1. Add a 10-line contract comment (order, compose vs replace, degrees, shared stack depth, upload ordering). Benefit: removes F1/F2/S1/S3 traps. Risk/effort: none/trivial.
2. Rename `matrix_scale3(m, s)` (uniform, 1 value) vs `matrix_scale(m, sx, sy, sz)` (3 values) — the `3` currently marks the wrong one; add `matrix_scale_uniform` alias. Benefit: fewer wrong calls. Risk: churn; keep old name as alias.
3. Make push/pop and upload return status (`int`) instead of `void`. Benefit: overflow/no-program becomes handleable. Risk: call-site warnings if `[[nodiscard]]`-style checking added; otherwise low.
4. Initialise the three globals to identity (or add `matrix_init()`). Benefit: S2 class eliminated. Risk: could mask a missing-setup bug during development; low.
5. Include only `<cglm/types.h>` here instead of `<cglm/call.h>` if includers don't rely on transitive `glmc_*` declarations. Benefit: compile time, less namespace pollution across ~hundreds of includers. Risk: breakage where includers implicitly use cglm; needs a build test.
6. Consistent naming (`matrix_lookAt`/`pointAt` camelCase vs snake_case elsewhere; `nearv/farv` correctly avoids `near`/`far` macros — keep). Benefit: readability. Risk: rename churn; alias if done.

## Cross-file checks
- `src/matrix.c:29-172` (definitions): verified all 16 prototypes and 3 globals match in name/type/order; `matrix_upload()`/`matrix_upload_p()` defined with `()` (matrix.c:120,157) — compatible only because this header's `(void)` prototype is in scope; basis for F1-F3, S1-S4.
- External usage occurrence counts/samples across `src/**.{c,h}` (pass-1 recount; no C++ files exist): matrix_model 410, translate 100, upload 100, rotate 93, identity 64, view 74, pop 57, projection 56, push 55, pointAt 22, scale3 12, load 11, lookAt 8, ortho 8, scale 7, vector 6, perspective 4, multiply 2. Samples: camera.c:720-762 (push/identity/pop, MVP order), cameracontroller.c:226,516,823 (lookAt), duststorm.c:717-794 (triple push/pop, ortho), hud.c:863,1834,2501 (perspective/ortho, aspect division), grenade.c:293,309 (rotate/pointAt degrees), map.c:577,589, muzzleflash.c:712,716, player.c:2641,2643 (vector).
- Guard/linkage check: no other file uses `MATRIX_H`; no `extern "C"` + matrix combination found; no in-tree `typedef ... mat4` (type comes from cglm).

## Coverage statement
Read all 48 lines (1-48) of src/matrix.h plus the cross-file snippets listed above. Not verified: cglm `call.h` internals (degenerate-input behaviour in S4, aliasing guarantees for e.g. `matrix_multiply(m, m)`), actual push nesting depth (S1; `log_fatal` non-exit now verified), startup initialisation order (S2), and runtime/GL behaviour on either backend (S3); S5 is future-proofing only (no C++ files under `src/`). No other files were read in full.

## Verification pass 1
- Source lines re-read: 48; findings checked: 9 (F1-F4, S1-S5; plus 6 suggestions, all retained); corrections: 11 — (1) header occurrence counts (model 410, rotate 93) and verdict Low–Medium; (2) coverage-table ID mapping (removed contradictory OK on 20-24 row, added F4 to 25-28 row); (3) F1 severity Medium→Low; (4) F2 severity Medium→Low; (5) F3 verified all 6 call sites pass w=1 vec4 + matrix_model, no current trigger; (6) F4 mat4 decay type, const wording, no current const/vec3 use, and fix caveats (static-4 warning-only, (*m)[4] not drop-in); (7) S1 log_fatal verified non-exiting (log.h:33, log.c:81, no exit/abort in log.c), mechanism proven, trigger still suspected; (8) S3 no-program case auto-binds default shader (matrix.c:131-134), GLES<2 fallthrough noted; (9) S4 extended to pointAt asin(dy) rounding edge (zero direction is guarded) and Inf-aspect claim softened, location += line 46; (10) S5 verified zero C++ files under src/; (11) cross-file occurrence recount model 410 / view 74 (was 401/58).
- False positives removed/downgraded: none removed; F1 and F2 facts verified correct (matrix.c:39 glmc_mat4_mul(n,m,m), camera.c:760-762; degrees matrix.c:47,112) but severity downgraded Medium→Low as no current caller is broken.
- Missed findings added: none as new IDs (pointAt asin edge folded into S4; block-by-block re-scan of license/guard/globals/compose/project/upload found no other reachable bug in this declaration-only header).
- Coverage fixes: ranges already tiled 1-48 contiguously with correct block names; only the ID-mapping fixes in correction (2).
- Remaining unverified: cglm call.h internals (degenerate inputs, matrix_multiply(m,m) aliasing), actual push/pop nesting depth vs 8, startup initialisation order (S2), runtime/GL behaviour per backend (S3), and sampled callers beyond multiply/load/vector/perspective rechecked here.
