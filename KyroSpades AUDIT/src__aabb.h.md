# Audit: src/aabb.h
- Lines/bytes: 66 lines, 1672 bytes.
- Role: Declaration-only header defining the `AABB` (min/max corners, each also indexable as `float[3]`) and `Ray` (origin/direction, each also indexable as `coords[3]`) types, plus prototypes for box/box, box/ray, and box/terrain intersection and for `aabb_set_size`/`aabb_set_center`. It contains no executable code, macros beyond the include guard, globals, or inline functions.
- Overall risk verdict: **Low.** The header is self-contained (`<stdbool.h>` only), prototypes are fully specified and const-correct for inputs, and the three documented contracts (lines 56-62) match the implementation snippets checked. All findings are latent API-contract/portability hazards for future callers, not defects triggered by current call sites found.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict / finding IDs |
|---|---|---|---|
| 1-19 | Blank line + GPL license comment | Licensing only | Clean |
| 20-25 | Include guard `AABB_H`, `#include <stdbool.h>` | Prevents re-inclusion; provides `bool` | Clean; guard name generic (Suggestion 2) |
| 26-39 | `typedef struct { ... } AABB;` | Two anonymous-struct/union pairs aliasing `min_x/min_y/min_z` with `min[3]` and `max_x/max_y/max_z` with `max[3]` | S1 (C11/layout assumption); invariant unstated (F2) |
| 40-54 | `typedef struct { ... } Ray;` | Named `origin`/`direction` unions aliasing `x/y/z` with `coords[3]` | S1 |
| 55-57 | `aabb_intersection` prototype + comment | Box/box test; comment states touching faces/edges/corners count | F2 (null/inverted/NaN contract), F3 (touch semantics differ per function) |
| 58-60 | `aabb_intersection_ray` prototype + comment | Box/ray test; comment states distance is world units for non-unit directions, zero/non-finite/inverted inputs do not intersect | Documented claims verified against implementation; F2 (`distance` nullability/miss behaviour), F3 (tangent exclusion unstated) |
| 61-62 | `aabb_intersection_terrain` prototype + comment | Box/voxel-terrain test; comment states only in-map voxels with `y >= max(miny, 0)` are considered | Documented claim verified; F2, F3 (touching-voxel inclusion unstated) |
| 63-64 | `aabb_set_size`, `aabb_set_center` prototypes | Mutating setters, no comments | F1 (anchoring/order/valid-range semantics unstated) |
| 65-66 | Blank line + `#endif` | Closes guard | Clean |

## Confirmed bugs

### [F1] `aabb_set_size`/`aabb_set_center` anchoring and call-order semantics are undocumented — Severity: Low; Category: API contract / gameplay collision offset; Location: lines 63-64
- Evidence:
  ```c
  void aabb_set_size(AABB* a, float x, float y, float z);
  void aabb_set_center(AABB* a, float x, float y, float z);
  ```
  Cross-checked implementation (`src/aabb.c:67-84`): `aabb_set_center` preserves the current extent (`max - min`) and recentres it, while `aabb_set_size` keeps `min` fixed and sets `max = min + size` — it does **not** resize about the centre.
- Why it is wrong: Nothing in the header tells a caller that size is anchored at `min`, that centre preserves existing size, or therefore that the pair is order-dependent. A caller reasonably assuming "set size about centre" or calling them in the other order gets a silently displaced box.
- Trigger/specific case: Zero-initialised box, `aabb_set_center(&b, 10, 10, 10)` then `aabb_set_size(&b, 0.8F, 0.8F, 0.8F)` yields min=10, max=10.8 (centre 10.4) instead of centre 10. Current callers use the safe order (e.g. `src/cameracontroller.c:164-165` then `:182`), so this is latent. Negative/NaN/Inf sizes are likewise unrestricted in the header and would manufacture an inverted/non-finite box (see F2); current size arguments found are positive constants/variables (`0.4F`, `0.7F`, `camera_size`/`camera_height` = `0.8F` at `src/camera.c:44-45`).
- In-game / runtime effect: Collision/terrain box offset by half the size on each axis (e.g. 0.4 units for the camera box) — clipping into walls/floor on one side and floating off them on the other, with no error.
- Suggested fix: Document in the header, e.g. `/* Keeps min fixed; max = min + size. Call before aabb_set_center on a fresh box. Sizes must be finite and >= 0. */` and `/* Moves the box, preserving its current size. */`. Optionally rename to `aabb_set_size_from_min` if call-site churn is acceptable.

