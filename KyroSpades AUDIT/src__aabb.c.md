# Audit: src/aabb.c
- Lines/bytes: 132 lines, 4717 bytes.
- Role: Small voxel-AABB utility module: ray-vs-box intersection (block picking and player hitboxes), box sizing/centering helpers, box-vs-box overlap, and box-vs-terrain voxel collision used by camera/corpse movement. The ray and terrain queries are visibly hardened (finite/inverted-input rejection, double-precision slab test, clamped voxel bounds, one map read lock per terrain query).
- Overall risk verdict: **Low.** No memory-safety bug reachable from the call sites found in `src/`; the real issues are invalid-box creation in the setters (which then fails open downstream), inconsistent invalid/degenerate-box semantics between the four queries, an extreme-range float-overflow in the ray distance, and a worst-case whole-map scan under the map read lock. Inclusive face-contact semantics are deliberate (commented) but have sticky-collision feel consequences worth a runtime check.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict / finding IDs |
|---|---|---|---|
| 1-20 | License header / blank | GPL notice | Clean |
| 21-30 | Includes | `<float.h>`, `<stdlib.h>`, `<math.h>`, `common.h`, `map.h`, `aabb.h`, `tesselator.h`, `matrix.h` | Mostly unused/heavy; fragile `bool` ordering — Suggestion 2 |
| 31-65 | `aabb_intersection_ray` | Validates finite, non-inverted box/ray; double slab test; parallel-axis slab check; requires positive-length interval ahead of origin; distance scaled to world units for non-unit directions | Sound for normal inputs; F3 (extreme distance overflow), S1 (tangent/degenerate semantics) |
| 66-78 | `aabb_set_center` | Recomputes size from current min/max, recenters preserving size | F1 (no validation; float overflow/inverted preservation) |
| 79-84 | `aabb_set_size` | Anchors at current min, sets max = min + size | F1 (negative/NaN/inf size manufactures invalid box) |
| 85-90 | `aabb_intersection` | Inclusive (touching counts) box/box overlap on all axes | Correct for valid finite boxes; F2 (invalid-box inconsistency); no caller found in `src/` |
| 91-99 | `aabb_voxel_bound` (static) | Clamps a double voxel bound into `[0, limit]` before int conversion | Clean given caller's `limit > 0` check (line 106); NaN cannot reach it because inputs are validated finite first |
| 100-132 | `aabb_intersection_terrain` | Validates box and map sizes; computes inclusive touched-voxel range clamped to map; applies `miny` floor; scans candidate voxels under one `map_read_lock`, early-out unlock on hit | Bounds math verified correct for inclusive semantics; F4 (worst-case scan under lock), S2 (sticky exact contact), S3 (lock/size-read contract) |

## Confirmed bugs

### [F1] Setters manufacture invalid boxes that downstream queries silently treat as "no collision" — Severity: Low; Category: input validation / fail-open collision; Location: lines 67-84 (consequence at 40-42, 103-104)
- Evidence:
  ```c
  void aabb_set_size(AABB* a, float x, float y, float z) {
      a->max_x = a->min_x + x; /* ... y, z likewise, no checks ... */
  }
  float size_x = a->max_x - a->min_x; /* set_center: no checks either */
  a->min_x = x - size_x / 2;  a->max_x = x + size_x / 2;
  ```
- Why it is wrong: Neither setter validates finiteness or sign, and `aabb.h:63-64` documents no precondition. A negative size produces an inverted box (`min > max`); NaN/inf size or center produces a non-finite box; a finite but huge existing box overflows in `set_center` (`min=-3e38, max=3e38` → `size_x = inf` → min/max become ∓inf even for a finite center), and `min + x` in `set_size` can likewise overflow to inf. Both consumers then fail open by design: `aabb_intersection_ray` (lines 40-42) and `aabb_intersection_terrain` (lines 103-104) return `false` for inverted/non-finite boxes — i.e. no hit and, worse, no terrain collision, so the entity falls/passes through the world instead of stopping. `set_center` also preserves a pre-existing inverted orientation rather than repairing it.
- Trigger/specific case: Any corrupted or misconfigured size/center reaching the setters. Current call sites found pass only positive constants (0.4, 0.7×0.15×0.7) or the `camera_size`/`camera_height` globals (0.8, `camera.c:44-45`), which is why this is Low today; a future settings-driven size, a NaN position fed to `set_center` (corpse/camera positions are the inputs at the call sites), or reuse of a stale box is enough.
- In-game / runtime effect: Silent loss of collision for that box (camera/corpse clipping through terrain, unhittable hitbox) with no log or assert to diagnose it.
- Suggested fix: Guard in the setters, e.g. in `aabb_set_size` reject/clamp non-finite or negative components (`if(!isfinite(x) || x < 0) x = 0;` per axis, or assert in debug builds); in `aabb_set_center` compute size in `double` and bail out (leave box unchanged) if center or resulting bounds are non-finite. Document the resulting contract in `aabb.h`.

