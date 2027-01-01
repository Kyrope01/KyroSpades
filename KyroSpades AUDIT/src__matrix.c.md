# Audit: src/matrix.c
- Lines/bytes: 172 lines, 4237 bytes.
- Role: Thin cglm wrapper owning the global `matrix_view/model/projection`, a shared 8-deep save/restore stack, degree-based rotate/translate/scale/point-at helpers, and the bridge that uploads MVP/model either as shader uniforms (`u_MVP`/`u_Model`, programmable/ES2/Core) or via legacy fixed-function `glMatrixMode` stacks. Almost every renderer (~118 `matrix_upload*` call sites found) depends on its conventions, so small contract traps here have frame-wide visual effects.
- Overall risk verdict: **Medium.** No memory unsafety in-file (bounds-checked stack, no allocation), and the core math ordering (MVP = P·V·M, pointAt for +X-forward models) is correct. Risk is in failure/edge behaviour: stack overflow/underflow silently desynchronises save/restore, `matrix_upload_p()` is a no-op on programmable paths, shader-failure makes upload silently do nothing, and several helpers turn degenerate inputs (w=0, vertical/huge direction, zero aspect) into Inf/NaN matrices with no guard or log.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-19 | License header | GPL/KyroSpades banner | OK |
| 20-27 | Includes | `math/stdlib/string`, `common.h`, `matrix.h`, `glx.h` | OK; unused includes → Suggestions |
| 28-36 | Globals + stack storage | Zero-initialised view/model/projection; `matrix_stack[8]`, `matrix_stack_index=0` | S8, Suggestions (non-static stack) |
| 37-44 | `matrix_multiply`, `matrix_load` | `m = n·m` (pre-multiply); `m = copy(n)` | OK, undocumented order → Suggestions |
| 45-64 | `matrix_rotate/translate/scale3/scale/identity` | Degree→radian rotate; in-place cglm ops | S3/S4 (zero axis, NaN) |
| 65-82 | `matrix_push`, `matrix_pop` | Bounds-checked shared LIFO stack | F1, S1 |
| 83-90 | `matrix_vector` | `v = m·v`, then divide xyz by w | F2 |
| 91-105 | `matrix_pointAt` | Normalise dir; yaw about Y then pitch about Z (maps +X to dir) | F3 |
| 106-118 | `matrix_ortho/perspective/lookAt` | Direct cglm forwards; lookAt takes doubles | S3, S5 |
| 119-155 | `matrix_upload` | Programmable: auto-bind default shader if none, upload `u_MVP`+`u_Model`, return. Legacy: MODELVIEW = view·model | F6, S2, S6 |
| 156-172 | `matrix_upload_p` | Programmable: return (projection baked into MVP). Legacy: PROJECTION = projection | F4, F5, S6 |

## Confirmed bugs

### [F1] Stack overflow/underflow logs but continues, desynchronising all outer save/restores — Severity: Medium; Category: error handling / state corruption; Location: lines 66-82
Evidence: `if(matrix_stack_index >= MATRIX_STACK_DEPTH) { log_fatal("Matrix stack overflow!"); return; }` and symmetrically underflow `return;` leaving `m` untouched. `log_fatal` does not itself exit: it is a macro for `log_log(LOG_FATAL,...)` (log.h:33), log.c contains no `exit`/`abort`, and callers in chunk.c:171-172, glx.c:413-414, map.c:737-738, common.h:206-207 all add `exit(1)` after it; matrix.c does not.
Why wrong: A dropped push is not paired with a dropped pop. The matching `matrix_pop` pops the previous (outer) entry — and because one stack is shared for model/view/projection (e.g. duststorm.c:758-760 pushes projection, view, model), it can pop a *view* matrix into *model* or vice versa. Every outer pop is then shifted by one, ending in an underflow that leaves a stale matrix in place.
Trigger: Nesting depth 9 (see S1), or any unbalanced pop.
Effect: Whole-frame (potentially persistent, if projection/view are the victims) wrong transform: scene/HUD stretched, mirrored between passes, or vanished; only a log line hints why.
Suggested fix: Make failure unrecoverable-or-harmless: either `log_fatal(...); exit(1);` matching house style, or return `bool` and require callers to skip the pop; better, size the stack generously (e.g. 32) *and* track a per-push poison marker so a failed push's pop is a no-op. Add a debug high-water-mark assert.