### [F2] Pointer-nullability, `distance` out-parameter behaviour, and the `AABB` validity invariant are unspecified and inconsistent across functions — Severity: Low; Category: API contract / null deref / inconsistent edge-case handling; Location: lines 26-39, 57-64
- Evidence: The type (lines 26-39) states no invariant (e.g. finite, `min <= max` per axis), and the prototypes (lines 57-64) state no nullability. Cross-checked implementation dereferences `a`/`b`/`r` unconditionally (`src/aabb.c:33-36`, `:67-68`, `:80-83`, `:88-89`, `:102-104`) but explicitly permits `distance == NULL` (`src/aabb.c:60`), only writes `*distance` on a hit (`src/aabb.c:60-63`, all miss paths return earlier), and reports `0` when the origin is inside the box (`fmax(tmin, 0.0)`, `src/aabb.c:59-62`) — none of which the header says.
- Why it is wrong: (a) A caller cannot tell from the header that `NULL` box/ray is a crash while `NULL` distance is supported, nor that reading `distance` after a `false` return reads an untouched (possibly uninitialised) value. (b) Invalid-box handling differs per function with only the ray case documented (lines 58-59): ray and terrain reject inverted/non-finite boxes (`src/aabb.c:40-42`, `:103-104`), but box/box does not — e.g. `a = {min_x=10, max_x=0}`, `b = {min_x=0, max_x=10}` (other axes overlapping) returns `true` from the comparisons at `src/aabb.c:88-89`, while a NaN coordinate makes it return `false`. A box made inverted via F1's negative size can therefore "collide" in box/box yet never hit terrain or a ray.
- Trigger/specific case: Passing `NULL` for `a`/`b`/`r`; reading `distance` without checking the return; feeding an inverted box (negative size, swapped corners from untrusted/model data) to more than one of the three tests. Current call sites found pass non-NULL arguments and check the return before using distance (`src/camera.c:409`, `src/player.c:1524`), so no current crash was identified; `aabb_intersection` itself has no caller under `src/` (only its declaration/definition) and no caller passes `NULL` for `distance`, so those halves are purely latent.
- In-game / runtime effect: Null-deref crash, garbage hit distance used for picking/range checks, or inconsistent collision results between systems for the same malformed box.
- Suggested fix: Add one contract comment block, e.g. `/* All AABB/Ray pointers must be non-NULL. Boxes must be finite with min <= max per axis (ray/terrain reject others; box/box result is unspecified). distance may be NULL; on a hit it receives the entry distance (0 if origin inside), on a miss it is left untouched. */` Better, make box/box also reject inverted/non-finite input for consistency and document that.

### [F3] Edge-touch semantics are documented for box/box but not for ray or terrain, where they differ — Severity: Low; Category: API contract / physics-picking edge cases; Location: lines 56-62
- Evidence:
  ```c
  /* Box/box intersections include touching faces, edges and corners. */
  bool aabb_intersection(const AABB* a, const AABB* b);
  ```
  No equivalent statement for lines 60 or 62. Cross-checked implementation: the ray test excludes zero-length contact (`src/aabb.c:57-59`: "A zero-length interval (a point tangent) is not a hit"), while the terrain test deliberately includes voxels merely touched on either side (`src/aabb.c:92-94`, bounds at `:108-113`: `min_y` exactly integral pulls in the voxel below, `max_y` exactly integral pulls in the voxel above).
- Why it is wrong: A reader generalising line 56 expects uniform "touching counts" behaviour. In fact a ray whose path touches the box at only a single point (tangent at an edge/corner, or origin exactly on a face heading outward) misses, a ray travelling along a face can hit, and a terrain box placed exactly flush against a block face registers a terrain intersection. (The ray API has no endpoint/range parameter, so a caller-side range check at exactly the hit distance is a separate matter and is not excluded by this test.)
- Trigger/specific case: Picking/shooting ray whose path exactly grazes a block/hitbox edge/corner at a single point, or starting exactly on a face heading outward; movement code placing a box exactly flush (integral coordinate) and then querying terrain. Exact integral placement is common in a voxel game, so the terrain half is realistically reachable; whether any current caller misbehaves because of it was not established from the snippets checked.
- In-game / runtime effect: Occasional exact-edge pick/shot misses, or a flush-resting box reporting terrain contact so a candidate move is rejected (sticking/jitter at block boundaries) if the caller assumed only volumetric overlap counts.
- Suggested fix: Extend the comments: ray — `/* A ray merely tangent at a point is not a hit; travelling along a face can be. */`; terrain — `/* Touching counts: voxels adjacent to an exactly-integral face are included. */` No code change needed if the behaviour is intended, as the implementation comments suggest.