### [F2] `aabb_intersection` disagrees with the other queries on invalid boxes — Severity: Low; Category: logic consistency; Location: lines 86-90
- Evidence:
  ```c
  return (a->min_x <= b->max_x && b->min_x <= a->max_x) && /* y, z likewise */;
  ```
- Why it is wrong: For valid finite boxes this is exactly the documented inclusive overlap. But unlike ray/terrain it does not reject inverted or non-finite boxes, and the raw comparisons then give nonsense answers: an inverted box `a = [10, 0]` on x (as produced by F1) "intersects" a large box `b = [-5, 15]` (`10 <= 15 && -5 <= 0`), and a box with `[-inf, +inf]` bounds intersects everything finite, while NaN bounds intersect nothing. So the same corrupted box is simultaneously solid for box/box tests and non-existent for ray/terrain tests.
- Trigger/specific case: `aabb_set_size(&a, -10, 1, 1)` on a zeroed box, then `aabb_intersection(&a, &big)` returns true while `aabb_intersection_terrain(&a, 0)` returns false.
- In-game / runtime effect: None found today — a grep of `src/` found no caller of `aabb_intersection` (only its definition and declaration), so this is a latent trap for the next user of the API rather than a live bug.
- Suggested fix: Add the same finite/non-inverted validation loop used at lines 102-105 for both boxes (return `false` if invalid), or delete the function if it is truly dead.

### [F3] Ray distance can overflow `float` (inf / technically UB conversion) for extreme finite inputs — Severity: Low; Category: numeric overflow / portability; Location: lines 60-62
- Evidence:
  ```c
  *distance = (float)(fmax(tmin, 0.0) * sqrt(dx * dx + dy * dy + dz * dz));
  ```
- Why it is wrong: The slab test itself is done in `double` and is safe (worst-case `t` ≈ 5e83, direction squares ≈ 1e77, both far inside double range). But the final product is the true Euclidean entry distance, which for finite float inputs can reach ≈1.18e39 (origin and box at opposite float extremes) — beyond `FLT_MAX` (≈3.4e38). Converting an out-of-range double to `float` is undefined behavior in ISO C (in practice it yields inf on IEEE-754 targets). The function still returns `true` with `*distance = inf`.
- Trigger/specific case: Box near `(+3e38, 0, 0)`, ray origin near `(-3e38, 0, 0)` pointing +x. Not reachable at map scale (512×64×512) with sane hitboxes; only corrupted/teleported coordinates get there.
- In-game / runtime effect: Callers compare against a finite range (`camera.c:409`, `d <= range`) so inf fails safe there; `player.c:1530` multiplies the local distance by a length ratio, propagating inf/NaN into hit sorting if it ever occurred.
- Suggested fix: Clamp before casting: `double d = ...; *distance = d > FLT_MAX ? FLT_MAX : (float)d;` (`<float.h>` is already included at line 21 but otherwise unused).

### [F4] Terrain query can scan the whole map while holding the map read lock — Severity: Low; Category: performance trap / lock hold time; Location: lines 108-130
- Evidence:
  ```c
  int min_x = aabb_voxel_bound(ceil((double)a->min_x) - 1.0, map_size_x); /* ... clamped to map ... */
  map_read_lock();
  for(int x = min_x; x < max_x; x++)
      for(int z = min_z; z < max_z; z++)
          for(int y = min_y; y < max_y; y++)
              if(!map_isair_nolock(x, y, z)) { map_read_unlock(); return true; }
  ```
