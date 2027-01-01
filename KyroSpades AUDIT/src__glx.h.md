# Audit: src/glx.h
- Lines/bytes: 197 lines, 8969 bytes.
- Role: Public interface of the KyroSpades GL abstraction (`glx.c`): version/context globals, current-colour tracking, per-frame GL counters, display-list/VBO objects, shader-program tracking, 2D helpers, opt-in 2D quad batcher, client-array state shadow, and programmable-only default-shader controls. No executable logic except six `static inline` stats increments (78-83); risks are contract/type/documentation defects letting callers silently err.
- Overall risk: **Low-Medium.** Nothing memory-unsafe executes here. Main hazards: self-documented batcher blend blindness (reachable in hud.c), uninitialised-struct create (F7), untyped `void*` upload API, unstated preconditions (zero-init, non-NULL, paired scopes), portability slips. No untrusted input reaches this header directly.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-20 | Licence header | GPL, ByteBit/KyroSpades | OK |
| 21-26 | Guard `GLX_H`, `<stdint.h>`, `<stdbool.h>` | Guard + types | F1, S7 |
| 27-32 | `GLX_PROGRAMMABLE` derivation | Set if `OPENGL_ES`/`OPENGL_CORE` already defined | S8 |
| 33-45 | Version globals, `glx_version_at_least()`, `gles_version` | `glx_version`, `glx_fog`, context major/minor | S5, S7 |
| 46-53 | Colour tracking | `gles_current_color[4]`, set/get, line width, team colour | S2, S5, S7 |
| 54-84 | `glx_frame_stats`, reset/get, inline hooks | Draw/attrib/uniform/upload/bind/state counters | F5, S7 |
| 85-103 | `glx_displaylist` + anonymous type enum | Handles, sizes, format flags, `valid`; NORMAL/ENHANCED/POINTS | F6, F7 |
| 104-108 | `glx_init/deinit`, `glx_shader()` | Lifecycle, shader compile/link | F2, S2 |
| 109-117 | Tracked program state | use/current/uniform-location/delete | F2, S2 |
| 118-120 | Spherical fog toggles | Global fog state | S4 |
| 121-126 | Display-list create/destroy/update/draw | VBO/display-list lifecycle + upload | F6, F7, S2 |
| 127-136 | Explicit attributes, alpha test | Attrib selection; shader/fixed cutout | S4, S5 |
| 137-147 | Draw helpers | vertices_3d, line, quad, ring, gradient quad | F3, S5 |
| 148-162 | Batched 2D quads | Opt-in batcher enable/query/flush | F3, S4 |
| 163-186 | Client-array state shadow | begin/end/invalidate for chunk draws | S4 |
| 187-196 | Programmable-only default shader | Screen quad, program, state/scale/cutoff setters | F2, S5, S6 |
| 197 | `#endif` | Closes guard | OK |

## Confirmed bugs
### [F1] `size_t` used without `<stddef.h>` — Severity: Low; Category: portability; Location: 24-25 vs 88-89, 123, 138
Evidence: includes only `<stdint.h>`/`<stdbool.h>`, yet `size_t size; buffer_size;`, update/draw-vertices params use `size_t`.
Why wrong: neither header must declare `size_t`; builds only because glibc leaks it and/or a project header comes first. Header not self-contained.
Trigger: TU including `glx.h` first on a strict libc; include-order reshuffle.
Effect: compile failure only. Fix: add `#include <stddef.h>`.

