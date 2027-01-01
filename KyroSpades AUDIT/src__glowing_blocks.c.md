# Audit: src/glowing_blocks.c
- Lines/bytes: 302 lines, 11677 bytes.
- Role: Client-session registry for locally placed glowing blocks. It tracks not-yet-acknowledged placements (128 pending slots, 10s nominal timeout), acknowledged glowing voxels in a growable array, supplies per-chunk samples for emissive meshing, converts stored colours to normalized light colours, and each frame submits the nearest 16 point lights within 50 blocks (with toroidal X/Z wrapping) to the lighting queue. All registry state is guarded by one static pthread mutex.
- Overall risk verdict: No memory-safety bug reachable under normal in-game coordinates/counts was found; allocation growth, swap-remove, pending search and light selection are mostly careful. Main risks are scalability/jank from unbounded linear scans under the mutex on hot paths, silent feature loss for bulk placements over 128 pending, emissive-face truncation above 64 glowing blocks per chunk snapshot (F6), and contract-dependent semantics (ghost records if a removal path bypasses `map_changed`, colour channel order) that need runtime/caller verification. The `0xFFFFFFFF` sentinel mirrors `map_set`'s reserved air value (map.c:904-907), so it is not a glowing-specific white-block bug.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-15 | Header comment, includes, constants | `GLOWING_PENDING_CAPACITY 128`, timeout 10.0s | OK; capacity drives F2 |
| 16-34 | Record/pending structs, globals, mutex | Dynamic records array, fixed pending array, placement flag, static mutex | OK; unbounded records F1, S6 |
| 35-41 | `glowing_record_find` | Linear exact-coordinate search, returns `int` index or -1 | F1, S6 |
| 42-63 | `glowing_reserve` | Doubling `realloc` growth with overflow checks | Mostly OK; F4 interaction, S6 |
| 64-71 | `glowing_record_remove` | Bounds-checked swap-with-last removal | OK; order instability S3 |
| 72-79 | `glowing_pending_find` | Linear search of active pending slots | OK |
| 80-92 | Placement enabled getter/setter | Mutex-guarded flag access | OK; semantics S7 |
| 93-126 | `glowing_blocks_note_local_build` | If enabled, inserts/refreshes pending entry, masks alpha, timestamps, evicts oldest when full | F2, S7, S8 |
| 127-152 | `glowing_blocks_confirm_local_build` | Consumes matching pending entry; updates existing record or appends new one | F3, F4, S2 |
| 153-169 | `glowing_blocks_map_changed` | `0xFFFFFFFF` removes record+pending; other colours recolour existing record only | S2, F1 |
| 170-188 | `glowing_blocks_clear`, `glowing_blocks_deinit` | Clear count/pending/flag; deinit also frees array and resets capacity | OK; S5, S7, suggestion on retained capacity |
| 189-211 | `glowing_blocks_light_color` | Extracts RGB bytes, normalizes by peak; pure black becomes cool white with peak 0 | S4, S6 |
| 212-233 | `glowing_blocks_collect` | Copies records inside inclusive AABB into caller buffer up to capacity | F1, F6, S3 |
| 234-255 | `glowing_make_light` | Voxel-centre position, nearest wrapped X/Z image, colour/radius/intensity, XZ distance² | F1, F5 |
| 256-302 | `glowing_blocks_prepare_frame` | Sweeps expired pending, scans all records, insertion-selects nearest 16 in range, submits after unlocking | F1, F3, F5; selection logic itself correct |

## Confirmed bugs

### [F1] Unbounded linear scans under the mutex on per-frame and per-voxel-change paths — Severity: Medium; Category: performance / frame and network jank
- Location: lines 36-41, 154-168, 213-232, 235-254, 263-296.
- Evidence: `for(size_t i = 0; i < glowing_count; i++)` in find/collect/prepare; prepare holds `glowing_lock` for the whole scan and calls `glowing_make_light` (two divisions + `roundf`, plus colour normalization with three divisions at lines 205-207) for every record before the range cull at line 274. `glowing_blocks_map_changed` linearly scans all records on every call, and `confirm` also scans via find.
- Why wrong: There is no cap, spatial index, or cheap pre-cull. Cost is O(N) per frame, O(N) per map voxel change, O(N) per chunk collect, and O(N²) cumulative while placing N glowing blocks. The mutex is held throughout, so a long prepare/collect scan also stalls note/confirm/map_changed callers on other threads, and vice versa.
- Trigger/specific case: A player legitimately places thousands/tens of thousands of glowing blocks in a session (records persist until removed/cleared), then ordinary building, explosions/collapse voxel updates, chunk remeshing, and every rendered frame all scan the full registry; far-away records still pay wrap+colour math before being culled.
- In-game/runtime effect: Progressive FPS degradation and input/network hitches that worsen the more the feature is used; worst exactly in dense glowing builds where the feature matters.
- Suggested fix: Add a spatial hash keyed by voxel/chunk (or chunk-bucketed lists) for find/map_changed/collect, and for prepare iterate only buckets intersecting the 50-block range; at minimum, cull on raw dx/dy/dz (with wrap) before computing colour/radius/intensity, and consider copying candidates under the lock then selecting unlocked. A documented hard cap with user feedback would bound worst case.