- Why it is wrong: Clamping bounds the scan to the map, but that is still up to 512×512×64 = 16,777,216 `map_isair_nolock` probes in one call, all while holding the read lock that the falling-block/map writer must wait on (`map.c:851-861`). There is no volume sanity cap: any valid finite box that covers a large all-air region (e.g. huge x/z extent at sky height, or an empty/aim-trainer map) pays the full scan, and the death-cam/spectator movement code that uses the `camera_size`/`camera_height` box calls this up to 3× per frame (the ~200×/frame bodyview loop uses a fixed 0.4 box, so it cannot amplify a huge-box scan unless that constant changes). Early exit on the first solid voxel saves the common ground-level case, which is why normal small boxes (≈2 voxels/axis, ≤8 probes) are fine.
- Trigger/specific case: A huge finite box — reachable via F1-style corruption of `camera_size`/`camera_height` (no in-`src/` writer to those globals beyond their 0.8 initializers was found), or any future caller passing a region-sized box — centered over air. Current callers pass ≤0.8-sized boxes, hence Low.
- In-game / runtime effect: Frame hitch plus writer starvation (delayed block updates) for the duration of the scan; repeated per frame it would be a hard stall.
- Suggested fix: Cap the candidate volume (e.g. if the clamped voxel count exceeds some threshold like 4096, either clamp the box to a sane neighborhood or fall back to a coarser check) and/or assert box extents are entity-scale. At minimum document "entity-sized boxes only" in `aabb.h:61`.

## Suspected issues / needs runtime test

### [S1] Ray tangent/degenerate hits miss, but face-parallel grazing hits — Severity: Low (suspected); Category: gameplay/hit-registration feel; Location: lines 43-48, 57-59
- Evidence: `if(!has_direction || tmax <= fmax(tmin, 0.0)) return false;` with the comment "A zero-length interval (a point tangent) is not a hit; a ray travelling along a box face can have a nonzero interval and is a hit."
- Why it is suspect: The asymmetry is deliberate in code but undocumented in `aabb.h:58-60`, and it is inconsistent with the inclusive semantics of `aabb_intersection` (corner/edge contact counts) and `aabb_intersection_terrain` (face contact counts). Verified by replicating the slab math: a ray through exactly a box edge point (box [1,2]×[0,1]×[0,1], origin (0,0,0.5), direction (1,1,0), touching only (1,1,0.5)) misses; a zero-thickness box ([1,1]×[0,1]×[0,1]) is never hit head-on; but a ray sliding exactly along the top face (origin (0,1,0.5), direction (1,0,0)) hits. Exact alignment is measure-zero for free aim but plausible for axis-aligned shots and for the block picker, where `camera.c:401-409` first finds a block then re-tests it with this function — an exact edge shot would discard the picked block.
- How to test: Unit-test the three cases above against the intended design; in game, aim exactly along a block seam/edge at close range and check block highlight/interaction and hitbox registration. Decide and document whether point contact should count; if yes, change line 59 to `tmax < fmax(tmin, 0.0)` (and re-check the origin-on-exit-face case, which would then count as a hit at distance 0 — that is presumably why the strict form was chosen).

### [S2] Exact face contact counts as terrain collision, which can stick sliding movement — Severity: Low (suspected); Category: gameplay/physics feel; Location: lines 92-94, 108-113
- Evidence: Inclusive bounds, e.g. box x∈[1,2] tests voxels 0, 1 and 2 (verified: `ceil(1)-1=0`, `floor(2)+1` exclusive → {0,1,2}); a box resting exactly on a floor (min_y integer) includes the floor voxel.
- Why it is suspect: This is commented as intentional, and it makes ground contact detectable. But axis-separated movers (death cam `cameracontroller.c:182-210`, spectator `:737-757`) test a proposed position per axis: if the box is exactly flush with a wall/floor on one axis, the test for motion along a *different* axis still reports collision, cancelling parallel sliding/resting movement until the box moves off the exact boundary. Exact flush positions arise from clamps (e.g. death-cam floor clamp at `cameracontroller.c:178-180`, map-edge clamps) and integer-aligned spawns. Float quantization at map coordinates (ulp ≈ 6e-5 at 512) makes "exactly flush" a band, not a point.
- How to test: In death cam/spectator, press flush against a wall and try to slide along it; rest the death cam on flat ground and check horizontal drift isn't cancelled. If sticking reproduces, consider shrinking the query box by a small epsilon for movement tests (keeping inclusive semantics for ground checks), rather than changing this function's documented contract.

