# Audit: src/teamplay_draw.h
- Lines/bytes: 9 lines, 415 bytes.
- Role: Declaration-only header for Teamplay v1 HUD rendering (line 1: adapted from ZeroSpades, GPL-3.0-or-later). Declares capture HUD drawing, world-space drawing, and drawing teamplay markers on a north-up map rectangle. No types, constants, state, or inline code; runtime risk lives in the implementation/callers, this file's risk is API-contract clarity and linkage.
- Overall risk verdict: Low. Self-contained (only `void`/`float`), guard correct, grep shows matching definitions/callers in C files. One confirmed defect: stale parameter names in the only contract comment. Rest is undocumented preconditions.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1 | Licence/provenance comment | ZeroSpades adaptation, GPL-3.0-or-later | OK |
| 2-3 | Include guard | `#ifndef/#define TEAMPLAY_DRAW_H`, matches filename | OK; S1 |
| 4 | `teamplay_draw_capture(void)` | Capture HUD draw entry; no params/preconditions stated | OK signature; S3 |
| 5 | `teamplay_draw_world(void)` | World-space draw entry; no params/preconditions stated | OK signature; S3 |
| 6-8 | `teamplay_draw_map(...)` + comment | Map markers: `left,top,width,height,origin_x,origin_y,extent` (all `float`), north-up, GL bottom-left coords | F1, S2, S4, S5 |
| 9 | `#endif` | Closes guard | OK |

## Confirmed bugs
### [F1] Contract comment names nonexistent parameters (`x,y` vs `left,top`) — Severity: Low; Category: documentation/API contract; Location: lines 6-8
- Evidence: `/* x,y are the top-left of a north-up map in GL bottom-left coordinates. */` above `void teamplay_draw_map(float left, float top, float width, float height, float origin_x, float origin_y, float extent);`
- Why wrong: No `x`/`y` parameters exist; reader must infer `x`=left, `y`=top, and `origin_x/origin_y/extent` are unexplained. In a coordinate-transform API, axis/direction identity is the whole correctness question, so the sole comment must not require guessing.
- Trigger: Future caller (new map view) reads only this header, treats `top` as bottom-origin `y` of the lower edge — natural reading of "`y` in GL bottom-left coordinates" — passes vertically displaced rect.
- Effect: None on current callers. Future minimap/full-map markers offset by `height` or mirrored vs map image underneath: wrong gameplay intel, not a crash.
- Suggested fix: Use real names, state growth direction (verify wording against implementation first):
  ```c
  /* left,top: top-left of north-up map rect, GL bottom-left window coords
     (rect occupies y in [top-height, top]). origin_x,origin_y: world coords
     at reference corner. extent: world units spanned; must be > 0. */
  ```

## Suspected issues / needs runtime test
### [S1] No `extern "C"` guard — breaks if included from C++ — Severity: Low (suspected); Category: portability/linkage; Location: lines 2-9
- Evidence: Bare C declarations, no `#ifdef __cplusplus` wrapper. Why suspected: all current includers are C (`src/hud.c:80`, `src/main.c:57`, `src/teamplay_draw.c:15`), so linkage is presently correct; a C++ TU would get mangled refs and a loud link error.
- Test: compile a C++ TU including the header calling `teamplay_draw_world()`, link vs C object. Fix: conventional `extern "C"` wrapper, zero cost in C.

### [S2] No valid-range contract for `width/height/extent` (0/negative/NaN) — Severity: Low (suspected); Category: edge cases; Location: lines 7-8
- Evidence: Seven bare `float`s, no preconditions. `extent` reads as scale denominator; visible call passes literal `512` (`src/hud.c:4248`), so current use safe.
- Why suspected: Implementation body out of scope here; unknown if it divides by `extent/width/height` unguarded. If so, `extent==0`, zero-size map on window resize, or NaN scale gives Inf/NaN vertices — likely invisible/garbage markers, possibly poisoned scissor/bounds if reused.
- Test: Call with `extent=0`, `width=0`, negative extent, `NAN` under `feenableexcept(FE_DIVBYZERO|FE_INVALID)`; resize window to minimum with map open. Fix: document `width,height,extent > 0`, finite; and/or early-return in implementation.