### [F2] `matrix_vector` divides by w unchecked and never resets w to 1 — Severity: Low; Category: div-by-zero / API contract; Location: lines 84-90
Evidence: `glmc_mat4_mulv(m, v, v); v[0] /= v[3]; v[1] /= v[3]; v[2] /= v[3];`
Why wrong: w==0 (direction vector, or a projection-like/degenerate matrix) yields Inf/NaN xyz; near-zero w yields huge coordinates. After the divide, `v[3]` still holds the old w, so the result is not a normalised homogeneous point — re-transforming or re-dividing it is wrong.
Trigger: `matrix_vector(projection_like, {x,y,z,0})`, or any matrix whose last row makes w≈0. Current callers found (map.c:577/589, muzzleflash.c:712/716, player.c:2641/2643) pass affine `matrix_model` with w=1, so w stays 1 and this is latent.
Effect: Particles/muzzle positions become Inf/NaN (invisible, or NaN propagating into physics-adjacent code) instead of a detectable failure.
Suggested fix: `if(fabsf(v[3]) > 1e-6F) { v[0]/=v[3]; ... } v[3] = 1.0F;` and document w==0 behaviour.

### [F3] `matrix_pointAt` overflows/underflows for large/tiny directions; vertical/zero direction is a yaw singularity — Severity: Low; Category: numeric edge / gameplay feel; Location: lines 92-105
Evidence: `float l = sqrt(dx*dx + dy*dy + dz*dz); if(l) { dx/=l; ... } float rx = -atan2(dz, dx)...; if(dy) { float ry = asin(dy)...; }` (no clamp on `asin` argument).
Why wrong: (a) For |components| ≳1.8e19 the squares overflow float to Inf, `l=Inf`, normalised components become 0, `atan2(0,0)=0` — yaw snaps to 0 regardless of true direction (verified arithmetically: (2e19)² = Inf in float32). (a2) Symmetrically, tiny components (~1e-25) square-underflow to 0, so `l==0`, normalisation is skipped and `asin(dy)`≈0 — pitch is lost (e.g. (1e-25,1e-25,0) should pitch 45°); an exactly zero direction likewise gets yaw 0/no pitch, i.e. silently treated as facing +X. (b) `asin(dy)` is unclamped; float rounding of `dy/l` to slightly >1 would give NaN pitch (no concrete counterexample found in spot checks — that sub-case is suspected). (c) For exactly vertical dir (dx=dz=0, dy=±1) yaw is `atan2(0,0)=0`, while approaching vertical from different azimuths gives different yaw limits, and `asin` slope →∞ near dy=±1 amplifies orientation noise.
Trigger: (a) non-unit huge direction input; (c) player/grenade/particle looking straight up/down — real callers: player.c:1567/1612, grenade.c:309, particle.c:513 pass orientation vectors.
Effect: (a) wrong facing; (c) head/weapon model yaw snap/jitter at vertical aim. The base math is otherwise correct: Ry(rx)·Rz(ry) maps +X exactly onto the normalised direction.
Suggested fix: scale by max component (or use `hypotf(hypotf(dx,dy),dz)`) before squaring; clamp `dy` to [-1,1] before `asin`; if horizontal length is ~0, keep a caller-supplied/last yaw instead of 0.

### [F4] `matrix_upload_p()` silently does nothing on programmable paths, so projection-only updates go stale — Severity: Low; Category: silently-not-working feature / GL state; Location: lines 157-166
Evidence: Programmable branch: `/* Projection is baked into MVP by matrix_upload(); nothing to do here */ return;`
Why wrong: The function name/legacy semantics promise "upload projection now". On ES2/Core/desktop-programmable, a caller that changes `matrix_projection` and calls only `matrix_upload_p()` changes nothing on the GPU until some later `matrix_upload()` happens to run. hud.c:862-866 does exactly this sequence (identity+perspective+identity view, then `matrix_upload_p()`), relying on later uploads before tool-model draws; any draw inserted between would use the previous pass's MVP. No current stale draw was found: hud.c:2503's ortho+`matrix_upload_p()` is likewise followed by `matrix_upload()` at 2533 before `kv6_render` at 2534 (as at 892-893), hence Low (API trap) rather than Medium.
Trigger: Projection change + `matrix_upload_p()` + draw without intervening `matrix_upload()` — an easy mistake for future code, invisible in testing on legacy builds where it works.
Effect: Wrong FOV/aspect/ortho for a pass (stretched HUD, wrong sky/dust overlay), platform-dependent.
Suggested fix: In the programmable branch, call `matrix_upload()` instead of returning (it recomputes MVP from current projection); keep the comment. Cost is one extra MVP multiply per projection change. Note this inherits `matrix_upload()`'s auto-bind-default-shader side effect (S2) if no program is bound.