### [F2] Bulk placements over 128 silently lose glowing blocks; equal timestamps break oldest-eviction — Severity: Medium; Category: logic / feature silently not working
- Location: lines 14, 101-117.
- Evidence: `if(slot < 0) slot = oldest_slot;` with no expiry check, logging, or return value (API is `void`); oldest tracking uses strict `<` at line 110 (`glowing_pending[i].created < oldest`), so ties keep the earliest-encountered minimum (`oldest_slot = 0` when all timestamps are equal).
- Why wrong: When more than 128 placements are noted before acknowledgements return, still-valid pending entries are evicted and their later confirms become no-ops. Worse, bulk notes in one action typically share the same `window_time()` float timestamp; then every excess note re-evicts slot 0 (the just-written entry) instead of the oldest, so intermediate placements are lost arbitrarily rather than FIFO.
- Trigger/specific case: Line/area build noting e.g. 200 blocks in one loop (a looping caller exists in network.c), then server confirms each in order: at most 128 can ever confirm; with equal timestamps the survivors are roughly notes 2-128 plus the last one.
- In-game/runtime effect: Parts of large glowing structures randomly (from the player's view) end up as ordinary non-glowing blocks, with no feedback and no recovery short of replacing them.
- Suggested fix: Size pending for the maximum bulk action or make it dynamic; add a monotonic sequence number for true FIFO eviction independent of clock resolution; ideally surface overflow (return status / HUD hint) instead of silent eviction.

### [F3] Pending timeout is not enforced on confirm — Severity: Low; Category: logic / stale state
- Location: lines 15, 128-137, 264-266.
- Evidence: Expiry (`now - glowing_pending[i].created > GLOWING_PENDING_TIMEOUT`) is swept only inside `glowing_blocks_prepare_frame`; `glowing_blocks_confirm_local_build` checks only `glowing_pending_find(...)` and never the entry age.
- Why wrong: The 10s bound is therefore not a property of the pending entry but of frame preparation cadence. If prepare is not called (loading, pause/menu, minimized, lighting path disabled, long stall) a much older acknowledgement is still accepted; conversely expiry timing depends on frame rate.
- Trigger/specific case: Place a block, stop frame preparation for >10s, then deliver/process the confirm: a glowing record is created despite the nominal timeout, possibly for a voxel whose context has changed.
- In-game/runtime effect: Occasional stale/unexpected glowing block; hard to reproduce, which makes it look like a heisenbug.
- Suggested fix: In confirm, compare `window_time() - created > GLOWING_PENDING_TIMEOUT`, deactivate and return if expired; keep the prepare sweep as garbage collection.

### [F4] Confirm consumes the pending entry before allocation; OOM permanently loses the block — Severity: Low; Category: error handling
- Location: lines 136-150.
- Evidence: `glowing_pending[pending].active = false;` (line 137) precedes `else if(glowing_reserve(glowing_count + 1U))` (line 141); on reserve failure the function silently returns with neither pending nor record retained. `glowing_reserve` itself correctly preserves the old array on `realloc` failure (lines 57-59).
- Why wrong: A transient allocation failure is converted into permanent, silent feature loss with no retry path, even though the information needed to retry was just destroyed.
- Trigger/specific case: Confirm of a new (not already-recorded) voxel while `realloc` fails under memory pressure.
- In-game/runtime effect: That block never glows; all other state remains consistent (no crash/corruption).
- Suggested fix: Reserve capacity before deactivating pending (only needed when no existing record), or restore `active = true` on reserve failure so a later confirm/prepare cycle can retry; log once.

### [F5] Non-finite view position poisons light selection and submits NaN lights — Severity: Low; Category: edge case / NaN-Inf
- Location: lines 241-253, 268-293, 298-301.
- Evidence: With `view_x`/`view_z` NaN or Inf, wrap arithmetic yields NaN position/distance; `view_y` NaN yields a finite position but NaN distance via lines 272-273; `if(distance_sq >= GLOWING_BLOCK_LIGHT_RANGE * ...)` is false for NaN, so the candidate is not culled, and when the list is full `if(distance_sq >= selected_distance[...]) continue;` is also false, so it overwrites the last selected light; a NaN admitted earlier also blocks later candidates from bubbling past it in the insertion sort (comparisons against NaN are false), corrupting order. It is then passed to `lighting_submit_point` with NaN coordinates.
- Why wrong: NaN comparisons invert the intended cull/reject logic instead of rejecting the candidate.
- Trigger/specific case: Camera position becomes NaN/Inf (physics glitch, bad packet/teleport, uninitialized view) for one or more frames.
- In-game/runtime effect: Valid selected lights are evicted and NaN point lights enter the lighting queue; downstream effect (invisible frame, corrupted uniforms, full-screen artifact) depends on lighting.c, not verified here. Self-recovers when the view is finite again.
- Suggested fix: Early-return in prepare if any view component is not `isfinite`, and/or `if(!(distance_sq < range_sq)) continue;` so NaN fails the test.

### [F6] `collect` truncates at 64 per chunk snapshot, silently dropping emissive faces — Severity: Low; Category: logic / API contract (promoted from S3)
- Location: lines 213-232; caller chunk.c:582 (`CHUNK_GLOWING_MAX 64`), 587-589.
- Evidence: Collect stops at caller `capacity` with no truncation indicator or pagination, in registry order (which swap-remove at lines 68-70 perturbs); the sole caller passes a fixed 64-entry buffer for a whole chunk column (`grid_x..grid_x+CHUNK_SIZE-1`, `0..depth-1`, `grid_y..grid_y+CHUNK_SIZE-1`).
- Why wrong: A chunk column containing more than 64 acknowledged glowing blocks (e.g. a 9x8 glowing wall inside one chunk) cannot be represented; which blocks lose emissive face colour is registry-order arbitrary and can change after an unrelated removal.
- Trigger/specific case: Place >64 glowing blocks whose coordinates fall in one chunk snapshot box, then remesh that chunk.
- In-game/runtime effect: An arbitrary subset lacks emissive vertex colour while still potentially emitting point lights (prepare is independent), so dense glowing builds look patchy/inconsistent.
- Suggested fix: Return total match count (or a truncated flag) and size/bucket the snapshot dynamically or by chunk; at minimum raise/document the cap and choose the subset deterministically.

## Suspected issues / needs runtime test

### [S2] Ghost/transfer semantics: records are never reconciled with the actual voxel — Severity: Low (suspected); Category: state consistency
- Location: lines 154-167, 213-232, 268-275; note `map.h` is included but only `map_size_x/z` are read, never `map_get`/`map_isair`.
- Evidence: Any non-sentinel `map_changed` recolours and retains an existing record (comment says this is deliberate), pending is not cleared/updated on non-sentinel replacement, and prepare/collect trust records unconditionally with no TTL or voxel validation.
- Why suspected: Normal paths do reconcile: every `map_set` feeds `map_changed` (map.c:914; sentinel = air at map.c:904-907), confirm callers filter `player_id == local_player_id` and `map_set` before confirming (e.g. network.c:406-408, 438-440, 454-456), and `clear` runs on map load/disconnect. Only a removal/replacement path bypassing `map_set` (collapse, scripted/direct-libvxl edit, damage) could leave a permanent floating ghost light + emissive sample until clear/reconnect. If another player replaces your glowing voxel without an air step, their block inherits glow; if replacement happens between note and confirm, confirm resurrects your captured colour on their block. Confirm also has no player-identity/colour match in this layer (caller may filter).
- How to test: Destroy glowing blocks via every mechanism (dig, explosion, collapse, admin/script edit, map reload) and watch for residual light; in multiplayer, have another player replace/recolour a glowing voxel and race a replacement against a pending confirm.
- Suggested fix: Reconcile periodically/on chunk load against map state, clear or update pending on any map change to that voxel, and decide/document whether glow belongs to voxel or block instance.

### [S3] `collect` does not wrap; chunk-seam emissive may disagree with point lights — Severity: Low (suspected); Category: API contract / world border
- Location: lines 213-232 vs wrap at 241-244.
- Evidence: No toroidal wrapping is applied in collect, unlike prepare. The truncation and inclusive-bounds parts of the original S3 are resolved: truncation is confirmed as F6 (caller capacity 64, chunk.c:582,587-589), and inclusive bounds are documented (glowing_blocks.h:56-58) and match the caller's chunk box exactly (chunk.c:587-589).
- Why suspected: If chunk rendering draws wrapped copies at map seams and remeshes them using wrapped collect bounds, seam copies may lack emissive colour while their point light wraps correctly. The consulted caller passes canonical `blocks->grid_x/grid_y` bounds, which suggests the snapshot travels with the chunk, but wrapped-copy meshing was not verified.
- How to test: Place glowing blocks at x=0 and x=map_size_x-1 and view across the seam; compare emissive faces vs point light.
- Suggested fix: Document/test the wrap contract for collect.

### [S4] Colour channel order may swap red/blue — Severity: Low (suspected); Category: colour format
- Location: lines 190-193.
- Evidence: `r` is the low byte, `g` bits 8-15, `b` bits 16-23, i.e. stored format is `0x00BBGGRR`. Both point light and chunk vertex colour use this function, so they agree with each other.
- Why suspected: Other internal helpers use the same low-byte=R convention (hud.c:5390-5392, lighting.c:1212-1214), weakening this; but the construction/origin of the `color` variable at the network.c note sites was not in the consulted snippets, so if that colour is conventional `0x00RRGGBB`, red and blue are swapped relative to the block's apparent colour.
- How to test: Pick pure red (255,0,0), place glowing block; check emitted light is red, not blue. Repeat pure blue.
- Suggested fix if real: Swap r/b extraction here in one place (shared helper makes this cheap).

### [S5] Post-deinit resurrection — Severity: Low (suspected); Category: lifecycle
- Location: lines 88-92, 179-188.
- Evidence: `deinit` frees and resets but the static mutex remains usable, and `set_placement_enabled(true)` + note/confirm after deinit would reallocate records (leaked if deinit is not called again). The original unsynchronized-`map_size_x/z` race claim is withdrawn: a src-wide grep found only the initializer `int map_size_x = 512;` (map.c:50) and no writer.
- Why suspected: Shutdown ordering (deinit at main.c:2356, presumably process exit) may make resurrection impossible.
- How to test: Audit shutdown order in main.c around `glowing_blocks_deinit` (main.c:2356).
- Suggested fix: Add a deinitialized flag if reuse after deinit is not intended.

### [S6] Defensive-contract gaps: NULL `rgb`, `int` index truncation, unvalidated coordinates — Severity: Low (suspected); Category: API robustness
- Location: lines 36-40, 94, 128, 141-149, 190-200.
- Evidence: `glowing_blocks_light_color` dereferences `rgb` unconditionally while checking `peak_out`, and `collect` does check `out` — inconsistent. `glowing_record_find` casts `size_t i` to `int`, so >INT_MAX records would alias to negative/not-found; `glowing_count + 1U` at SIZE_MAX would wrap past reserve. Coordinates are accepted as any `int` with no map-bounds check; extreme values lose precision in `block->x + 0.5F` (line 238).
- Why suspected: Header contract may require non-NULL `rgb[3]`, counts that large need >32GB of records, and callers likely validate coordinates (note/confirm coords originate from local action/server echo). No reachable crash shown.
- How to test: Code inspection of header docs and caller validation; fuzz the public API only if it is exposed to untrusted input.
- Suggested fix: Cheap guards: `if(!rgb) return;`, return `ptrdiff_t`/bool+index from find, and optionally reject out-of-map coordinates in note/confirm.

### [S7] Toggle/clear semantics may surprise: pending survives toggle-off, clear resets the toggle — Severity: Low (suspected); Category: UX/state machine
- Location: lines 88-92, 96-99, 128-152, 171-177.
- Evidence: `set_placement_enabled(false)` only gates future notes; already-pending placements still confirm and glow, and existing records keep glowing (placement-mode interpretation). `clear` forcibly sets `glowing_placement_enabled = false`, so map reload/reconnect silently turns the feature off.
- Why suspected: This may be exactly the intended session semantics; HUD reads the flag (hud.c:2352) so UI should stay in sync.
- How to test: Toggle off between placing and acknowledgement; reload map/reconnect with toggle on and check HUD state vs expectation.
- Suggested fix: Document the semantics in the header; if toggle-off should cancel, clear pending there.

### [S8] Clock resolution: float `window_time` timestamps — Severity: Low (suspected); Category: time handling
- Location: lines 25, 103-113, 123, 261-266.
- Evidence: `created`/`now` are `double` but `window_time()` is declared `float` (window.h:172), so resolution coarsens with uptime (still far below the 10s timeout for realistic sessions). The original non-monotonic-clock claim is withdrawn: implementations are `glfwGetTime()` (window.c:457-458) and an SDL performance counter (window.c:1019-1022 comment), i.e. monotonic sources.
- Why suspected: The practical consequence is timestamp ties feeding F2's eviction, already confirmed there; expiry itself is not threatened by float resolution.
- How to test: Long-uptime session pending behaviour.
- Suggested fix: Sequence numbers for ordering (F2) and a monotonic double clock if available.


## Gameplay / physics / feel risks
- No physics/collision code here. Feel risks are lighting-selection effects: only the nearest 16 lights within 50 blocks are submitted, ranked purely by centre distance (lines 272-293) with no frustum, occlusion, radius/intensity weighting, or hysteresis; the 50-block centre cull also ignores the 10-13 block radius, so a light illuminating nearby surfaces can pop out at 50 blocks from the camera even though its lit geometry is still visible. In dense builds, lights behind the camera or underground can consume slots, and the 16th/17th boundary will pop/flicker as the camera moves or as swap-remove changes tie order. Radius 10.0-13.0 and intensity 1.15-1.80 scale with peak (lines 248-249), but colour is peak-normalized (lines 205-207), so a (1,0,0) pick glows as saturated as (255,0,0) apart from radius/intensity; pure black becomes cool white (lines 195-201) — deliberate per comments, but worth a design sanity check. Cross-ref F1 (jank), F2 (missing glow in bulk builds), S2/S3 (ghost/seam inconsistency).

## Suggestions (not bugs)
1. Spatial index / chunk buckets for records (also fixes F1): benefit is bounded per-frame/per-edit cost; moderate effort, needs care to keep mutex discipline.
2. Cull before colour math in prepare and cache normalized colour/radius/intensity in the record at insert/recolour time: small effort, removes per-frame divisions/`roundf` for far records.
3. Selection hysteresis or fade for the 16-light boundary (e.g. keep previously selected lights unless beaten by a margin): reduces popping; small effort, slight risk of stale lights.
4. Shrink or free the records array in `clear` when capacity is far above count (or cap retained capacity): returns peak memory on disconnect/map change; trivial, tiny realloc cost on next placement. Currently clear retains peak allocation for the whole session (lines 171-177).
5. Check `pthread_mutex_lock/unlock` return values in debug builds (assert): catches recursive-use deadlocks early; trivial. No re-entrant call under the lock was found in this file (`window_time` at line 123 is called with the lock held, but its implementations are plain clock reads, window.c:457-458 and 1019-1022, so no callback risk was found).
6. Header documentation of contracts: sentinel colour (mirrors `map_set`'s air value), collect truncation (F6; inclusive bounds already documented at glowing_blocks.h:56-58), toggle/clear semantics, `rgb` non-NULL: prevents S3/S6/S7 class of caller bugs; trivial effort.

## Cross-file checks
- glowing_blocks.h:14-15 (`GLOWING_BLOCK_FRAME_LIGHTS 16`, `GLOWING_BLOCK_LIGHT_RANGE 50.0F`), 38-49 (note/confirm/map_changed/clear/deinit/prepare prototypes and comments), 51-60 (`light_color` peak may be NULL; collect inclusive-box snapshot for worker-thread mesher) — confirms selection array sizing (no zero-capacity UB) and API shapes.
- chunk.c:582 (`CHUNK_GLOWING_MAX 64`), 584-589 (collect with exact inclusive chunk-column bounds), 610 (`glowing_blocks_light_color(..., NULL)`) — proves F6 truncation cap and resolves S3 inclusive-bounds doubt; wrapped-copy meshing not verified, hence narrowed S3.
- network.c:2070-2082 (local-player build/block-line note, including per-block loop supporting F2), 406-408/438-440/454-456/2788-2790 (`map_set` then confirm only for local player), 2198,2336,2448,2627 (clear on disconnect/join/session reset) — establishes note/confirm/clear call sites and local-identity filtering (narrows S2); construction of the noted `color` variable not in consulted snippets, hence S4.
- map.c:904-907 (`color == 0xFFFFFFFF` is `map_set`'s air sentinel, else `rgb2bgr(color)`), 914 (`glowing_blocks_map_changed(x, y, z, color)` at end of `map_set`), 735,1068 (clear on map init/load) — sentinel is a reserved map-layer value, removing original S1; every `map_set` reconciles the registry, narrowing S2.
- hud.c:5390-5392 and lighting.c:1212-1214 (low byte = R) — internal colour convention matches `light_color`, weakening S4.
- main.c:1198 (prepare per frame with camera), 2356 (deinit at shutdown) — lifecycle for S5/S7; submission order relative to lighting queue reset not read.
- map.c:50-52 (`map_size_x/y/z` initializers 512/64/512); src-wide grep found no `map_size_x` writer — original S5 map-resize race withdrawn.
- window.h:172 (`float window_time(void)`), window.c:457-458 (`glfwGetTime()`), 1019-1022 (SDL performance-counter comment) — monotonic clock, float resolution only (S8/F2).
- lighting.h:70-71 (`lighting_submit_point` prototype), lighting.c:918,920 (same nearest-wrapped-image formula) — wrapped positions outside canonical bounds appear to be an accepted convention.

## Coverage statement
- Read every line of src/glowing_blocks.c, lines 1-302 (302 lines, 11677 bytes), in one numbered pass; block table above tiles 1 to EOF with no gaps.
- Cross-file evidence is limited to the grep snippets listed above; no other file was read in full. Packet-identity filtering, chunk collect capacity/bounds, the air sentinel, and `window_time` monotonicity were verified in pass 1; coordinate validation, noted-colour construction, wrapped-copy meshing, lighting-queue behaviour with NaN positions, and shutdown/threading order could NOT be verified and are labelled suspected where relevant.
- No runtime testing was performed; severities for F2/F3/F6 assume the looping network caller, frame-driven expiry, and >64-per-chunk placement behave as the consulted lines indicate.

## Verification pass 1
- Source lines re-read: 302; findings checked: 13 (F1-F5, S1-S8, plus gameplay/suggestions); corrections: 11 grouped — (1) header verdict and coverage-table ID references updated for consistency; (2) F2 tie wording made precise (earliest-encountered minimum, slot 0 when all equal); (3) F5 broadened to `view_y` NaN and insertion-order corruption; (4) S3 truncation promoted to F6 and S3 narrowed to seam-wrap only; (5) S1 removed; (6) S2 downgraded Medium->Low and narrowed by `map_set` feed/local-player filtering; (7) S4 evidence updated with internal low-byte=R helpers; (8) S5 narrowed to post-deinit reuse; (9) S8 narrowed to float-clock resolution; (10) gameplay 50-block range-pop added and suggestions 5/6 fixed; (11) cross-file checks and coverage statement updated to pass-1 grep evidence.
- False positives removed/downgraded: S1 wholly removed (`0xFFFFFFFF` is `map_set`'s reserved air sentinel, map.c:904-907,914); S3 inclusive-bounds subclaim withdrawn (documented glowing_blocks.h:56-58, exact caller bounds chunk.c:587-589); S5 unsynchronized `map_size_x` race withdrawn (no writer found in src, only initializer map.c:50); S8 non-monotonic-clock subclaim withdrawn (glfwGetTime/SDL performance counter, window.c:457-458,1019-1022). Severity downgrade: S2 Medium->Low.
- Missed findings added: none (F6 is a promotion of S3's truncation claim, proven by chunk.c:582,587-589, not a newly missed bug).
- Coverage fixes: none to ranges — table tiles 1-302 contiguously and block names/ranges match source; only finding-ID references in three rows updated.
- Remaining unverified: construction/origin of the noted `color` variable (S4), removal paths bypassing `map_set` (S2), wrapped-copy chunk meshing at seams (S3), coordinate validation and `rgb` contract (S6), toggle/clear intent (S7), shutdown/threading order (S5), downstream lighting effect of NaN lights (F5), and runtime frequency of >128 pending / timestamp ties (F2).
