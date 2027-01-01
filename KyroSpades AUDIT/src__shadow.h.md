# Audit: src/shadow.h

- **Size:** 29 lines, 1155 bytes.
- **Role:** Public API contract for directional terrain shadows: Core-renderer GPU depth-map lifecycle (`shadow_init`/`shadow_deinit`/`shadow_gpu_supported`), the baked-into-vertex-colours fallback query (`shadow_baked_enabled`), cached depth-map rendering/invalidation (`shadow_render`/`shadow_invalidate`), and binding the shadow map into a shader program (`shadow_apply_program`/`shadow_finish_program`). Declarations and comments only — no executable code, types, macros (beyond the include guard), or constants.
- **Overall risk verdict:** Low in-file risk (nothing to crash here; signatures match both implementation branches and all callers found). The real exposure is contract underspecification: return-value meaning, call ordering vs. chunk meshing, render-before-apply/pre-init safety, thread/GL-context affinity, lifecycle idempotency, and apply/finish pairing are all undocumented, and each maps to a plausible visual-corruption or state-leak failure. No confirmed runtime bug is attributable to this header alone.

## Block-by-block coverage

| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1–2 | File comment | States scope: directional terrain shadows for strict OpenGL Core; legacy/GLES/unavailable-GPU paths keep baked block shadows. | OK; framing for S1, S2 |
| 3–6 | Include guard + `<stdbool.h>` | `SHADOW_H` guard (verified unique in `src/`); provides `bool` for the three boolean APIs. No `extern "C"` wrapper. | OK for current all-C includers; Suggestion 2 |
| 7–12 | Lifecycle declarations | `shadow_init` (returns `bool`), `shadow_deinit`, `shadow_gpu_supported`; comment promises no-op API on unsupported renderers. Return meaning, idempotency, context/thread requirements unstated. | S1, S3, S5; Suggestion 4 |
| 13–17 | `shadow_baked_enabled` | Comment: true when meshing must bake shadows; Core falls back to baking whenever the live path is unavailable, incl. forward terrain lighting disabled. No ordering/remesh obligation stated. | S2, S3 |
| 18–22 | `shadow_render` / `shadow_invalidate` | Render terrain into sun depth map when cached coverage is stale; geometry changes must invalidate. Thread-safety of invalidation unstated. | S3, S6 |
| 23–27 | `shadow_apply_program` / `shadow_finish_program` | Bind/unbind shared shadow map, upload shader contract; comment promises caller's active texture unit and unit-3 binding are preserved. Pairing/nesting/invalid-program rules unstated; program handle typed `unsigned int`, not `GLuint`. | S4, S6 |
| 28–29 | Blank line + `#endif` | Closes guard. | OK |

## Confirmed bugs

None found in this file. Confidence basis: the header contains only declarations/comments; a symbol grep across `src/` shows every declaration has matching definitions in both branches of `shadow.c` (Core: lines 73, 179, 206, 210, 218, 220, 382, 426; stub: lines 437–444) with identical signatures, and all call sites (`main.c:1229,1965,2359`, `chunk.c:115,1568`, `hud.c:8223`, `lighting.c:1491,1498`, `water.c:1452,1513`) are type-compatible with these prototypes. The include guard `SHADOW_H` occurs nowhere else in `src/`. All issues below are contract gaps whose runtime impact depends on implementation/caller behaviour not fully visible from this header, hence Suspected rather than Confirmed.

## Suspected issues / needs runtime test

### [S1] `shadow_init` return value is undocumented and its only caller ignores it — Severity: Low; Category: ignored error / contract ambiguity
- Location: lines 8–12.
- Evidence: `bool shadow_init(void);` with comment only about no-op API on unsupported renderers. Cross-file: sole caller is `main.c:1965: shadow_init();` (return discarded); `shadow_gpu_supported` (line 12) has no caller anywhere in `src/` (only its two definitions in `shadow.c:206,439` and this declaration).
- Why wrong: It is unspecified whether `true` means "GPU path live", "init succeeded (including deliberate no-op)", or "supported". If a partial allocation failure returns `false` while internal state still claims the live path, `shadow_baked_enabled` might not fall back and shadows silently vanish; conversely if the bool is purely informational, the dead `shadow_gpu_supported` API invites future callers to gate on the wrong signal. The design intent (comment lines 14–16: baked fallback whenever live path unavailable) suggests ignoring the return is intended, but the header never says so.
- Trigger: Core renderer where depth-map FBO/texture allocation fails (low VRAM, context limits) at startup.
- Runtime effect: Either correct silent baked fallback (fine) or no directional shadows / HUD-vs-world disagreement (`hud.c:8223` also consults `shadow_baked_enabled`).
- Test: Force allocation failure (e.g. oversized shadow map via settings/debug hook) and check baked fallback engages and chunks remesh.
- Suggested fix: Document: "`true` iff live GPU path active; callers may ignore — failure automatically selects baked fallback" (or the true semantics), and either use or remove `shadow_gpu_supported`.