### [F5] Legacy `matrix_upload_p()` leaves `GL_MATRIX_MODE` set to PROJECTION — Severity: Low; Category: GL state not restored; Location: lines 168-171 (cf. 150-154)
Evidence: `glMatrixMode(GL_PROJECTION); glLoadMatrixf((float*)matrix_projection);` with no restore; `matrix_upload()` similarly leaves MODELVIEW selected.
Why wrong: No other file calls `glMatrixMode` (0 hits outside matrix.c), so correctness depends on the unwritten rule "the next matrix-mutating GL call is always `matrix_upload()`". Any legacy `glTranslatef/glRotatef/glLoadIdentity` between `matrix_upload_p()` and `matrix_upload()` would corrupt the projection stack instead of modelview.
Trigger: e.g. flashlight_glare.c:264-265 calls `matrix_upload(); matrix_upload_p();` then draws — safe only if the draw path issues no immediate-mode matrix ops.
Effect: Corrupted projection for subsequent draws on fixed-function builds.
Suggested fix: End `matrix_upload_p()` with `glMatrixMode(GL_MODELVIEW);` to restore the mode `matrix_upload()` establishes as the resting state.

### [F6] Programmable `matrix_upload()` silently uploads nothing if no shader program is available, blocking the legacy fallback — Severity: Medium; Category: ignored error / GL state; Location: lines 130-148
Evidence: `prog = glx_current_program(); if(!prog) { glx_use_default_shader(); prog = glx_default_shader_program(); } if(prog) { ...upload... } return;`
Why wrong: If the default shader failed to compile, `prog` stays 0 and the function returns having uploaded nothing, with no log — on every call. glx.c:488-492 shows this state is reachable and deliberately non-fatal on non-Core builds (`log_error("Programmable default shader compilation failed")`, only Core exits), i.e. exactly the desktop-compat case where falling through to the legacy fixed-function path below could still render. The unconditional `return` prevents that.
Trigger: Default-shader compile failure on a programmable-but-compat desktop/ES build.
Effect: Geometry drawn with whatever stale/zero MVP the bound (or no) program has — typically invisible scene — with no diagnostic from this layer.
Suggested fix: `if(!prog) { log_error once; /* fall through to legacy path where available */ }` — restructure so the programmable branch only returns after a successful upload, and on ES2 (no legacy) log once that rendering is degraded.

## Suspected issues / needs runtime test

### [S1] Depth-8 stack may be reachable by nesting — Severity: Medium (suspected); Category: capacity; Location: line 33
112 `matrix_push/pop` call sites; single passes already nest 3 deep (duststorm.c:758-760) or 2+ (main.c:1235-1236 sky), and renders nest inside renders (player→kv6, chunk mirrors chunk.c:214-215). Whether real nesting exceeds 8 was not provable statically. Test: instrument `matrix_stack_index` high-water mark over a full match incl. HUD/sky/dust/flashlight passes; if >6, raise depth before F1 bites.

### [S2] Auto-binding the default shader leaks program state; uploading before binding a custom shader leaves it with stale/zero MVP — Severity: Medium (suspected); Category: GL state / ordering; Location: lines 132-145
If `prog==0`, upload binds the default shader and leaves it bound (comment says intentional for HUD/frame-start). Callers that save/restore program themselves exist (camera.c:716-718, flashlight_glare.c:276), so an unexpected bind can fight their bookkeeping. Conversely, upload only writes uniforms on the *currently* bound program: bind-custom-shader-after-upload leaves that shader's `u_MVP/u_Model` at their previous (initially zero-matrix) values. Test: grep-audit draw sequences around custom shaders (lighting.c:263-264 has u_MVP/u_Model; flare shader apparently does not) and run a GL state trace for one frame.

### [S3] No validation in ortho/perspective/lookAt/rotate: degenerate parameters produce Inf/NaN matrices silently — Severity: Low (suspected); Category: edge cases; Location: lines 46-48, 107-118
`left==right`, `bottom==top`, `near==far`, `aspect==0/Inf` (hud.c:864 divides by `settings.window_height` — 0 when minimised gives Inf aspect), `fovy` 0/≥180 or from untrusted config, `eye==center`, up parallel to view dir, zero rotate axis: all forwarded to cglm, which will divide by ~0. Resulting NaN projection/view persists until next identity. Test: minimise/resize-to-zero-height, set extreme FOV in config, look exactly along up vector (cameracontroller.c lookAt sites) and check for one-frame NaN poisoning.

