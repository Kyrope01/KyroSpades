# Audit: src/tesselator.c
- Lines/bytes: 614 lines, 27105 bytes. Role: CPU-side quad batching for the whole game — growable vertex/color/normal/texcoord arrays (`tesselator_create/clear/free`), quad emission with optional flat-normal generation and quad→triangle expansion, cube-face helpers, and three draw/upload paths (OpenGL core streaming VBO, GLES2 client arrays, legacy fixed-function client arrays) plus upload into `glx_displaylist`. Overall risk verdict: **Moderate**. The hot-path expansion math (triangle order 0,1,2/0,2,3, cube-face winding vs. outward normals) is correct, but the file relies on unenforced invariants — exactly one of `TESSELATE_QUADS`/`TESSELATE_TRIANGLES`, matching `has_texcoord` for UV entry points, create/free lifecycle discipline, valid enum/pointer inputs — and several violations crash or read out of bounds rather than failing cleanly. No Critical/High confirmed in the default-looking configuration; the worst items are build-mode- and caller-contract-dependent.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-30 | License, includes | GPL header; stdlib/string/assert/math; common/config/glx/tesselator headers | OK |
| 31-38 | `vertex_type_size` | int16/float size, 0 for unknown type | F1 (0-size alloc feeds later memcpy) |
| 39-89 | `tesselator_create` | Resets counts/flags, mallocs 128-quad arrays per build mode | F1, F3 |
| 90-93 | `tesselator_clear` | `quad_count = 0` only | OK (sticky normal: S1) |
| 94-115 | `tesselator_free` | Frees 4 arrays, nulls pointers only | F3 |
| 116-250 | `tesselator_draw` | Core VBO upload / GLES2 attribs / legacy client arrays | F1, S2, S3, S4 |
| 251-281 | `tesselator_glx` | Sets `x->has_normal`, uploads count×4 or ×6 to display list | F1 (invalid type = silent no-op), S5 |
| 282-292 | `tesselator_set_color/_set_normal` | Stores current color; stores normal + `normal_explicit=1` | S1 (never cleared) |
| 293-332 | `tesselator_check_space` | Doubles capacity, reallocs arrays when full | F4, S5 |
| 333-344 | `tesselator_emit_color` | Copies 4 colors, or expanded 6 in triangle mode | OK mapping; F2-family null trust |
| 345-381 | `tesselator_flat_normal[_i/_f]` | Cross product of verts 0-2, normalize ×127 to int8 | F5, S6 |
| 382-395 | `tesselator_emit_normals` | Copies/expands 4 normals if `has_normal` | OK mapping |
| 396-419 | `tesselator_addi` | Assert int type, auto-normal, emit color/normal/verts | S5 (assert-only, null inputs) |
| 420-443 | `tesselator_addf` | Float twin of `addi` | S5 |
| 444-452 | `tesselator_addi_simple` | `addi` with current color, explicit-or-auto normal | S1, F3 (uninit color) |
| 453-485 | `tesselator_addi_uv` | Int quad + UVs, explicit-or-auto normal | F2 |
| 486-494 | `tesselator_addf_simple` | Float twin of `addi_simple` | S1, F3 |
| 495-527 | `tesselator_addf_uv` | Float quad + UVs | F2 |
| 528-558 | `tesselator_addi_cube_face_adv/_face` | 6 axis faces, int16 origin+size | F6; winding verified correct for positive sizes |
| 559-585 | `tesselator_addf_cube_face` | 6 axis faces, float origin+size | S6 (negative/zero size), winding OK |
| 586-614 | `tesselator_addf_cube_face_uv` | Float cube face + UV rect | F2 (via `addf_uv`), S6 |

## Confirmed bugs