## Suspected issues / needs runtime test

### [S1] Anonymous struct/union aliasing assumes C11 and a padding-free float layout, with no assertion or fallback — Severity: Low (suspected); Category: portability / ABI; Location: lines 27-38, 42-53
- Evidence:
  ```c
  union {
      struct {
          float min_x, min_y, min_z;
      };
      float min[3];
  };
  ```
  (and the analogous `max`, `origin`, `direction` unions).
- Why it may be wrong: Anonymous struct/union members are C11 (a GNU extension before that) and anonymous structs are not standard C++, so this header fails under `-std=c99 -pedantic-errors` or a strict C++ compiler, and there is no `__cplusplus`/`extern "C"` handling. Separately, `min_y` aliasing `min[1]` etc. assumes no padding between the three floats or between the two unions; true on all normal ABIs (expected `sizeof(AABB) == sizeof(Ray) == 24`) but unasserted. Packing pragmas/`-fpack-struct` alone cannot change these offsets in an all-`float` struct (they can only reduce alignment), so that is not a realistic layout-mismatch vector here. Mitigating evidence: no C++ sources were found under `src/` (extensions present: `.c`, `.h`, `.md`, `.txt`) and `_Static_assert` is used elsewhere (`src/chunk.c:426`), suggesting a C11-or-later baseline, which is why this is suspected/portability-only rather than confirmed.
- Trigger/specific case: Porting to a C99-strict or C++ build, or embedding the header in a C++ tool.
- In-game / runtime effect: Build failure on such a port. No effect expected on the current toolchain.
- How to test: `cc -std=c99 -pedantic-errors -fsyntax-only` and `c++ -pedantic-errors -fsyntax-only` on a TU including only `aabb.h`; add/run `_Static_assert(sizeof(AABB) == 24 && offsetof(AABB, min) == 0 && offsetof(AABB, max) == 12, ...)` (likewise `Ray`/`origin`/`direction`) under the project's real flags.
- Suggested fix: Either document "requires C11" at the top, or restructure to named inner structs if C++/C99 support is ever needed (see Suggestion 3); add the layout static asserts regardless (Suggestion 1).

## Gameplay / physics / feel risks
- F1: wrong setter order or "resize about centre" assumption offsets the collision box by half its size per axis — wall/floor clipping on one side, gap on the other.
- F3: exact-flush terrain contact and exact-tangent ray misses are the two boundary behaviours most likely to surface as sticking at block faces or edge-graze pick/shot misses; both appear intentional in the implementation but are invisible from this header.
- No dt/frame-rate, tunnelling, interpolation, or state-machine logic exists in this file; those risks live in callers/implementation, not here.

## Suggestions (not bugs)
1. **Layout static asserts** for `AABB`/`Ray` (`sizeof`/`offsetof`, see S1 test). Benefit: turns a silent ABI/packing mismatch into a build error. Risk/effort: negligible; verify `offsetof` on the anonymous members compiles on the project's compilers first, and if the asserts go in this header it must also include `<stddef.h>` for `offsetof` (it currently includes only `<stdbool.h>`).
2. **Less generic include guard** (`AABB_H` → e.g. `KYROSPADES_AABB_H`). Benefit: avoids collision with another `aabb.h`/guard on the include path silently skipping this header. Risk/effort: guard rename is zero-risk; optionally also prefixing the very generic `Ray` typedef would touch callers in `camera.c`/`player.c`/`tracer.h`, so only do that opportunistically. (Member names `min`/`max` are function-like-macro safe as-is since they are never followed by `(` in the declaration, so no change needed there.)
3. **If C++ inclusion is ever required, do it properly**: named inner structs plus `extern "C"` together. Benefit: real C++ compatibility. Risk/effort: medium — scalar-field access sites (e.g. `a->min_x` in `aabb.c`, `ray.origin.x` at `src/player.c:1152`, `t->r.origin.x` in `src/tracer.c`) would need a named-member qualifier, though `.min = {...}`/`.origin.coords = {...}` designated initialisers in `camera.c`/`player.c` can be preserved if the array members keep their names/positions; adding `extern "C"` alone would be a false promise because the anonymous structs (S1) still would not compile as standard C++.