### [S4] NaN/Inf inputs propagate and can poison the shared globals — Severity: Low (suspected); Category: untrusted input; Location: whole file
No helper sanitises inputs. A NaN orientation (e.g. from network player state) through `matrix_pointAt` (NaN `l` is truthy, so it divides) or `matrix_rotate` makes `matrix_model` NaN; if that matrix is then pushed, the poisoned copy is restored later. Usually identity-per-draw limits blast radius. Test: inject NaN orientation for a remote player and observe whether only that model vanishes.

### [S5] `matrix_lookAt` double parameters are narrowed to float before the eye→center subtraction — Severity: Low (suspected); Category: precision; Location: lines 115-118
`(vec3){eyex,...}` truncates doubles to float; cglm then subtracts two large near-equal floats. At map scale (~512, float spacing ≈3e-5) error is negligible, but a far spectator/camera (1e5+) would get visible direction jitter — the double API suggests someone cared. Fix sketch: compute center-eye and up in double, normalise, then build basis. Test: place camera at 1e5 offset, measure view-direction error vs current code.

### [S6] ES path trusts `gles_version` being set before first upload — Severity: Low (suspected); Category: init order; Location: lines 122-148, 159-166
`gles_version` defaults 0 (glx.c:58) and is set in window.c:1254. If any `matrix_upload*` ran before that on an ES2 context, it would fall through to legacy `glMatrixMode` calls that don't exist in GLES2 (stub-dependent behaviour). No such early call was found; verify init order once. Note the config itself is sound: common.h:55-56/glx.h:27-30 force `GLX_PROGRAMMABLE` for ES/Core, so "Core without programmable = no-op upload" is not reachable.

### [S7] `u_Model` used as normal matrix distorts lighting under non-uniform scale — Severity: Low (suspected); Category: rendering correctness; Location: lines 143-145
Default/lighting shaders compute `normalize((u_Model * vec4(a_Normal,0)).xyz)` (glx.c:219, lighting.c:274). With non-uniform `matrix_scale` (or mirrored chunk wraps) normals skew; no inverse-transpose is uploaded. Test: render a non-uniformly scaled model and compare lighting vs a normal-matrix build.

### [S8] Globals are zero matrices, not identity, until first explicit set — Severity: Low (suspected); Category: uninitialised state; Location: lines 29-31
Any upload/draw before the first identity/perspective/lookAt collapses geometry to the origin/clip. Callers sampled do set identity first (hud, duststorm, flashlight), but there is no `matrix_init()` guaranteeing it. Test: GL trace of first frame incl. loading screen.

## Gameplay / physics / feel risks
No physics here; feel risks are visual: vertical-aim model yaw snap/jitter (F3c), stale-projection HUD/tool-model FOV on programmable builds (F4), frame-wide transform corruption if the stack desyncs (F1/S1), invisible scene on shader-compile failure (F6), and possible far-camera jitter (S5). None affect hit registration, which does not consume these matrices as far as sampled callers show.