### [F1] Build-mode invariant unenforced: QUADS buffers read as triangles on core/GLES2; both/neither modes corrupt state — Severity: Medium; Category: OOB read / build config
Location: lines 51-87 (create), 122/161 (core draw), 201 (GLES2 draw), 233-239 (legacy draw), 255-279 (glx).
Evidence: create allocates `quad_space * ... * 4` under `TESSELATE_QUADS` but core draw unconditionally uses `size_t count = (size_t)t->quad_count * 6;` and uploads `vertex_bytes`/`color_bytes`/... from those buffers; GLES2 likewise `glDrawArrays(GL_TRIANGLES, 0, t->quad_count * 6)`. Only the legacy path branches on the mode.
Why wrong: in a `TESSELATE_QUADS` + `OPENGL_CORE` (or GLES≥2) build, every draw uploads/reads 6 vertices per quad from 4-vertex allocations — 50% heap over-read into the VBO, garbage geometry, possible crash. If *both* macros are defined, create/check_space allocate twice (first set leaked, second wins) and legacy draw draws the batch twice (quads then triangles). If *neither* is defined, `t->normals` is never initialized in create (lines 42-49 set the other three pointers but not `normals`), so `tesselator_free` frees an indeterminate pointer and add/draw write through it; also `vertex_type_size` returning 0 for an invalid type (line 35) makes `malloc(0)` buffers that later `memcpy` overflows.
Trigger: any build where the mode macro doesn't match the GL path; invalid `vertex_type` enum cast.
Effect: heap over-read uploaded to GPU / crash / leaked arrays / double-drawn translucent geometry.
Suggested fix: `#if defined(TESSELATE_QUADS) == defined(TESSELATE_TRIANGLES) #error exactly one mode #endif` (and error on QUADS+core/GLES2, or make core/GLES2 expand), initialize `t->normals=NULL; t->color=0;` unconditionally in create, reject unknown `type` (assert + early return with zero capacity that add-paths check).