## Cross-file checks
- Grep under `src/` for each declared symbol (`aabb_intersection`, `aabb_intersection_ray`, `aabb_intersection_terrain`, `aabb_set_size`, `aabb_set_center`, `#include "aabb.h"`, `AABB`, `Ray`) — to find the implementation and call sites and confirm prototype/definition agreement. Definitions: `src/aabb.c:32, 67, 80, 86, 101` (signatures match lines 57-64 exactly). Includers: `src/aabb.c:27`, `src/model.h:27`, `src/player.h:26`, `src/tracer.h:24`.
- `src/aabb.c:27-86` — verify ray contract (lines 58-59), `distance` nullability/miss/inside behaviour, and setter semantics for F1/F2.
- `src/aabb.c:80-132` — verify box/box touching claim (line 56), inverted/NaN behaviour, and terrain `miny`/touching-voxel claims (line 61) for F2/F3.
- `src/camera.c:388-420` and `src/player.c:1504-1532` — designated-initialiser usage of `Ray`/`AABB` and that `distance` is only read after a hit (F2, Suggestion 3).
- `src/cameracontroller.c:160-212` — setter call order (`aabb_set_size` before `aabb_set_center`) and terrain-query usage for F1/F3.
- Grep under `src/` for `__cplusplus`, `extern "C"`, `_Static_assert`, `.min[`/`->max[`-style aliasing uses, `origin.coords`/`direction.coords` uses, and source-file extensions — C11/C++ baseline evidence for S1 (`_Static_assert` at `src/chunk.c:426`; no `.cpp` files; `extern "C"` only in vendored files `ini.h`/`parson.h`/`stb_truetype.h`/`dr_wav.c:146`).
- Grep under `src/` for `camera_size|camera_height` — confirm size arguments are positive (`src/camera.c:44-45`, used at `src/cameracontroller.c:165, 572`) for F1 trigger assessment.

## Coverage statement
Read the entire assigned file as one numbered chunk, lines 1-66 (66 lines, 1672 bytes), and built the block map above from that reading; every line is covered by exactly one table row. Cross-file reading was limited to the snippets listed above (each ≤60 lines around a grep match) solely to verify this header's documented contracts and call-site triggers. Could not verify: the project's actual compiler/flags (build files are outside the permitted `src/` scope), so the C11 assumption in S1 rests on in-tree evidence only; runtime behaviour was not executed — F1-F3 behaviours were derived from the implementation snippets cited, and the inverted box/box example was checked arithmetically. Implementation-internal bugs in `src/aabb.c` itself are out of scope for this report except where they contradict or complete this header's contract.

## Verification pass 1
- Source lines re-read: 66; findings checked: 4 (F1-F3, S1); corrections: 6 — (1) F3 removed the incorrect 'ray ending exactly on a face misses' claim (the API has no endpoint/range parameter; only single-point tangent/outward-from-face contact misses) in Why, Trigger, and Suggested fix; (2) S1 removed the incorrect packing-flag layout-mismatch claim (packing cannot change offsets in an all-float struct) in Why, Trigger, Effect, and How to test; (3) Cross-file checks: `extern "C"` also occurs at `src/dr_wav.c:146`, not only in vendored headers; (4) Suggestion 3 corrected which call sites a named-struct restructure would break (scalar-field accesses, not necessarily `.min`/`.origin.coords` designated initialisers); (5) Suggestion 1 noted `<stddef.h>` is needed for `offsetof` if asserts go in this header; (6) F2 clarified `aabb_intersection` has no caller under `src/` and no caller passes `NULL` distance.
- False positives removed/downgraded: none (F1-F3 and S1 cores verified against `src/aabb.c` and callers; only the sub-claims above were wrong).
- Missed findings added: none — block-by-block re-scan found no additional real defect in this declaration-only header beyond F1-F3/S1 and the suggestions.
- Coverage fixes: none — table tiles lines 1-66 contiguously and block ranges match the source.
- Remaining unverified: project's actual compiler/flags (outside `src/` scope) for S1; runtime behaviour not executed, implementation-derived claims checked by reading `src/aabb.c:32-132` and cited callers.
