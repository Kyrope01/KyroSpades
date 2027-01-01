# Audit: src/water.h
- Lines/bytes: 58 lines, 2093 bytes. Role: public API for the dedicated water surface/wave pass — lifecycle (`water_init`/`water_deinit`), capability/state predicates, map-change invalidation, reflection and render passes, two benchmark diagnostics, and the shared `WATER_LEVEL` constant that also governs terrain-mesh omission of underwater blocks. Declaration-only header; all logic lives in `water.c`.
- Overall risk verdict: **Low.** Self-contained, correct prototypes, no inline code, no types beyond `bool`/`size_t`. No memory/crash surface in this file itself. The real risks are contract gaps: several `bool` results and the threading/GL-context/lifecycle ordering rules are undocumented, in an API whose misuse produces missing terrain/water geometry rather than a compile error.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1–18 | License banner | GPL-3.0 notice | OK |
| 19–21 | Include guard open | `#ifndef WATER_H` / `#define WATER_H` | OK; generic name, see Suggestions G1 |
| 22–24 | Includes | `<stdbool.h>`, `<stddef.h>` — exactly covers `bool` and `size_t` used below | OK, self-contained |
| 25–26 | `WATER_LEVEL 1.0F` | Water surface height; also used tree-wide as integer cell index via `(int)WATER_LEVEL` | Value exact/correct; invariant undocumented, S2 |
| 27–36 | Lifecycle + invalidation decls | `water_init`/`water_deinit` (strict-Core shader + CPU reflection worker, legacy/GLES fallback), `water_gpu_supported`, `water_invalidate` (whole-map), `water_map_changed` (single edit) | F1 (undocumented returns), S1 (ordering/threads) |
| 37–43 | `water_surface_enabled`, `water_shader_active` | Former well documented: terrain omits `y < WATER_LEVEL` only where pass draws replacement (air at `WATER_LEVEL`), camera-independent, chunk-worker-safe. Latter uncommented | F1, S3 |
| 44–45 | `water_reflection_pass` | Reflection pass entry point, no comment | S1 |
| 46–50 | `water_snapshot_ready` | Diagnostic: full reflection sweep published for current map revision; headless-benchmark use | S4 |
| 51–56 | `water_render`, `water_last_quad_count` | Main water draw; diagnostic quad count of last mesh rebuild (`size_t`) | S1, S4 |
| 57–58 | Guard close | Blank + `#endif` (no trailing comment) | OK |

## Confirmed bugs
### [F1] Three of four `bool` results have no documented meaning, and the one checked-nowhere result is `water_init` — Severity: Low; Category: API contract / ignored error
- Location: lines 30, 32, 43 (contrast the thorough comment at 38–41 for `water_surface_enabled`).
- Evidence: `bool water_init(void);` … `bool water_gpu_supported(void);` … `bool water_shader_active(void);` — no comment on any of them; the 28–29 comment describes *what* init sets up, not what its return value means.
- Why wrong: `true` from `water_init` could mean "strict-Core shader active", "any water path (incl. legacy fallback) ready", or "worker started"; `water_gpu_supported` vs `water_shader_active` vs `water_surface_enabled` are three near-synonymous predicates with only one defined. A caller cannot tell which predicate gates terrain omission (only `water_surface_enabled` does, per 38–40) or whether init failure needs action. Cross-file grep confirms the consequence: the sole caller ignores the result — `main.c:1966: water_init();`.
- Trigger/specific case: strict-Core init fails on a driver; because the return is ignored and its semantics undefined, nobody can distinguish "fell back to legacy, fine" from "no water pass, but terrain still omitting underwater blocks" without reading `water.c`.
- In-game/runtime effect: potentially silent missing/double-drawn water or invisible underwater floors on exactly the marginal-GPU machines the fallback exists for; at minimum, future callers will pick the wrong predicate.
- Suggested fix: document each return in the header, e.g. `/* true if any water path is usable (shader or legacy); false => water_surface_enabled() stays false and terrain keeps underwater blocks. */`, similarly one line each for `water_gpu_supported` (capability probe, callable pre-init?) and `water_shader_active` (strict shader actually in use, *not* the terrain-omission gate); then log/check at `main.c:1966`.