### [S3] GL-state/call-order preconditions undocumented for all three functions — Severity: Low (suspected); Category: GL state contract; Location: lines 4-8
- Evidence: Two `void(void)` functions, no statement of required projection/viewport/texture/blend/depth/colour state, state left behind, frame phase, or render-thread requirement; `void` return cannot signal misuse.
- Why suspected: Current sites (`src/main.c:1205`, `src/hud.c:4575,4248,4419`) presumably satisfy the implementation. Hazard is a future/moved call across a 2D-projection switch silently drawing in wrong space or leaking state into later HUD.
- Test: Snapshot GL state before/after each call at existing sites in debug build; try identity vs HUD projection to learn assumption. Fix: one comment line per function recording verified assumptions/restoration/thread.

### [S4] Direction of `height` growth from `top` ambiguous — Severity: Low (suspected); Category: coordinate convention; Location: lines 6-8
- Evidence: "Top-left ... GL bottom-left coordinates" never says rect is `[top,top+height]` or `[top-height,top]`. Name `top` suggests latter; bottom-left thinking suggests passing lower edge + positive height. `teamplay_draw_map(minimap_x, minimap_y, 512*scalef, 512*scalef, 0, 0, 512)` (`src/hud.c:4248`) doesn't reveal `minimap_y` convention.
- Why suspected: Existing minimap/full-map (`src/hud.c:4419`) presumably agree with implementation; header just fails to transmit convention. Distinct from F1: fixing names still leaves sign unstated.
- Test: Known-position marker, screenshot minimap vs full map for north-up agreement. Fix: state occupied y-interval (F1 sketch).

### [S5] Seven same-typed `float`s invite silent transposition — Severity: Low (suspected); Category: API design; Location: lines 7-8
- Evidence: Swapping `width`/`extent` (both 512 at minimap site — literally invisible there) or `origin_x`/`origin_y` compiles silently.
- Why suspected: No evidence current calls transpose; square 512x512 minimap would mask it, so first non-square/offset-origin map is the risky case.
- Test: Check both call sites argument-by-argument vs implementation; add non-square test map (512x256, origin != 0), verify markers.
- Fix: Struct parameter with designated initialisers if a third call site appears; minimally F1 comment (order already groups screen-rect then world-rect).

## Gameplay / physics / feel risks
None direct: no physics/input/timing/simulation here. Only informational risk via F1/S4/S5 — misplaced map rect makes markers disagree with map (wrong apparent objective/teammate positions). No frame-rate/interpolation/collision concerns.

## Suggestions (not bugs)
1. Full contract comment (F1): parameter meanings, y-interval, `extent>0`, units (window px vs scaled HUD units). Benefit: removes F1/S2/S4 ambiguity. Effort/risk: comment-only, verify against implementation.
2. `extern "C"` wrapper (S1). Benefit: C++-safe. Effort: trivial.
3. `teamplay_map_rect` struct param (S5) if third call site added. Benefit: transposition impossible. Effort: small churn at 2 call sites + definition; not worth it yet.
4. Document thread/frame phase per function (S3). Benefit: prevents state regressions in HUD refactors. Effort: comment-only once verified.

## Cross-file checks
One batched grep over `/mnt/data/game_src_audit/src` for the three symbols, guard macro, header name (hit lines only; no other file read in full, implementation bodies not audited):
- `src/teamplay_draw.c:15` includes header; definitions `:21` capture, `:129` world, `:216` `teamplay_draw_map(float left,float top,float width,float height,float origin_x,float origin_y,float extent)` — types/order match lines 4-8, no mismatch.
- `src/main.c:57` includes; `:1205` calls `teamplay_draw_capture();`
- `src/hud.c:80` includes; `:4575` calls `teamplay_draw_world();`; `:4248` map call quoted in S4; `:4419` `teamplay_draw_map(settings.window_width - 143*scalef, ...)` (rest on following lines, not captured).
- `TEAMPLAY_DRAW_H` occurs only lines 2-3 — no guard collision. All includers/callers are `.c`, so S1 is latent.

## Coverage statement
Read lines 1-9 of 9 (415 bytes) numbered, plus the grep above. Not verified: `src/teamplay_draw.c` bodies (divisors, GL state assumed/restored, true `top/height` sign), full `src/hud.c:4419` arguments, runtime rendering, zero-size-window/non-finite behaviour. F1 is provable from this file; S1-S5 labelled suspected pending those checks.