### [S3] Undocumented lock contract: map sizes read before the lock; recursive read-lock risk — Severity: Low (suspected); Category: concurrency contract; Location: lines 106-119
- Evidence: `map_size_x/y/z` are read at lines 106-113, then `map_read_lock()` is taken at line 119; the header (`aabb.h:61`) says nothing about locking.
- Why it is suspect: Today this is benign: a grep of `src/` shows `map_size_*` are only initialized (`map.c:50-52`, 512/64/512) and never reassigned, so the pre-lock reads cannot go stale, and no call site found holds the map lock when calling. But (a) if map resizing/replacement ever assigns the sizes under the write lock, bounds computed pre-lock could exceed the new map and `map_isair_nolock` would probe out of range; (b) a future caller that already holds `map_read_lock` and calls this would recursively `pthread_rwlock_rdlock` (`map.c:852`), which can deadlock if a writer is queued (writer-preference implementations).
- How to test: Code-inspection/TSan only; no runtime repro exists with current callers. Fix is contractual: move the size reads inside the lock (cheap) and document "must not be called with the map lock held" in `aabb.h`, or provide a `_nolock` variant for bulk callers.

## Gameplay / physics / feel risks
- S1: edge/corner-exact shots and zero-thickness hitboxes miss while face-grazing shots hit — inconsistent hit registration at exact alignments (block picking and player hitboxes).
- S2: inclusive terrain contact can make axis-separated camera/corpse movement stick when exactly flush with terrain instead of sliding.
- F1: a single NaN/negative/huge size or center silently disables collision for that box (fail-open) rather than stopping movement — the worst feel outcome (falling through the world) has no diagnostic.
- Otherwise the physics-facing math is solid: ray distance is correctly in world units for non-unit directions (matching `aabb.h:58-59` and the rescale at `player.c:1524-1530`), origin-inside-box reports distance 0, origin on a face heading away correctly misses, and terrain voxel bounds were verified against the inclusive-contact definition for integer, fractional, negative and beyond-map coordinates. No dt/frame-rate dependence exists in this file (all queries are instantaneous); tunneling risk lives in callers' step sizes, not here.