## Suspected issues / needs runtime test
### [S1] Threading, GL-context, and lifecycle ordering rules stated for only one function — Severity: Medium if violated; Category: concurrency / GL state / lifecycle (suspected)
- Location: lines 30–31, 34–36, 41–45, 52. Evidence: only `water_surface_enabled` is declared "safe to read on chunk worker threads" (41); nothing says whether `water_invalidate`/`water_map_changed` may be called from map-edit/worker threads, whether `water_reflection_pass`/`water_render` require a current GL context and a prior successful `water_init`, their required relative order, or whether init/deinit are idempotent / render-after-deinit is safe.
- Why suspect: the API explicitly involves a "CPU reflection worker" (28–29) and cached topology (33), so cross-thread and use-after-deinit hazards plausibly exist; callers found by grep (`main.c:486` render, `main.c:1281` reflection, `main.c:1966/2346` init/deinit, `map.c:913/1069` change/invalidate) cannot be judged against an unstated contract. Wrong reflection/render order would give one-frame-stale reflections.
- How to test: read `water.c` bodies for locking/context assumptions (other auditor's file); runtime: call render/invalidate before init and after deinit under ASan/TSan, swap reflection/render order and check for stale reflection, double-init/deinit.
- Suggested fix: one contract comment block: owning thread, GL-context requirement, call order (reflection before render?), pre-init/post-deinit behaviour, idempotency.

### [S2] `WATER_LEVEL` is simultaneously a float height and an integer cell index, with the integrality invariant nowhere stated — Severity: Low; Category: fragile constant / off-by-one (suspected)
- Location: line 26, relied on at 39–40. Evidence: `#define WATER_LEVEL 1.0F`; grep shows `(int)WATER_LEVEL` used as a cell Y in `chunk.c:494`, `map.c:273`, `aimtrainer.c:90/351`, `particle.c:945/971`, `water.c:524/611/627/856/1020`, while `(float)y < WATER_LEVEL` (`chunk.c:493`, `map.c:272`) and `WATER_LEVEL + 0.008F` (`water.c:1400`) use it as a height.
- Why suspect: current value is exact and consistent (integer `y<1.0` ⇔ `y<=0`; air test at cell 1). But retuning to e.g. `0.5F`/`1.5F` would silently truncate every cell test to a different cell than the drawn surface, desyncing terrain omission, splash/particle tests, and the surface — holes or a floating/buried water plane, no compile error. `WATER_LEVEL <= 0` would also break `water.c:611` loop bounds assumptions.
- How to test: grep-audit any future change; runtime not needed for current value.
- Suggested fix: split constants or pin the invariant: `#define WATER_CELL_Y 1` + `_Static_assert(WATER_LEVEL == (float)WATER_CELL_Y, "...")`, and comment "must remain a positive integer value; used as both height and cell index".

### [S3] `water_shader_active` may be a pure alias of `water_surface_enabled`, contradicting the legacy-path story — Severity: Low; Category: misleading predicate (suspected)
- Location: line 43 vs 28–29, 38–42. Evidence: grep hit `water.c:502: bool water_shader_active(void) {` followed by `water.c:503: return water_surface_enabled();`; its only callers are internal (`water.c:890`, `water.c:1344`).
- Why suspect: if the body is exactly that one return, "shader active" is true even on the legacy/GLES path where no strict-Core shader exists, and the two names invite divergent future edits. If instead line 503 is one branch of a larger body, the header still fails to say how it differs from `water_surface_enabled` (see F1). Either way the distinction is unverifiable from this header.
- How to test: inspect `water.c:489–510` (definitions of both predicates); on a legacy-path run, log both values per frame.
- Suggested fix: document the difference, or delete/rename one predicate if they are intentionally identical.

### [S4] Benchmark diagnostics have no in-tree caller and unspecified pre-first-use/thread semantics — Severity: Low; Category: dead/underspecified API (suspected)
- Location: lines 47–50, 54–56. Evidence: comments say "Used by the headless benchmark" / "The headless benchmark prints it", but grep of all of `src/` finds only declaration + definition for `water_snapshot_ready` (`water.c:498`), `water_last_quad_count` (`water.c:1339`), and likewise `water_gpu_supported` (`water.c:441`) — no caller. (Benchmark may live outside `src/`; not searched.)
- Why suspect: either dead code kept alive by the header, or an external consumer depends on unstated semantics: `water_last_quad_count` before any rebuild (0?), and whether either diagnostic is safe to poll from a non-render thread while a rebuild publishes (torn/stale `size_t` read is benign on most ABIs but the "last" value could mix revisions).
- How to test: search the whole repo (not just `src/`) for the three symbols; if truly unused, they are removal candidates.
- Suggested fix: note the external consumer in the comment, or move diagnostics to an internal header; state initial value and thread-safety.

### [S5] `water_surface_enabled()` may be called per-voxel on a hot path — Severity: Low; Category: hot-path performance (suspected)
- Location: line 42 (declaration; cost is at call sites). Evidence: `map.c:272` evaluates it inside a per-cell condition alongside `(float)y < WATER_LEVEL`; by contrast `chunk.c:114` correctly snapshots it once into `separate_water` (declared `chunk.c:91`).
- Why suspect: if `map.c:272` runs per block during meshing/collision queries, a non-inlined cross-TU call per cell is avoidable overhead; the header gives no hint to cache it, despite stating it is camera-independent (i.e. cacheable per rebuild).
- How to test: profile meshing with/without hoisting the call at `map.c:272`; check whether `map.c`'s caller already hoists.
- Suggested fix: add "cheap but cache per rebuild/frame in per-cell loops" to the 38–41 comment; hoist at the call site if profiling confirms.

## Gameplay / physics / feel risks
No physics constants (buoyancy, drag, swim speed) live here, so no direct feel tuning risk. The gameplay-critical contract is geometric: `WATER_LEVEL` (26) plus the omission rule (38–40) decide whether underwater floors exist visually. Predicate confusion (F1/S3) or a non-integral level retune (S2) yields invisible floors, see-through terrain into the void under water, or double-drawn surfaces; unstated reflection/render ordering (S1) yields one-frame-lagged reflections, most visible while turning fast. All are cross-referenced above; no additional findings.

## Suggestions (not bugs)
- [G1] Namespace the include guard (`KYRO_WATER_H`) or add `#pragma once`: `WATER_H` is generic enough to collide with a third-party header, which would silently skip this entire API. Benefit: removes a silent-failure mode. Risk/effort: trivial, one-line.
- [G2] Add `extern "C"` guards for future C++ inclusion: the tree is currently pure C (87 `.c`, 93 `.h`, no C++ sources found), so this is not a bug today; vendored headers in-tree (`ini.h:20`, `parson.h:31`) already do it. Benefit: cheap insurance. Risk: none if guarded by `#ifdef __cplusplus`.
- [G3] Group the declarations with the contract comment from S1 and drop the blank-line-only separation between `water_reflection_pass`/`water_render` so call order reads top-to-bottom. Benefit: fewer ordering mistakes. Risk: none.
- [G4] Consider `[[nodiscard]]`-style annotation (or a project macro) on `water_init` once F1 defines its return, so ignoring it warns. Benefit: prevents recurrence of `main.c:1966`. Risk: compiler-portability of the attribute spelling in C; gate behind a macro.

## Cross-file checks
Single batched grep over `/mnt/data/game_src_audit/src` (recursive) for all 11 declared symbols + `WATER_LEVEL` + `extern "C"`; only single-line hits consulted, no other file read in full.
- Definitions exist and signatures match the header textually for all 11 functions: `water.c:354` init, `409` deinit, `441` gpu_supported, `449` map_changed, `462` invalidate (whose first line, `463`, calls `water_map_changed()` — consistent with the whole-map vs single-edit comments), `489` surface_enabled, `498` snapshot_ready, `502` shader_active, `889` reflection_pass, `1339` last_quad_count, `1343` render.
- Callers: `main.c:486` render, `1281` reflection_pass, `1966` init (return ignored — F1), `2346` deinit; `map.c:913` map_changed, `1069` invalidate, `272–273` surface_enabled + level test; `chunk.c:91/114` cached predicate, `493–494` omission rule matching lines 38–40; `aimtrainer.c:90/351`, `particle.c:945/971` `(int)WATER_LEVEL` air tests (S2).
- No caller in `src/` for `water_gpu_supported`, `water_snapshot_ready`, `water_last_quad_count`; `water_shader_active` used only inside `water.c` (S3/S4).
- Tree composition 87 `.c` / 93 `.h` / 0 C++ sources; `extern "C"` only in vendored-style headers (G2).

## Coverage statement
Read in full: lines 1–58 of `src/water.h` (58 lines, 2093 bytes), every line. Cross-file evidence limited to the single-line grep hits listed above. Could NOT verify: `water.c` function bodies (locking, GL state save/restore, allocation/error paths, actual predicate logic beyond the one-line hits), caller context around any grep hit, existence of a headless benchmark or other consumers outside `src/`, build flags/C standard, and any runtime behaviour. Findings depending on those are labelled suspected accordingly.