## Suggestions (not bugs)
1. Document contracts in matrix.h: `matrix_multiply(m,n)` is `m=n·m` (pre-multiply; camera.c:760-762 relies on it to build P·V·M), `matrix_load(dst,src)`, pointAt assumes +X-forward and a shared LIFO stack where pops must mirror pushes across model/view/projection. Benefit: prevents the most likely future misuse; risk: none.
2. Make `matrix_stack`/`matrix_stack_index` `static` (no extern in matrix.h, no external references found) to prevent symbol collision/external mutation. Risk: none found.
3. Cache uniform locations per program instead of two `glx_uniform_location` hash lookups per upload (glx.c:107ff. appears to cache by hash; glx.c:167/431 already caches `loc_u_MVP` for the default shader but matrix.c doesn't use it). Upload is per-object hot path (~118 call sites). Benefit: CPU per draw; risk: cache invalidation on program relink.
4. Skip redundant uploads: dirty-flag MVP/model (many uploads repeat identical matrices within a pass). Benefit as above; risk: stale-uniform bugs if flagging is wrong — do only with S2 audit.
5. Use `sqrtf/atan2f/asinf` and `angle * (GLM_PI/180.0F)` in pointAt/rotate/perspective instead of double math + division. Benefit: minor hot-path cost, consistent float rounding; risk: negligible numeric change.
6. Debug-build parameter asserts in ortho/perspective/lookAt/rotate (finite, non-degenerate) per S3/S4. Benefit: catches config/resize bugs at source; risk: assert must not fire on legit mirrored/negative-scale uses.
7. Remove unused `<stdlib.h>`/`<string.h>` includes (nothing in-file uses them currently — keep `<stdlib.h>` if the F1 `exit(1)` fix is adopted; may be transitively relied on via matrix.h — check before removing). Benefit: hygiene/compile time.
8. Consider raising `MATRIX_STACK_DEPTH` to 16-32 (cost: 64 B/entry) as cheap insurance alongside the F1 fix, sized from S1's measured high-water mark.

## Cross-file checks
- matrix.h (full, 48 lines): API surface; stack not extern; multiply/load order undocumented.
- common.h:55-57, glx.h:27-44: ES/Core ⇒ GLX_PROGRAMMABLE; `gles_version` declaration — used to rule out no-op-upload config and frame S6.
- glx.c:58 (gles_version=0), 103-110 (current program / uniform-location hash cache), 167-175+201-221+431-439 (cached locs, default shader u_MVP/u_Model usage), 488-492 (default-shader failure non-fatal off Core — F6), 1142-1145, 2098-2130 (upload call patterns): program/uniform contracts.
- log_fatal call sites chunk.c:168-189, glx.c:410-423, map.c:734-739, common.h:204-208: `exit(1)` after log_fatal ⇒ it returns (F1).
- Call-site samples: camera.c:715-762 (program save/restore, multiply order), duststorm.c:716-798 (3-deep push, upload_p+upload), flashlight_glare.c:106-109/257-313 (load order, upload ordering), hud.c:861-1005 (upload_p-only sequence F4, aspect division S3), chunk.c:213-231, grenade.c:266-323, map.c:576-590, muzzleflash.c:711-717, particle.c:512-514, player.c:570-572/1566-1733 (pointAt/vector inputs), cameracontroller.c:225-227/515-517/822-981 (lookAt inputs), lighting.c:178-285 (u_MVP/u_Model in custom shader), main.c:397-453/1234-1236 (push nesting). Caller counts: upload* ~118, push/pop 112, vector/pointAt/multiply/load 45 hits; glMatrixMode elsewhere: 0.
- Arithmetic spot checks: float32 (2e19)²=Inf (F3a); vertical pointAt gives rx=0, ry=90° (F3c); no `dy/l>1` counterexample in sampled values (asin sub-case left suspected).

## Coverage statement
Read all 172 lines of src/matrix.c (single numbered dump) and audited every block above; cross-file evidence limited to the greps listed (no other file read whole). Not verified: cglm internals (aliasing/in-place guarantees of glmc_* , zero-axis rotate, degenerate ortho/perspective/lookAt exact outputs), `glx_uniform_location` cache correctness, actual max stack nesting, init order vs `gles_version`, and any runtime/GL behaviour — S1-S8 need the stated runtime tests.

## Verification pass 1
- Source lines re-read: 172; findings checked: 14 (F1-F6, S1-S8); corrections: (1) caller counts 121/114 corrected to ~118 upload* / 112 push-pop external call sites (header declarations, definitions and a comment had been counted); (2) F2 caller list completed with player.c:2641/2643; (3) F1 `log_fatal` evidence strengthened from inference to log.h:33 macro + no exit/abort in log.c, and removed from unverified list; (4) F3 extended with missed tiny-direction square-underflow and zero-direction sub-cases; (5) F4 severity downgraded Medium→Low with hud.c:2503/2533-2534 evidence that current callers upload before drawing, plus auto-bind caveat on its fix; (6) Suggestion 7 caveat to keep <stdlib.h> if F1 exit fix adopted.
- False positives removed/downgraded: none removed; F4 severity downgraded (above), retained as confirmed API trap.
- Missed findings added: none as new IDs; missed tiny/zero-direction sub-case added to existing F3 (same mechanism/fix, not a duplicate finding).
- Coverage fixes: none — table tiles 1-172 contiguously (blank separator lines included in the following block) and block contents match source.
- Remaining unverified: cglm internals/aliasing and degenerate-input outputs, actual matrix-stack high-water mark (S1), runtime/GL behaviour (S2/S6-S8), and asin(dy)>1 sub-case of F3 (2M random float32 dy with dx=dz=0 produced no counterexample, so it stays suspected within F3).