### [F2] Program handles signed `int` in producers, `unsigned int` in consumers; failure value undocumented — Severity: Low; Category: type contract; Location: 107, 113-116, 190
Evidence: `int glx_shader(...); int glx_default_shader_program(void);` vs `glx_use_program(unsigned int)`, `unsigned int glx_current_program(void)`, `glx_uniform_location(unsigned int,...)`, `glx_delete_program(unsigned int)`.
Why wrong: GL names are `GLuint`; round-trip via `int` is implementation-defined above `INT_MAX`, and header never states failure return, so new callers can't know the test (implementation returns 0: glx.c:661/670/683/736/743/774; existing callers test `!program`/`<=0`). Grep shows both styles: casts `(GLuint)glx_shader(...)` (lighting.c:645, shadow.c:92, water.c:371), `(unsigned int)glx_default_shader_program()` (lighting.c:602), and raw `int` storage (flashlight_glare.c:91, main.c:894). Failure is 0, so casting callers are safe today; `glx_uniform_location` likewise returns undocumented -1 for zero program/NULL name (glx.c:111-112).
Trigger: new caller guessing a -1 failure test; very large driver name (rare).
Effect: wrong failure test in new code (missing fallback/black pass); sign conversion only above `INT_MAX`.
Fix: producers return `unsigned int`, document "0 on failure" (or a `glx_program` typedef everywhere).

### [F3] Batcher cannot see blend changes; quads flush under wrong blend state — Severity: Medium; Category: GL state/visual; Location: 148-161 (comment 151-153)
Evidence: header admits ordering holds "as long as nothing changes GL state between two quads without drawing (blend toggles are the one state the batcher cannot see)".
Why wrong: toggling blend between opaque panel and translucent overlay is normal UI. Deferred quad draws at flush under the later blend enable/func — wrong transparency/layering. No API guard; blend toggles in other modules needn't know to flush. Concrete in-tree sequence: hud.c:1772-1778 enables blend, draws two alpha quads (0.55/0.85), then `glDisable(GL_BLEND)` with no flush — with batching on, both quads defer and draw unblended at the next flush (hud.c:2276 does flush before restoring blend, so callers are inconsistent). Comment also understates it: any raw state change (depth/scissor/program/matrix) between quads has the same effect, not blend alone.
Trigger: `--perf-2d-batch` + hud.c:1772-1778 sequence above (or any quad/blend-toggle/quad/flush).
Effect: HUD/menu translucency glitches, flag-only. Opt-in/off-by-default (155-157) caps severity.
Fix: route blend changes through a flushing `glx_set_blend()` wrapper, or record blend state per batch run and split on change.

### [F5] Stats byte counter/hook use `unsigned long` (32-bit on Win64 LLP64) — Severity: Low; Category: portability/overflow; Location: 68, 81
Evidence: `unsigned long buffer_bytes;`, `glx_stats_upload(unsigned long bytes){...buffer_bytes+=bytes;}`; sole grep call site casts `size_t` down (glx.c:969).
Why wrong: >4 GiB single upload truncates; per-frame total wraps at 4 GiB on Windows. Other `unsigned int` counters wrap only at unreachable call counts. Only consumer is profiler overlay (57-58).
Trigger: Windows, huge upload/streaming frame, profiler on.
Effect: misleading profiler numbers; may mask upload-bandwidth problems.
Fix: `uint64_t buffer_bytes; glx_stats_upload(size_t)`.

### [F6] `glx_displaylist_update`: four untyped non-const `void*`, undocumented formats — Severity: Low; Category: type safety; Location: 98-102, 121-125
Evidence: `update(x, size_t size, int type, void* color, void* vertex, void* normal, void* texcoord)` — colour-before-vertex order, all pointers interchangeable, none `const`, no format docs. Grep: format depends on `type` (glx.c:910-912 NORMAL vertex=`GL_SHORT`, POINTS/ENHANCED=`GL_FLOAT`), texcoord presence inferred from non-NULL (glx.c:842); type is bare `int` from anonymous enum. Create's `(has_color, has_normal)` bool order (121) also reverses struct field order `has_normal, has_color` (90-91), so transposed bools compile too.
Why wrong: swapping color/vertex, float vertices with NORMAL, wrong texcoord stride all compile cleanly and upload at wrong stride/format, reading past caller's buffer. Non-const forces const-cast at callers.
Trigger: new call site (existing: tesselator.c:258-275, model.c:949-952) transposing args/mismatching type.
Effect: corrupted chunk/model geometry; OOB read during GPU upload (crash; data not read back). No current caller found wrong, hence Low not Medium.
Fix: `const void*`, named `enum glx_displaylist_type` in signatures/struct, document per-type formats + NULL rules; ideally a named-field descriptor struct.