### [F2] UV entry points memcpy into `texcoords` without checking `has_texcoord` — Severity: Medium; Category: null deref / API contract
Location: lines 471, 478-480 (`tesselator_addi_uv`), 513, 520-522 (`tesselator_addf_uv`), reached also via 586-614.
Evidence: `memcpy(t->texcoords + t->quad_count * 2 * 4, uvs, ...)` with no `has_texcoord`/`texcoords` test, while create leaves `texcoords=NULL` when `has_texcoord==0` (lines 44, 57-60). Contrast `tesselator_emit_normals`, which does guard on `has_normal` (line 383), and draw, which guards on `t->texcoords` (lines 127, 153, 196, 228).
Why wrong: one mismatched create/add pairing is an immediate write to NULL+offset. Cross-file: most `tesselator_create` callers pass `has_texcoord=0` (bloodmarks, camera, duststorm, map, model, particle, sky, snowstorm, water) while UV callers exist in chunk/muzzleflash/particle; correctness depends entirely on each caller pairing them right (chunk's create argument on the line after chunk.c:528 was not visible in the grep window, so a live mismatch is not proven — the missing guard is).
Trigger: `tesselator_create(&t, VERTEX_FLOAT, 0, 0)` then `tesselator_addf_uv(...)` / `addf_cube_face_uv(...)`.
Effect: segfault during meshing/particle spawn.
Suggested fix: `assert(t->has_texcoord && t->texcoords); if(!t->texcoords) return;` at top of both UV functions (or allocate texcoords lazily).

### [F3] Lifecycle state not reset: use-after-`free`, re-`create` leak, uninitialized `color` — Severity: Medium; Category: memory / uninitialized
Location: lines 39-49 (create), 94-114 (free).
Evidence: free nulls pointers but leaves `quad_count`, `quad_space`, `has_normal/has_texcoord`, `normal_explicit`, `vertex_type` untouched; create overwrites pointers without freeing existing ones and never sets `t->color`.
Why wrong: (a) add-after-free: `tesselator_check_space` sees `quad_count < quad_space`, skips realloc, and `emit_color` memcpys into `NULL + quad_count*4`; draw-after-free uploads/points at NULL with `quad_count>0`. (b) create-on-live-tesselator leaks all four arrays — cross-file, muzzleflash.c creates the same globals at 455-456 and again at 733-734, so if the second init runs without an intervening free (free is at 859-860; call order unverified) it leaks per re-init. (c) `addi_simple/addf_simple/add*_uv` before any `tesselator_set_color` emit indeterminate `t->color` for stack-allocated tesselators (zero only by luck for statics).
Trigger: shutdown/re-init ordering, error-path cleanup then reuse, forgotten set_color.
Effect: null-pointer memcpy crash, slow leak on re-init, random-colored geometry.
Suggested fix: in free, also `quad_count=quad_space=0; has_normal=has_texcoord=normal_explicit=0;`; in create, `tesselator_free(t)` first (requires zero-init contract) or document+assert, and set `t->color = 0xFFFFFFFF;`.

### [F4] Capacity growth: signed overflow, zero-capacity trap, single doubling — Severity: Low; Category: overflow / robustness
Location: lines 293-295, and signed offset arithmetic at 335-341, 385-391, 408-414, 432-438, 470-480, 512-522; `t->quad_count * 6` at 201, 238, 271-276.
Evidence: `t->quad_space *= 2;` once per add; offsets computed as `t->quad_count * 3 * 6` in (presumably signed int) arithmetic before pointer addition — overflow at ~119M quads in triangle mode (computed: 2^31/18), and `quad_space` doubling overflows near 2^30.
Why wrong: a zero-initialized-but-never-created tesselator has `quad_space==0`, doubling stays 0, `realloc(p,0)` may return NULL, then emit memcpys out of bounds; a corrupted/restored `quad_count >> quad_space` still overflows after one doubling. Practically memory exhaustion (GBs of arrays) hits first for legitimate use, hence Low.
Trigger: add before create; absurd quad counts from a runaway mesher.
Effect: heap overflow instead of clean OOM.
Suggested fix: `while(t->quad_count >= t->quad_space) t->quad_space = t->quad_space ? t->quad_space*2 : 128;` with a `> INT_MAX/2` bail, and cast offsets to `size_t` (`(size_t)t->quad_count * 18`).

### [F5] Flat-normal generation: Inf/NaN cast is UB, degenerate quads get zero normal — Severity: Low; Category: UB / lighting
Location: lines 345-368.
Evidence: `float length = sqrtf(nx*nx+ny*ny+nz*nz); if(length > 0.000001F){ ix = (int8_t)(nx/length*127.0F); ... }`
Why wrong: NaN length correctly falls through to (0,0,0), but huge float coords (edge ~1e19+) make cross components overflow to Inf, `length` Inf, `nx/length` NaN, and float→int8 conversion of NaN is undefined behavior. Degenerate/collinear/zero-area quads silently get a zero normal, which normalized-byte attribute conversion turns into a zero lighting vector (black face, or NaN if the shader normalizes). Truncation toward zero also biases diagonal normals (0.7071*127=89.8→89).
Trigger: extreme float coordinates (particles/effects far from origin), zero-size cube faces.
Effect: UB (in practice garbage normal), black/unlit faces.
Suggested fix: check `isfinite(length) && length > eps`, clamp components to [-127,127] with `lrintf`, and fall back to a documented axis normal instead of zero.

### [F6] Int16 cube-face arithmetic wraps; invalid face silently dropped — Severity: Low; Category: overflow / silent failure
Location: lines 528-557 (also float twins 559-614 for the no-default part).
Evidence: compound literals like `(int16_t[]){x + sx, y + sy, z + sz, ...}` — `x+sx` is computed in int then converted to int16_t; no `default:` in any of the three face switches.
Why wrong: `x=32760, sx=16` wraps to a large negative coordinate, producing a quad stretched across the map instead of clipping/erroring; an out-of-range `face` enum emits nothing with no signal, so a caller bug looks like missing geometry. Normal map coordinates (≤512) never trigger the wrap, hence Low.
Trigger: adv-face at world border with large span, or enum corruption.
Effect: one giant smeared quad; silently missing face.
Suggested fix: clamp/assert `x+sx` etc. within int16 range in `_adv`, add `default: assert(0); break;` to all three switches.

## Suspected issues / needs runtime test

### [S1] Explicit normal is sticky forever — Severity: Medium (suspected); Category: lighting state
Location: lines 286-291, 446-450, 461-463, 488-492, 503-505; reset only in create (line 48), not in clear (90-92).
Evidence: `normal_explicit` is set by `tesselator_set_normal` and, per cross-file grep, never cleared anywhere outside create; there is no clear-normal API. Once set, every later `*_simple`/`*_uv` quad on that tesselator uses the stale normal instead of the auto flat normal.
Why suspected: known callers set it per-face (water.c:1199-1270 with ±127, model.c:698 KV6 normals ×127 — magnitudes correct), which is safe only if *every* subsequent quad on that tesselator also sets it. A tesselator reused across a clear for a different mesh kind would light everything with the last face's normal.
Test: grep/log per-tesselator sequences mixing set_normal and non-set adds across `tesselator_clear`; visually check water/model-adjacent meshes after remesh. Fix: `tesselator_clear` resets `normal_explicit=0`, and/or add `tesselator_clear_normal()`.

### [S2] GL state not fully restored; stale attribute arrays and static VBO lifetime — Severity: Low (suspected); Category: GL state
Location: lines 121, 131-167 (core), 186-206 (GLES2), 210-247 (legacy).
Evidence: attributes/client-states are disabled only if this draw enabled them; if `with_color==0` / no texcoords / no normals, a previously-enabled attrib 1/2/3 (or GL_COLOR/TEXTURE_COORD/NORMAL_ARRAY) with a stale pointer stays enabled into `glDrawArrays`. The core path also leaves the default shader program bound and keeps `static GLuint stream_vbo` forever — never deleted, and stale if the GL context is destroyed/recreated (name could then alias another buffer). Attribute pointers are written into whatever VAO is currently bound and not restored.
Test: interleave tesselator_draw with another renderer that enables attribs 1-3, draw a colorless tesselator, check for garbage/crash under a debug GL context; recreate context and draw. Fix: unconditionally disable 1/2/3 (and client states) before draw, or save/restore; add a context-reset hook for `stream_vbo`.

### [S3] Core-path texcoord attribute offset can be 2-byte misaligned — Severity: Low (suspected); Category: GL portability
Location: lines 122-157.
Evidence: offsets are packed with no padding: for 1 quad, int-verts+color+normal = 36+24+18 = 78 bytes (≡2 mod 4), float-verts+color+normal = 72+24+18 = 114 (≡2 mod 4); so with normals+texcoords+color and an odd quad count, the float texcoord attribute starts at a 2-mod-4 offset. Some drivers/ANGLE-style layers reject or slow-path misaligned attributes.
Why suspected: no known caller combines has_normal+has_texcoord through `tesselator_draw` (chunk is int+normal+uv but uploads via `tesselator_glx`; smoke/rain/anim are float+uv, no normal → 96/quad, aligned).
Test: core build, draw 1-quad float+normal+uv tesselator with GL debug output. Fix: pad each section to 4 (or 16) bytes.

### [S4] Core path ignores `settings.dynamic_lights`, GLES2 path gates on it — Severity: Low (suspected); Category: inconsistent lighting
Location: lines 159-160 vs 172-174.
Evidence: core passes `t->has_normal` to `glx_default_shader_set_draw_state`, GLES2 passes `t->has_normal && settings.dynamic_lights`; glx display-list draw similarly gates its lighting uniform (glx.c:1223). Either core keeps dynamic lighting on when the user disabled it (perf/visual mismatch), or `set_draw_state` gates internally and the GLES2 argument is redundant — the function body was not consulted.
Test: toggle dynamic_lights off in core vs GLES2 builds over water/model tesselator-drawn geometry and compare. Fix: make both paths pass the same expression.

### [S5] Assert-only input validation; allocation-failure behavior unverified — Severity: Low (suspected); Category: robustness
Location: lines 397, 421, 454, 496 (type asserts); null `coords`/`colors`/`uvs`/`t`/`x` dereferenced throughout (e.g. 335, 408, 254); realloc assigned directly over the old pointer (298-327).
Evidence: with `NDEBUG`, `tesselator_addf` on a VERTEX_INT tesselator memcpys 48-72 bytes/quad into a 24-36 byte/quad buffer — heap overflow. `t->vertices = realloc(t->vertices, ...)` loses the original pointer if realloc fails; whether that matters depends on `CHECK_ALLOCATION_ERROR` (defined common.h:204, body not read) — if it aborts, fine; if it logs/continues, the next emit writes through NULL.
Test: check the macro body and whether release builds define NDEBUG; ASan run with a deliberate type-mismatched add. Fix: runtime type check returning early, temp-pointer realloc pattern.

### [S6] Non-planar quads, negative/zero sizes, UV orientation — Severity: Low (suspected); Category: visual jank
Location: lines 345-368 (normal from verts 0,1,2 only), 528-614 (face helpers).
Evidence: the second triangle (0,2,3) inherits the first triangle's normal, so warped quads (water surface, bent geometry) shade as if planar with a possible visible crease mismatch; negative `sx/sy/sz` flips winding+normal so the face is back-face-culled (invisible from outside) with no warning; per-face UV assignment was not verified against texture orientation on all six faces (mirroring on some faces is plausible by construction).
Test: render a warped quad and a textured cube, inspect shading seams and texture mirroring per face. Fix: document planar/positive-size contract; flip UVs if mirrored.

## Gameplay / physics / feel risks
No physics/collision/dt code here. Visual-feel risks are the lighting ones: stale explicit normals making whole meshes shade from one direction (S1), zero normals on degenerate faces (F5), planar-normal creases on warped quads (S6), dynamic-lights toggle behaving differently per GL backend (S4), and missing/stretched faces from F6. A crash from F2/F3 during chunk remesh or particle spawn would present as a hard freeze/crash mid-game rather than jank.

## Suggestions (not bugs)
- Reserve/grow API (`tesselator_reserve(t, quads)`) so chunk meshing avoids repeated realloc+copy; benefit: fewer copies on remesh hot path, low risk.
- Skip `sqrtf` for axis-aligned quads (dominant-component check) in flat-normal generation; chunk faces are axis-aligned, so this removes a sqrt per face in the mesher. Low risk if the general path is kept.
- Core draw: one `glBufferData` + 4 `glBufferSubData` per draw orphans+reuploads everything; a persistent mapped ring buffer or interleaved layout would cut driver overhead for many small draws (particles/HUD). Medium effort, moderate risk.
- Pad core VBO sections to 16 bytes (also fixes S3) and use a single interleaved stride; minor memory cost.
- `explicit_normals[12]` is fully initialized in `addi_uv/addf_uv` even when not explicit (lines 457-460, 499-502); hoist into the branch. Trivial.
- Round instead of truncate in normal quantization (F5) for marginally more accurate diagonal lighting.

## Cross-file checks
One batched grep over `src/` (excluding tesselator.c), capped output; snippets consulted:
- `tesselator_set_normal` callers: model.c:698 (`kv6_normals[a][*] * 127`), water.c:1199-1270 (±127) — magnitudes correct; `normal_explicit` appears outside this file only as the field declaration tesselator.h:50 → S1.
- `tesselator_create` callers (21 hits): chunk.c:528 (VERTEX_INT, has_normal=`work.snapshot.world_lighting`, texcoord arg on next line not shown), model.c:675/677 (INT,1,0), water.c:732 (FLOAT,has_normals,0), muzzleflash.c:455-456 and 733-734 (same globals created twice), most others (FLOAT,0,0/1) → F2, F3.
- UV callers: chunk.c:1258-1278 (`addi_uv`), muzzleflash.c:304, particle.c:362/479 (`addf_uv`) → F2.
- `glx_displaylist_update` declared glx.h:123 taking `size_t size`; glx.c:881 null-checks vertex/color/normal/texcoord, mitigating glx-after-free; glx.c:1223 gates lighting on `settings.dynamic_lights` → S4. `x->has_normal` is `bool` (glx.h:90), assignment at line 254 fine.
- `CHECK_ALLOCATION_ERROR` defined at common.h:204 — body not read (grep line only) → S5.
- `TESSELATE_QUADS/TRIANGLES` definition site not reached: grep hits capped at 60 within OPENGL_* matches before reaching config/common/tesselator headers, so which mode(s) real builds define is unverified → F1 severity is conditional.
- Arithmetic checked in the same script: core texcoord offsets 78/114 bytes for 1 quad (≡2 mod 4) → S3; signed-offset overflow threshold ~119,304,647 quads → F4.

## Coverage statement
Read all 614 lines (1-614) of src/tesselator.c in one numbered pass; every block in the table above was inspected. Cross-file verification was limited to the single capped grep batch listed above: the bodies of `CHECK_ALLOCATION_ERROR`, `glx_default_shader_set_draw_state`, `glx_displaylist_update`, the `struct tesselator` field types (beyond `has_normal`/`normal_explicit` being int, tesselator.h:46/50), the active `TESSELATE_*`/`OPENGL_*` build configuration, chunk.c's texcoord create argument, and muzzleflash init/free call order could NOT be verified and are flagged as such where they affect a finding. No runtime/GL testing was performed; S1-S6 need the tests described.