### [S2] Baked-vs-live mode is sampled at mesh time, but no ordering/remesh obligation is documented — Severity: Medium; Category: stale state / silently wrong feature
- Location: lines 14–17 (and 19–22).
- Evidence: `bool shadow_baked_enabled(void);` — "True when chunk meshing must bake directional shadows into vertex colours." Cross-file: sampled during meshing at `chunk.c:115: out->baked_shadows = shadow_baked_enabled();`.
- Why wrong: Any change in the return value after chunks are meshed — init completing/failing after first meshes, toggling forward terrain lighting, shadow quality/intensity settings (the stub at `shadow.c:440` reads `settings.shadow_quality && settings.shadow_intensity > 0.0F`) — leaves existing chunks baked while new chunks are live (double-darkened terrain where both apply) or vice versa (missing shadows). `shadow_invalidate` (line 22) is documented only as depth-cache invalidation, not as a baked-mode remesh trigger, so a caller following this header exactly can still produce the inconsistency.
- Trigger: Toggle shadow/lighting settings in-game, or first chunk meshes racing ahead of `shadow_init` in `main.c`.
- Runtime effect: Patchwork terrain: adjacent chunks with baked-only, live-only, both, or no directional shadow; seams at chunk borders.
- Test: Load world, toggle shadow quality and forward lighting off/on, inspect already-loaded chunks without moving; also delay/force init failure after spawn chunks mesh.
- Suggested fix: Document "must be queried only after `shadow_init`; any change in result requires remeshing all chunks" and ideally expose a generation counter so meshing can detect mode flips.

### [S3] Thread-safety and GL-context affinity are unspecified for every entry point — Severity: Medium; Category: data race / GL state
- Location: lines 10–27 (whole API).
- Evidence: No threading note anywhere. Cross-file: `shadow_baked_enabled` is called from chunk meshing (`chunk.c:115`), `shadow_invalidate` from `chunk.c:1568`, and its Core definition is a plain flag write (`shadow.c:218: void shadow_invalidate(void) { shadow_dirty = true; }`); `shadow_render` is called from `main.c:1229`, `shadow_apply/finish_program` from `lighting.c`/`water.c` draw code.
- Why wrong: If chunk meshing/invalidation runs on worker threads (common in voxel engines; not verifiable from this header), a non-atomic `shadow_dirty` write races the render thread's read/clear in `shadow_render` — a C11 data race (UB, if benign-looking on x86) that can lose an invalidation, leaving stale shadows after terrain edits. Likewise nothing states that init/deinit/render/apply must run on the thread owning a current GL context, or that deinit must precede context destruction.
- Trigger: Block edit on a meshing worker concurrent with `shadow_render`; context teardown/recreate (window/fullscreen switch) calling deinit on the wrong side of context loss.
- Runtime effect: Intermittent stale shadow map (ghost shadows of removed blocks / missing shadows of placed blocks), or GL errors/crash on context recreation.
- Test: ThreadSanitizer build with rapid block edits; audit which thread executes `chunk.c:115,1568`. Toggle fullscreen repeatedly and watch for GL errors.
- Suggested fix: State per-function threading contract in the header; make the dirty flag `_Atomic bool` (or otherwise synchronised) if cross-thread invalidation is intended.