### [F7] Create requires zero-initialised (or live) struct; header never says so — Severity: Medium; Category: uninitialized/contract; Location: 85-96, 121-122
Evidence: no precondition stated; create reads `x->valid` (glx.c:793) and may call destroy before `memset(x,0,...)` (795); destroy guards only on that same flag (819) then deletes `legacy`/`modern` handles (824/827/831). `valid` documented only as "create() succeeded; destroy() clears it" (95). `create` returns void, so failure visible only via public `x->valid` — also undocumented.
Why wrong: garbage-true `valid` in a fresh uninitialised struct passes destroy's guard and deletes garbage GL names. Current callers (chunk.c:1525, map.c:541, model.c:679-680/922-923, water.c:733) may all pass zeroed structs, but the precondition is nowhere in the header.
Trigger: first create() on uninitialised stack/heap struct. Effect: UB / deletion of arbitrary GL names, crash or corruption of unrelated objects.
Fix: document zero-init + check-`valid` + destroy idempotent/on-zeroed-safe, or don't destroy on first create.

## Suspected issues / needs runtime test
### [S2] NULL contract undocumented for display-list `x` / shader strings — Severity: Low (suspected); Category: null deref; Location: 50, 107, 121-125
Evidence: several APIs do guard NULL — `glx_get_current_color` (glx.c:330), `glx_frame_stats_get` (52), `glx_uniform_location` name (111), `glx_draw_vertices_3d` vertices (1480), update buffers (881) — but header states none of it, nor dst's 4-float minimum. Remaining unguarded: display-list create/destroy/update/draw deref `x` immediately (793/819/842/1114) with no NULL check; `glx_shader` NULL vertex/fragment contract unstated (core prepare path tolerates NULL at 666, other paths unverified). In-tree callers pass valid pointers.
Test: NULL shader strings on non-core/ES paths in harness.
Fix: document non-NULL `x`/strings + minimum sizes, or early-return guards.

### [S4] Global-state scopes: nesting/reentrancy contract absent — Severity: Low (suspected); Category: GL state; Location: 118-119, 130-135, 159-161, 183-185
Evidence: client-state begin/end documents invalidation, not nesting, and has no depth counter (begin resets shadow glx.c:1093-1096, end clears trust 1103-1104, so a nested begin/end breaks the outer scope); batcher enable is plain bool (1804-1808, flush on disable only); explicit-attribs/alpha-test/fog are bare toggles, no save/restore. hud.c:2394-2420 manually save/restores batcher — callers already defend against nesting; chunk.c:369-413 pairs must never nest via callback draws.
Test: nest pairs (no counters exist), diff output/state.
Fix: document non-nestable/balanced/flush-restore semantics, or depth counters + save/restore struct.

### [S5] Numeric edges undocumented (alpha threshold, coords, mode) — Severity: Low (suspected); Category: edge cases; Location: 41, 49-52, 135, 138-145, 191-194
Evidence: some edges are guarded in implementation — line width `fmaxf(width,1.0F)` (glx.c:339, NaN maps to 1), ring validates finite coords/radii/angles, `steps>=1`, clamps `steps<=1024` (1604-1615), colour-byte conversion clamps and maps NaN to 0 (1810-1812). Remaining undocumented/unclamped: alpha threshold stored as-is (1458-1460, NaN/out-of-range reaches cutoff uniform), colour floats, quad/line/gradient coords and negative w/h, `draw_vertices_3d` mode (bare unsigned, not GL enum) and count semantics, default-shader float scales, `version_at_least` with negative args (returns true). Callers pass sane values (threshold 0.5F particle.c:578).
Test: fuzz alpha threshold NaN/>1, negative quad w/h, invalid mode.
Fix: document ranges; clamp threshold at boundary.