## Suggestions (not bugs)
1. **Document the pointer/aliasing contract** in `aabb.h`: `a`/`b`/`r` must be non-null (every function dereferences them unchecked, e.g. lines 33-36, 68, 88, 103; only `distance` is nullable, line 60), `*distance` is left untouched on a miss (both current callers only read it on hit — `camera.c:408-409`, `player.c:1512-1530` — but the next caller may not), and `aabb_set_size` anchors at the current min rather than preserving center. Benefit: prevents the two most likely future misuse crashes; risk/effort: comment-only, or a couple of null guards returning `false`/no-op.
2. **Slim and fix the includes** (lines 21-30): `<float.h>` (except for F3's fix), `<stdlib.h>`, `common.h`, `tesselator.h` and `matrix.h` are unused by this file, yet `common.h` drags in GL/SDL headers; meanwhile `map.h` (line 26) uses `bool` before `aabb.h` (line 27) includes `<stdbool.h>` — neither `common.h`/`log.h` nor `map.h` itself includes `<stdbool.h>`, so `bool` must arrive transitively via `common.h`'s platform headers or `map.h`'s external `<libvxl.h>` (not in `src/`, not checked). Including `aabb.h`/`<stdbool.h>` before `map.h` and dropping the unused headers improves compile time and portability; risk: low, but verify a full build on each platform since other files may rely on transitive includes from here.
3. **Reduce `aabb_set_center` size quantization**: size is recomputed from rounded float bounds on every call (lines 68-77), so at map coordinates the effective size can wander by about a coordinate ulp (ulp ≈3–6e-5 near 256–512) depending on center; a monotonic shrink was not verified. Computing in `double` alone does not remove this — the bounds are still stored as `float` and size is re-derived from them — only storing size/half-extents alongside would. Benefit: exact, repeatable collision size for the bodyview loop that recenters up to ~200×/frame; risk/effort: struct/API change, only worth it if exact size matters (ulp-level wander is gameplay-irrelevant today).
4. **Add a small unit-test table** for the edge semantics this file deliberately implements: zero direction, parallel-outside-slab, origin inside/on-face heading in/out, tangent point (S1), non-unit direction distance, terrain bounds at integer/negative/beyond-map coordinates, `miny` above the box, inverted/NaN inputs. Benefit: locks in the hardened behavior against regressions; risk/effort: test-only code, no runtime cost.

## Cross-file checks
- `src/aabb.h:26-64` — `AABB`/`Ray` union layout (min/max/coords arrays match the indexing at lines 33-36, 102-103) and the documented contracts for inclusive overlap, world-unit distance, zero-direction/non-finite rejection, and `miny` semantics.
- `src/map.h:29-31, 55-62` — `map_size_*` externs; `map_read_lock`/`map_read_unlock`/`map_isair_nolock` declarations and the bulk-reader locking contract.
- `src/map.c:50-52` (grep) — map sizes initialized to 512/64/512; grep across `src/` found no other assignment (supports S3 assessment).
- `src/map.c:851-861` — read lock is `pthread_rwlock_rdlock`; `map_isair_nolock` maps (x, y, z) to libvxl (x, z, size_y-1-y), confirming this file's argument order and that it performs no bounds checking of its own (so the clamping at lines 108-113 is load-bearing).
- `src/camera.c:390-419` — block-pick caller: unit block box, `d <= range` check, `d` read only on hit (F3, S1, Suggestion 1).
- `src/player.c:1504-1533` — hitbox caller: model-space box/ray, distance rescale (verifies world-unit distance contract); `src/player.c:529-536` and `2826-2831` — corpse box 0.7×0.15×0.7 via setters + terrain query (F1 trigger surface).
- `src/cameracontroller.c:164-210` — death-cam axis-separated movement and floor clamp (S2); `:570-577` and `:737-757` — spectator box setup and per-axis terrain tests; `:895-918` — bodyview 0.4 box, up to ~200 terrain queries/frame (F4, Suggestion 3).
- `src/camera.c:44-45` (grep) — `camera_size`/`camera_height` globals are 0.8 (F1/F4 current-caller mitigation).
- Grep across `src/` for all five `aabb_*` symbols — complete call-site list above; `aabb_intersection` has no caller (F2). Grep of `src/common.h`/`src/log.h` include lines — no `<stdbool.h>`, supporting Suggestion 2.

## Coverage statement
Read the entire assigned file as numbered output in one sequential chunk: lines 1-132 of 132 (4717 bytes), then re-checked each block (ray, setters, box/box, voxel bound, terrain) against the contracts and call sites listed under Cross-file checks. Edge-case arithmetic (ray tangent/face/inside cases, terrain voxel ranges, setter size drift, whole-map voxel count) was verified by replicating the formulas in Python. Not verified: runtime behavior in a built game (S1/S2 feel, lock contention timing in F4), libvxl's internal bounds behavior beyond the `map.c:859-861` wrapper, callers outside `src/` (none searched, per rules), and whether `aabb_intersection` is referenced from non-C assets. No other file was read in full; cross-file views were limited to the snippets listed.

## Verification pass 1
- Source lines re-read: 132; findings checked: 7 (F1-F4, S1-S3) plus 4 suggestions; corrections: (1) F4 clarified that the ~200x/frame bodyview loop uses a fixed 0.4 box and cannot amplify a huge-box scan, and that no in-`src/` writer to `camera_size`/`camera_height` beyond their initializers was found; (2) Suggestion 1 player citation corrected to `player.c:1512-1530`; (3) Suggestion 2 bool-provision claim softened — external `<libvxl.h>` (included by `map.h`) was not checked and may provide `<stdbool.h>`; (4) Suggestion 3 unverified monotonic-shrink numbers removed and the claim that computing in `double` alone removes size drift corrected (float-stored bounds are re-derived; only stored size/half-extents would fix it); false positives removed/downgraded: none; promoted: none; downgraded: none; missed findings added: none; coverage fixes: none (coverage table tiles 1-132 contiguously and block ranges match the source); remaining unverified: runtime feel for S1/S2, lock-contention timing for F4, libvxl internals and whether `<libvxl.h>` provides `bool`, callers outside `src/`.