### [S4] `shadow_apply_program`/`shadow_finish_program` pairing, nesting, and invalid-handle rules are unspecified — Severity: Medium; Category: GL/resource state not restored
- Location: lines 24–27.
- Evidence: "Calls are scoped and preserve the caller's active texture unit and unit-3 binding." `void shadow_apply_program(unsigned int program);` / `void shadow_finish_program(void);` Cross-file: `lighting.c:1491`→`1498` (tight pair) but `water.c:1452`→`1513` (~60 lines apart, room for early returns); both callers cast (`lighting.c:1491`: `(unsigned int)world_program`; `water.c:1452`: `(unsigned int)water_program`).
- Why wrong: The API is two free functions, not a scoped construct, so the "scoped" promise relies entirely on caller discipline. Undocumented: finish-without-apply, double-apply (does the second overwrite the saved unit-3 binding, so finish restores the shadow map instead of the caller's texture?), nested apply for two programs, and `program == 0`/invalid handle behaviour. The `unsigned int` type (avoiding a GL include) plus caller casts mean a signed `-1` "no program" sentinel would silently become `4294967295` rather than being rejected by type. Unit 3 is hard-coded in the comment but no constant is exported, so other systems cannot discover the reserved unit from this header.
- Trigger: Early return/error path between apply and finish in `water.c`; future nested use; program creation failure passed through.
- Runtime effect: Leaked texture-unit/binding state corrupting subsequent terrain/water shading (wrong texture sampled, shadow map sampled as colour), or uniforms uploaded to a bogus program (GL error, shadows off).
- Test: Grep/audit all paths between `water.c:1452` and `1513` for returns; debug-assert pairing depth in the implementation; call apply twice then finish once and inspect unit-3 binding.
- Suggested fix: Document "exactly one finish per apply, no nesting, program must be a valid linked program (0 = no-op)" as applicable; export `#define SHADOW_TEXTURE_UNIT 3`; consider a debug pairing counter.

### [S5] Lifecycle idempotency and re-initialisation are unspecified — Severity: Low; Category: lifecycle contract
- Location: lines 10–12.
- Evidence: `bool shadow_init(void); void shadow_deinit(void);` with no pre/postconditions. Cross-file: `shadow_deinit` is called from many error paths inside `shadow.c` (lines 75, 100, 108, 117, 131, 156, 170) as well as `main.c:2359`, suggesting it is intended to be safe on partially-initialised state — but the header never promises that, nor that double-init, deinit-without-init, or init-after-deinit (settings-driven quality change, context recreation) are safe.
- Trigger: A future caller adding init on quality change or deinit on shutdown after failed init, relying on assumed idempotency.
- Runtime effect: Double-free of GL objects (deleting a recycled handle belonging to another system) or leaked depth map, depending on implementation details invisible here.
- Test: Call deinit twice / init–deinit–init under a GL debug context and check for errors and handle reuse issues.
- Suggested fix: One line each: "Safe to call when uninitialised/partially initialised; re-init after deinit supported" (or the true constraints).

### [S6] Render-before-apply ordering and pre-init/post-deinit safety of render/apply are unspecified — Severity: Low; Category: lifecycle / ordering contract
- Location: lines 19–27 (with lifecycle lines 10–11).
- Evidence: `shadow_render` is described only as rendering "when its cached coverage is stale" and `shadow_apply_program` only as binding "the shared shadow map"; neither states it must follow `shadow_init`/`shadow_render`, nor that it is a safe no-op before init, before the first render, or after `shadow_deinit`. Cross-file: render and apply are separate call sites (`main.c:1229` vs. `lighting.c:1491`, `water.c:1452`), so ordering is caller-enforced, not encoded in the API.
- Why wrong: S5 covers init/deinit idempotency and S4 covers apply/finish pairing, but a caller following only this header cannot tell whether apply-before-first-render binds an empty/stale map, whether render/apply after deinit touches released GL objects, or whether the implementation guards these cases (the unsupported-renderer no-op promise at lines 8–9 does not cover an uninitialised Core renderer).
- Trigger: First frame drawing terrain/water before `shadow_render`, a settings/context path deinitialising shadows while draw code still applies them, or reordering render after the forward pass.
- Runtime effect: Missing/stale shadows for a frame or permanently, GL errors, or sampling a released/recycled texture, depending on implementation guards invisible from this header.
- Test: In a Core build, call apply before init, before first render, and after deinit under a GL debug context; also swap render/apply order for one frame and inspect shadows and unit-3 state.
- Suggested fix: Document the required per-frame order (`init` once, then `render` before any `apply`) and state explicitly whether render/apply/invalidate are safe no-ops when uninitialised or after deinit.

## Gameplay / physics / feel risks

No physics, input, or simulation surface in this header. Visual-feel risks only, via cross-reference: chunk-border shadow seams / double-darkening or missing shadows when baked/live mode flips without remesh (S2); ghost or missing block shadows from a lost invalidation (S3); corrupted texture state making terrain/water shade wrongly after a missed finish (S4); stale/uninitialised-map shading if apply precedes render/init (S6). All are cosmetic-but-obvious in a voxel game where shadows are a primary depth cue.

## Suggestions (not bugs)

1. **Document the full contract in-header** (return meanings, ordering vs. meshing, threading, pairing, idempotency — S1–S6). Benefit: prevents the exact misuse classes above as callers multiply. Effort: comment-only, near-zero risk.
2. **Add `extern "C"` guards** for C++ includers. All six current includers are `.c` files (`chunk.c`, `hud.c`, `lighting.c`, `main.c`, `shadow.c`, `water.c`), so this is portability insurance only; trivial, no downside.
3. **Export the reserved texture unit** as a named constant instead of only mentioning "unit-3" in prose (line 25), so other renderers can avoid/assert against it. Low effort.
4. **Remove or use `shadow_gpu_supported`** (line 12): currently dead API with zero callers, which misleads readers about how capability is meant to be queried. If kept for diagnostics, say so.
5. **Project-prefixed include guard** (e.g. `GAME_SHADOW_H`): `SHADOW_H` is verified unique in-tree today but is a plausible collision name for vendored/future headers. Cosmetic; churn cost only.
6. **Generation counter for baked mode** (e.g. `unsigned shadow_baked_generation(void)`) so chunk meshing can cheaply detect mode flips and self-invalidate, hardening S2 beyond documentation. Small implementation + caller change.

## Cross-file checks

One batched grep over `/mnt/data/game_src_audit/src` (recursive) for all eight symbols plus `shadow.h` and the `SHADOW_H` guard; only matching lines were inspected, no other file was read in full:

- `shadow.c` definition lines 73, 75, 100, 108, 117, 131, 156, 170, 179, 206, 210, 218, 220, 382, 384, 426 and stub lines 437–444 — verified signature match for both branches and the plain-flag invalidation (S3, S5).
- `main.c:77` (include), `1229` (`shadow_render`), `1965` (`shadow_init`, return ignored — S1), `2359` (`shadow_deinit`).
- `chunk.c:42` (include), `92` (field comment naming `shadow_baked_enabled`), `115` (`shadow_baked_enabled` sampled at mesh time — S2), `1568` (`shadow_invalidate` — S3).
- `hud.c:61` (include), `8223` (`shadow_baked_enabled` in HUD condition — S1).
- `lighting.c:24` (include), `1491,1498` (tight apply/finish pair — S4).
- `water.c:34` (include), `1452,1513` (wide apply/finish span — S4).
- `shadow_gpu_supported`: no callers anywhere (S1, Suggestion 4). `SHADOW_H`: occurs only in this file.

## Coverage statement

Read all 29 lines (1155 bytes) of `src/shadow.h` from numbered output; block table tiles lines 1–29 contiguously. Cross-file evidence is limited to the grep hit lines listed above. Could NOT verify: implementation bodies in `shadow.c` (allocation-failure behaviour, saved-state handling in apply/finish, deinit tolerance), which threads execute the `chunk.c` call sites, whether any path between `water.c:1452` and `1513` returns early, actual GL handle types behind the caller casts, and runtime behaviour on any renderer. Findings depending on those are labelled Suspected with tests rather than asserted.

## Verification pass 1
- Source lines re-read: 29; findings checked: 5 suspected (0 confirmed; 6 suggestions also checked); corrections: (1) clarified `chunk.c:92` is a field comment, not a `shadow_baked_enabled` call/sample (the sample is `chunk.c:115`); (2) corrected S4 cast evidence to name both handles (`world_program` in lighting.c, `water_program` in water.c); plus consistency updates (verdict, coverage tags, gameplay, Suggestion 1 range) for added S6; false positives removed/downgraded: none; missed findings added: S6 (render-before-apply ordering and pre-init/post-deinit safety of render/apply unspecified, Low, Suspected); coverage fixes: none needed — table already tiles 1-29 contiguously with matching block ranges; only S6 tags added to rows 18-22 and 23-27; remaining unverified: implementation bodies in shadow.c (allocation-failure, apply/finish saved-state, deinit/pre-init guards), threads executing chunk.c call sites, early returns between water.c:1452 and 1513, and runtime behaviour on any renderer — hence S1-S6 remain Suspected, none promoted or downgraded.