### [S6] Default-shader API programmable-only, callers use it apparently unconditionally — Severity: Low (suspected); Category: build config; Location: 187-195
Evidence: decls inside `#ifdef GLX_PROGRAMMABLE`; many call sites are guarded (lighting.c:599/607, main.c:1200, sky.c:382 `#ifdef GLX_PROGRAMMABLE`); texture.c:237 (`programmable_emit_quad`) and matrix.c:133-134 show no guard within 4 lines, enclosing guard unverified. If unguarded, legacy build fails compile/link; if guarded, header forces ifdef clutter everywhere.
Test: inspect enclosing guards at texture.c/matrix.c sites; legacy-config build.
Fix: declare unconditionally, stub (0/no-op) in legacy builds.

### [S7] Mutable public globals bypass tracked state; not thread-safe — Severity: Low (suspected); Category: encapsulation/concurrency; Location: 33-36, 44, 48, 77-83, 85-96
Evidence: writable `gles_current_color[4]` lets any TU desync tracked vs actual GL colour (setter also issues GL update); writable `glx_version`/`glx_fog`/`gles_version` with undocumented values (`glx_version` assigned bool glx.c:399/401, name implies number; `gles_version` comment promises 1/2 (43) but window.c:1254 assigns raw `context_major`); extern `glx_stats` + non-atomic inline increments race if draw/overlay ever off-thread; display-list handles/`valid`/`size` public (chunk.c:373 reads `has_texcoord`).
Why suspected: no direct colour writes outside setter (glx.c:307-310) in grep; rendering presumably single-threaded.
Test: grep writes per global; confirm threading model.
Fix: accessors/read-only documentation; rename/document `glx_version`; state single-thread requirement.

### [S8] `GLX_PROGRAMMABLE` decided at first inclusion, locked by guard — Severity: Low (suspected); Category: build fragility; Location: 21-31, 187-195
Evidence: derived from `OPENGL_ES`/`OPENGL_CORE` inside guard `GLX_H`; default-shader decls only `#ifdef GLX_PROGRAMMABLE`.
Why wrong: TU including `glx.h` before config macros are defined permanently loses programmable decls while compiling as programmable — errors far from cause, or silently legacy paths. Manual pre-define (28-30 allowed) exposes decls a legacy build may not link (S6). But no header in src defines `OPENGL_ES`/`OPENGL_CORE` (verification grep: zero `#define`s), so in the current build they must arrive as compiler `-D` flags before any include — trigger unreachable today; only a future header-defined config would bite.
Trigger: future config header defining the macros after a TU included `glx.h`; unity-build reordering.
Effect: build breakage / inconsistent per-TU API view.
Fix: derive in config header, or `#error` if config not yet included; at least document include order.

## Gameplay / physics / feel risks
None directly (no dt/movement/collision). Indirect visual/feel: F3 HUD translucency with batching; S5 alpha-cutout if threshold escapes range; S4 fog/alpha/attrib state leaking between passes; F7 garbage-handle delete on uninitialised create. F5 affects profiler only. (Draw/update type mismatch is guarded: glx.c:1116-1118 warns and returns.)

## Suggestions (not bugs)
- `extern "C"` guards for C++ TUs (no evidence of any yet). Zero risk.
- Project-unique guard (`KYROSPADES_GLX_H`): `GLX_H` generic, filename shadows system `<GL/glx.h>` concept; collision silently empties header.
- `bool` for `glx_fog` and draw-state flags (191).
- Document 2D helpers' implicit state (137-145): current colour/alpha (gradient takes no alpha), blend/texture/program, coordinate space.
- Must-check attributes on `glx_shader`/`glx_uniform_location`/`glx_version_at_least` once F2 documented.
- `glx_get_current_color(float (*dst)[4])` to make size compiler-visible (plain `dst[4]` parameter decays and enforces nothing), or document the 4-float minimum.
- Hot path already fine: inline stats = single increment; uniform-location caching (109-112) good.

## Cross-file checks
One batched grep over `/mnt/data/game_src_audit/src`; matched lines only, no other file read whole.
- glx.c: 51, 59, 94/107/131, 307-338, 365, 389-481, 504-529, 631-658, 773, 791-969, 1001-1256, 1285-1299, 1455-1866 — definitions/formats/state handling as cited.
- Callers: chunk.c:235/259/369-413/1525; map.c:541-626; model.c:364-365/679-680/922-952/963-1131; water.c:366-435/733/1431-1514; tesselator.c:258-275; hud.c:1599/2394-2420/4011; main.c:205-207/553/594/894-1110/1201/2801; lighting.c:533-1505; texture.c:237-245/334; sky.c:383-441; matrix.c:134-143; flashlight_glare.c:91-302; particle.c:578-584; player.c:1460-2148; pie_menu.c:462-506; teamplay_draw.c:43-243; font.c:543/560; camera.c:751; shadow.c:87-414; postprocess.c:72.
- Purpose: check caller reliance (zero-init, type consistency, NULL, nesting, casts, unconditional default-shader use) before confirmed/suspected labelling.

## Coverage statement
Read lines 1-197 entire file (8969 bytes) numbered, one pass; table tiles 1-EOF. Cross-file evidence is grep-matched lines only; verification pass 1 re-grepped glx.c definitions/guards and key callers (see log below), and remaining unverified items are labelled suspected with tests. No build/run performed; legacy/ES/core configs and threading model unverified.

## Verification pass 1
- Source lines re-read: 197; findings checked: 13 (F1-F6, S1-S7); corrections: 14 — (1) coverage ranges extended over blank lines to tile 1-197 contiguously, F3 added to 137-147 row; (2) F2: failure value verified 0 (glx.c:661/670/683/736/743/774), removed -1 bogus-name speculation, added undocumented uniform-location -1; (3) F3: added concrete reachable hud.c:1772-1778 blend sequence and noted non-blend raw state has same effect; (4) F4 downgraded to S8 (no `#define OPENGL_ES/CORE` in src, macros arrive via compiler flags); (5) F6 severity Medium->Low (no wrong caller found) plus create bool-order evidence; (6) S1 promoted to F7 (create reads `x->valid` glx.c:793 before memset, destroy guard 819); (7) S2 narrowed to display-list `x`/shader strings (other NULL guards verified); (8) S3 removed (draw type-mismatch guard glx.c:1116-1118); (9) S4 verified no depth counters (glx.c:1093-1105, 1804-1808); (10) S5 narrowed (line-width/ring/colour-byte guards verified glx.c:339/1604-1615/1810-1812); (11) S6 evidence corrected (lighting/main/sky call sites are `#ifdef`-guarded); (12) S7 evidence corrected (`glx_version` bool assignment, `gles_version` raw context_major); (13) gameplay/coverage statements updated for F7 and removed S3; (14) `dst[4]` suggestion corrected to `(*dst)[4]`.
- False positives removed/downgraded: S3 removed; F4 downgraded to suspected S8. Downgraded also: F6 severity Medium->Low.
- Missed findings added: none as new IDs (bool-order trap folded into F6, uniform-location -1 folded into F2; block-by-block re-scan found no other separable defect).
- Coverage fixes: blank-line gaps closed (ranges now 1-20, 21-26, 27-32, 33-45, 46-53, 54-84, 85-103, 104-108, 109-117, 118-120, 121-126, 127-136, 137-147, 148-162, 163-186, 187-196, 197); ID references updated for F7/S8/removed S3.
- Remaining unverified: enclosing `#ifdef` guards at texture.c:237/matrix.c:133-134 (S6); `glx_shader` NULL-string behaviour on non-core paths (S2); alpha-threshold/quad numeric handling beyond grepped lines (S5); whether all current F7 callers pass zeroed structs; threading model (S7); legacy/ES/core builds not compiled or run.
