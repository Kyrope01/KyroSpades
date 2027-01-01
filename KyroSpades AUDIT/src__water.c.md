# Audit: src/water.c
- Lines/bytes: 1525 lines, 71973 bytes. Role: optional enhanced water surface — a worker thread computes per-cell reflection/seabed colors into a cache, the main thread publishes dirty rows to a render snapshot, tessellates flat/vertex-wave/tiled-wave quads (with a cached mesh on the Core path), and draws them with a custom GLSL 330 program (Fresnel, ripple normals, lights, shadows, fog) or a CPU-animated fallback. Overall risk: **Medium** — no confirmed crash in normal configurations (512×512×64 map, sane settings), but snapshot-trust logic can show phantom/missing water after edge edits, several float/setting values reach float→int conversions unvalidated, and there are conditional deadlock/OOB/normal-attribute hazards that depend on caller/context contracts not visible in this file.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-37 | License, includes | GPL header; math/pthread/stdlib + engine headers | OK; pthread unconditional (portability note in Suggestions) |
| 38-51 | Tuning defines | Ray steps 96, cell budget 4096/16384, tile 16, refresh/recenter thresholds | OK; thresholds feed F7 |
| 52-106 | Core vertex shader | Wave displacement (vertex mode), clamp at `world.y-0.95`, world pos/normal varyings | S4 (zero normal), S8 |
| 107-254 | Core fragment shader | Shimmer hash, ripple normal, PCF shadow, Fresnel, 4 lights + flashlight, fog | S6, S8 |
| 255-337 | `wr` state, locks, fwd decl | Worker cache vs render snapshot, dirty rows, seabed cache, mesh-cache metadata, job snapshot; `water_lock`, revision lock | S5; dead `snapshot_has_surface` |
| 338-352 | `water_reset_uniforms` | Resets own uniform locations to -1 | OK |
| 353-407 | `water_init` | Resets stop/pending if no thread; compiles shader, validates own uniforms, deletes program on contract failure | S4 (retry/context), log-spam on repeated failure |
| 408-447 | `water_deinit`, `water_gpu_supported` | Stop+signal+join worker, destroy GL, free all buffers, `memset(&wr,0)`; program-presence query | S1-adjacent (blocking lock), resurrection if called out of contract |
| 448-487 | Revision counter, `water_invalidate` | Bump revision; zero caches/snapshot/seabed/dirty under `water_lock`, clear complete/mesh-valid | S1 |
| 488-519 | Enabled/snapshot queries, `water_span`, `cell_hash` | Surface on if shader or waves and map x/z > 0; span from render distance clamped [64,512] and ≤ max(map); hash | F5/S5 (ready flag), S2/S7 (span) |
| 520-598 | `reflect_raycast`, wrap/align helpers | Voxel DDA upward from `WATER_LEVEL`, wrapped x/z, shade by axis; modulo wrap, fast wrap, align-up | OK for positive sizes; S3; tie-axis nit |
| 599-632 | Seabed color (+no-cache) | Scan y=`WATER_LEVEL-1`..0 for first solid, cache with 0 sentinel; no-cache variant for main thread | S3; sentinel nit |
| 633-723 | `water_cell_compute`, `water_mark_row_dirty` | Non-reflective seabed/fog blend, or reflected ray + Fresnel-ish blend + sun specular; dirty-row marking | S2 (rd/fog NaN paths mostly degrade, casts remain) |
| 724-795 | `water_gl_ensure`, `water_buffers_ensure` | Create tessellator/displaylist with normals iff program exists at that moment; (re)alloc 6 buffers on map-size change, all-or-nothing on OOM | F5, S4 |
| 796-872 | `water_row_offset`, `water_slice` | Center-out row order; per-row circle clip, map read lock, size check, probe air at `WATER_LEVEL`, compute color, mark dirty; seabed cache cleared on revision change | F1, F6 |
| 873-972 | `water_worker`, `water_reflection_pass` | Worker holds `water_lock` for whole slice, condvar handshake; main trylocks, ensures buffers, publishes snapshot, detects view/mode/map/fog/rd change, queues job, lazy thread create | F6, S1; thread-create failure silent |
| 973-1044 | Animated/sunlit color, `water_sample_surface_cell` | Temporal shimmer, sun dimming; trusted-snapshot fast path vs live map probe vs fallback seabed blend | F1, F3 |
| 1045-1285 | `water_render_tile` | Per-16×16-tile tessellation: flat, CPU/GPU vertex waves with cached corner heights, tiled solid-block waves with averaged color and 5 faces | F4, F7, S7 |
| 1286-1341 | `water_snapshot_refresh_locked`, mesh-view check, quad count | Publish invalidated/dirty rows, set snapshot-complete, bump snapshot revision; rotation-epsilon compare; last quads | F1, F5, S5 |
| 1342-1525 | `water_render` | Mesh-rebuild decision, frustum-culled tile scan under map read lock, program/uniform/lighting/shadow setup, polygon-offset/cull save-restore, draw, state restore | F2, F3, F7, S9 |

## Confirmed bugs
### [F1] Snapshot marked "complete" although sweep only probed the render-distance circle — stale dry/surface state trusted after edge edits — Severity: Medium; Category: logic/visual
- Location: 831-866 (circle clip), 1320-1323 (complete flag), 1012-1022 (trust), 1390-1391.
- Evidence: `float w2 = rd * rd - dz * dz; if(w2 < 0.0F) continue;` … `wr.snapshot_complete = true; wr.snapshot_complete_revision = wr.seen_map_revision;` and trusted path `if(known && trust_snapshot) { if(!(wr.render_state[idx] == WATER_CELL_SURFACE)) return false; … }` with no live probe.
- Why wrong: a "complete sweep" visits span rows but only probes cells inside the rd circle around the job camera; known cells outside that circle keep pre-edit state. Completion is recorded against the new map revision, so those cells become trusted ground truth.
- Trigger: cell known dry from an earlier position; block edit turns it into water (or vice versa) while it is outside the current rd circle but inside span; sweep completes; camera moves toward it (view change re-queues a sweep but `snapshot_complete`/revision still match, so trust stays on) before the worker re-probes that row.
- Effect: missing water hole or phantom water quad at the approaching edge until that row is re-probed and published; exactly the artifact the trust path was meant to avoid.
- Suggested fix: track probed coverage (e.g. clear `state` to UNKNOWN for cells/rows not probed when revision changes, or a per-row probed-interval mask), or only trust cells within the circle/span actually swept at `snapshot_complete_revision`; simplest correct option: on map-revision change in `water_reflection_pass`, memset `state`/`render_state` to UNKNOWN (colors may stay) so unprobed cells fall back to live probing.

### [F2] Empty mesh result is never cached — full span rescan every frame on dry/culled views — Severity: Low; Category: hot-path performance
- Location: 1416-1419. Evidence: `if(!n) { wr.mesh_valid = false; return; }`
- Why wrong: on the Core flat/GPU-wave path the mesh cache exists to avoid rescanning, but a zero-quad result forces `rebuild_mesh` next frame forever.
- Trigger: enhanced water enabled, camera over dry land / all water frustum-culled / map-size mismatch during rebuild.
- Effect: per-frame scan of up to span² cells (512² = 262k sample checks worst case; frustum culling reduces this when looking away, not when looking at dry terrain), plus map read lock held for the scan.
- Suggested fix: cache the empty result (`mesh_valid = true` with `last_quads = 0` and same metadata update as 1487-1497, skipping only the upload/draw), so existing invalidation criteria (camera/orientation/snapshot/map revision) re-trigger a scan when something changes.

### [F3] Core build without a water program freezes shimmer and sun dimming in the cached mesh — Severity: Medium; Category: visual/feature silently degraded
- Location: 1368-1380 (rebuild criteria), 1118-1119/1171-1181 (CPU animation only when `!water_program`).
- Evidence: `bool cpu_wave_animation = waves_enabled && (!water_program || settings.water_wave_mode == 1);` — with waves off and no program, `rebuild_mesh` depends only on camera/orientation/projection/snapshot/map/rd.
- Why wrong: in that configuration vertex colors bake `water_animated_color(render_time)` and `water_sunlit_color(sun_scale)`, but neither time nor sun scale is a rebuild criterion (the comment at 1382-1384 acknowledges this for non-Core, which rebuilds always, but the Core-no-program case is missed).
- Trigger: OPENGL_CORE build on GL < 3.3 or shader compile/contract failure (both explicitly supported fallbacks, 366-375), waves off, player standing still while time/sun changes.
- Effect: water shimmer frozen and brightness stuck at build-time sun until the player moves ≥2 blocks, rotates past epsilon, or a snapshot publishes; then it jumps.
- Suggested fix: `bool cpu_animated_colors = !water_program;` and include it in `rebuild_mesh` (rebuild per frame like non-Core), or add sun-scale/time-bucket to the mesh metadata comparison.

### [F4] Tiled-wave geometry extends beyond the sampled/clipped region and covers dry cells — Severity: Medium; Category: visual/geometry
- Location: 1142-1145 (sampling caps), 1195-1230 (geometry).
- Evidence: sampling loops stop at `(z + dz2) < zb` / `(x + dx2) < xb`, but faces are emitted with `float w = (float)ts;` full width from the origin, e.g. top `(float[]){x, yw, z, x, yw, z+w, x+w, yw, z+w, x+w, yw, z}`.
- Why wrong: at span/render-distance/tile edges the last origin's quad overshoots `x1`/`z1`/`xb`/`zb` by up to `ts-1` blocks into unsampled space; likewise a tile with only 1 of `ts*ts` water cells (acount>0) draws a full solid block over the dry cells, including shoreline terrain.
- Trigger: wave mode 1, tile size 2-4, shoreline or view edge not aligned to tile size.
- Effect: water slab overhanging land/void at shores and past the fog/render edge; side faces visible where no water was sampled. (Partial-tile coverage may be partly intended "solid unit" behavior, but overshoot past the clip bounds is not sampled at all.)
- Suggested fix: clamp emitted width/depth to the sampled extent (`min(ts, xb-x)`, `min(ts, zb-z)`) and/or require a majority/all cells water before drawing a full tile; keep side faces only on the clamped boundary.

### [F5] `snapshot_complete` not cleared on buffer resize or allocation failure — stale "ready" state — Severity: Low; Category: state/API contract
- Location: 738-758 (resize branch clears `refresh_initialized`/`mesh_valid` but not `snapshot_complete`), 768-783 (OOM path), 498-500 (`water_snapshot_ready` returns the flag raw).
- Evidence: resize frees all buffers and zeroes sizes, then allocates zeroed buffers; `snapshot_complete` and `snapshot_complete_revision` retain pre-resize values. Same after calloc failure (buffers NULL).
- Why wrong: header contract (water.h:48-50, per grep) presents ready as "render no longer needs to probe"; after a resize/OOM nothing has been swept for the new map. Internal impact is partly mitigated because zeroed state is UNKNOWN, so `water_sample_surface_cell` still probes, and trust also requires revision equality — but any external consumer of `water_snapshot_ready()` is lied to, and partially-published rows after resize are trusted under the old completion (compounds F1).
- Trigger: map size change or OOM in `water_buffers_ensure` without `water_invalidate`.
- Effect: incorrect ready signal; possible trusted partial snapshot.
- Suggested fix: `wr.snapshot_complete = false;` in both the resize branch and the OOM path (and arguably whenever `water_buffers_ensure` reallocates).

### [F6] Slice budget counts only surface cells — dry slices scan the whole span while holding `water_lock` — Severity: Low; Category: performance/locking
- Location: 824, 852-860. Evidence: `budget--` only inside `if(map_isair_nolock(...))`; loop condition `rows_processed < rows_to_process && budget > 0`.
- Why wrong: with few/no surface cells one slice processes all `span` rows × ~2·rd width (worse if rd > span/2, since row width follows rd, not span: 835-838), each cell doing a modulo wrap + map probe, all while the worker holds `water_lock` (876-883) and re-acquiring the map read lock per row.
- Effect: `water_reflection_pass` trylock fails that frame (skips publish/queue), and blocking acquirers (`water_invalidate`, `water_deinit`) stall for the slice; on a dry map the "budget" provides no bound at all.
- Suggested fix: decrement budget per visited cell (or per row width), and clamp row width to span; optionally use `water_wrap_fast`/incremental wrap in the slice as the render path already does.

### [F7] Cached mesh bakes frustum + rd-circle culling; movement/rotation thresholds leave a missing edge crescent — Severity: Low; Category: visual
- Location: 1370-1380 (reuse criteria), 1407-1411 (frustum cull baked in), 1087-1104 (per-row circle clip baked in).
- Evidence: reuse while camera moves <2.0 blocks / <0.25 height and view rotation elements change ≤0.01; comment at 47-49 argues the span ring covers translation, but the per-cell rd circle and per-tile frustum test are evaluated at build-time camera.
- Why wrong: moving 1.9 blocks toward distant water brings cells within rd that were circle-clipped at build; rotating just under epsilon (≈0.01 rad ≈ 1.3 blocks at rd=128) exposes a frustum-edge wedge that was culled. Combined sub-threshold translation+rotation+height changes add up.
- Effect: transient missing/fog-edge water strip at the far edge until a threshold trips; mostly fog-masked, hence Low.
- Suggested fix: build the cached mesh with an expanded circle/frustum margin (e.g. rd + recenter distance, frustum size + margin) so reuse thresholds are covered, or tighten epsilon when rd is large.

## Suspected issues / needs runtime test
### [S1] Possible deadlock: `water_invalidate` blocking on `water_lock` while worker waits for map read lock — Severity: High (suspected); Category: threading
- Location: 462-486 vs 840-845/876-883. Evidence: worker holds `water_lock` for the whole slice and calls `map_read_lock()` per row; `water_invalidate` does a blocking `pthread_mutex_lock(&water_lock)`. Grep shows `water_invalidate()` called from map.c:1069 and `water_map_changed()` from map.c:913, but not whether those call sites hold the map write lock.
- Why suspected: if invalidate is invoked under the map write lock, the writer waits for `water_lock` while the worker (holding it) waits for the map read lock — classic lock-order inversion deadlock. Same shape for `water_deinit` if ever called under that lock.
- How to test: inspect map.c around 913/1069 for lock scope (outside this audit's one-grep budget to confirm), or run map-load/edit stress with lockdep/helgrind-style instrumentation and a watchdog.
- Suggested fix if confirmed: make invalidate non-blocking (set an atomic invalidated flag + revision bump, apply zeroing in `water_snapshot_refresh_locked`), or drop the map write lock before calling it; never hold `water_lock` across `map_read_lock` acquisition without a documented global order.

### [S2] Unvalidated float→int conversions for render distance / camera / fog — Severity: Medium (suspected); Category: UB/edge input
- Location: 507 `int span = (int)(settings.render_distance * 2.0F) + 8;`, 671-673 (divide by `wr.job.rd`, cast), 829/837-838, 1101-1104, 1396-1399 (`(int)camera_x` etc.), 655/1042 (`(int)fminf(r,255)` with NaN fog).
- Why suspected: NaN/Inf/huge `render_distance` or camera coordinates make these conversions UB in C; negative rd still yields span 64 and draws (circle uses rd²). Grep showed config import of the water settings (config.c:678-684) but not the clamp arguments, and glx.c:2040 defensively checks `isfinite(settings.render_distance)`, suggesting non-finite values are considered possible elsewhere. `rgba()` masks channels (common.h:144), so color overflow wraps rather than corrupts — but `water_sunlit_color` (991) passes float directly into the macro's `(unsigned int)` cast, UB for negative sun.
- How to test: set render_distance to `nan`/`inf`/`1e30`/`-5` in config, enable water, observe crash/garbage under UBSan (`-fsanitize=float-cast-overflow`).
- Suggested fix: sanitize once per pass: `rd = isfinite(rd) ? clamp(rd,0,512) : 128;` in `water_span`/render/reflection, guard camera casts, clamp colors with `fminf(fmaxf(v,0),255)` and reject NaN fog.

### [S3] No `map_size_y` guard before probing y=`WATER_LEVEL` — Severity: High (suspected, degenerate maps only); Category: OOB
- Location: 489-496/1347-1350 check only x/z > 0; probes at 856, 1020, seabed scan 611/627 (y=0). Cross-file: `WATER_LEVEL` is `1.0F` (water.h:26); `map_isair_nolock` (map.c:859-860) does no bounds check and inverts y as `map_size_y - 1 - y`.
- Why suspected: if a server/custom map had `map_size_y <= 1`, probing y=1 passes a negative inverted index into libvxl; `map_size_y == 0` also breaks the seabed y=0 probe. Default is 64 (map.c:51), so this needs a malformed map to trigger.
- How to test: load/generate height-1 and height-0 maps (if the loader permits) with water enabled under ASan.
- Suggested fix: require `map_size_y > (int)WATER_LEVEL` in `water_surface_enabled` and `water_render`.

### [S4] GL objects created before the shader program exists keep the wrong vertex format — Severity: Medium (suspected); Category: GL state/API order
- Location: 725-735. Evidence: `has_normals = water_program != 0;` at first `water_gl_ensure`, then `wr.gl_init = true` forever (until deinit); shader reads `a_Normal` at location 3 (70) and `normalize(...)`s it (104).
- Why suspected: if `water_render`/`water_reflection_pass` runs before a successful `water_init` (or init is retried after a failure, or the GL context is recreated — `water_init` early-returns `true` if `water_program` is merely nonzero, 363-364), the tessellator/displaylist lack normals; the attribute then defaults to (0,0,0,1) and `normalize(0)` is undefined/NaN, potentially black/invisible water. Grep shows `water_init()` at main.c:1966, likely before the frame loop, so this may be latent only. Reverse case (program present, then fallback draw with default shader expecting normals) depends on glx displaylist behavior not verified here.
- How to test: call render/reflection once before init in a test harness; also simulate context loss/recreate without deinit.
- Suggested fix: record the format `gl_init` was created with and recreate tess/dl when `water_program` presence changes; clear `water_program`/`gl_init` on context recreation.

### [S5] Unsynchronized reads of shared state — Severity: Low (suspected); Category: data race
- Location: 498-500 `return wr.snapshot_complete;`, 1339-1341 `return wr.last_quads;`, 489-496 settings/map-size reads. `water_surface_enabled` is called from chunk.c:114 (worker context per the comment at 491-492).
- Why suspected: these read main-thread-written fields without `water_lock`/atomics; benign on x86 in practice (stale bool/size_t), formally UB and could tear on 32-bit for `size_t`.
- How to test: ThreadSanitizer build exercising chunk meshing + water toggles.
- Suggested fix: make `snapshot_complete`/`last_quads` `_Atomic`, or document main-thread-only and audit callers.

### [S6] Shader `smoothstep`/`normalize` undefined cases copied from lighting — Severity: Low (suspected); Category: GLSL
- Location: 217-218, 234-235 `smoothstep(u_SpotColorCone[i].w, mix(...,1.0,0.15), …)`; 218 `normalize(ci.rgb)`, 235 `normalize(u_FlashlightDirection.xyz)`.
- Why suspected: if cone cosine ≥ 1, edge0 ≥ edge1 and GLSL results are undefined; zero direction vectors normalize to NaN and can poison the fragment color. Same pattern exists in lighting.c (grep 222/238 etc.), so packing presumably guarantees cone < 1 and nonzero directions — not verified within budget.
- How to test: force spot/flashlight uniforms to cone=1 / zero direction in a debug build.
- Suggested fix: `float e1 = max(mix(e0,1.0,0.15), e0 + 0.001);` and length-guard the normalizes as done elsewhere in the shader (186, 199).

### [S7] Render distance > 256 silently truncates water; invalid wave mode disables displacement — Severity: Low (suspected); Category: settings contract
- Location: 510 `span = min(span, 512);` (half-span 256 regardless of rd), 1129/1235 mode handling, shader 93 `u_WaveMode < 0.5`.
- Why suspected: if settings allow rd > 256, terrain renders farther than water. If `water_wave_mode` is anything other than 0/1 (config import at config.c:683, clamp not seen), CPU treats ≠1 as vertex mode while GPU displacement requires mode < 0.5 and mesh caching assumes GPU animation — mode 2 gives a flat cached mesh with only ripple normals: waves silently mostly off. CPU wave amplitude is also unclamped (1065) while GPU clamps intensity to [0,5] (85), so out-of-range intensity diverges between paths and can spike tile geometry (only the floor is clamped, 1194).
- How to test: rd=384 over ocean; wave_mode=2; intensity=100/-1 in each mode.
- Suggested fix: clamp mode to {0,1} and intensity to the shader's [0,5] at the water boundary; document/enforce the 256 water radius or scale span cap with rd.

### [S8] Float time precision over long sessions — Severity: Low (suspected); Category: feel
- Location: 1355 `float render_time = (float)window_time();`, shader time uses 84/137/178, CPU 978/1077-1079.
- Why suspected: after ~a day of uptime float ulp at 86400 s is ~0.008 s and grows; sine arguments built from it will step/jitter instead of flowing, on both CPU and GPU paths.
- How to test: stub window_time to large values (1e5, 1e6) and watch wave/shimmer smoothness.
- Suggested fix: wrap time modulo a common period (e.g. `fmod` by a large multiple of 2π-compatible period per frequency set, or pass `fmod(now, 3600)` consistently to CPU and GPU).

### [S9] Flat water invisible from below when culling is on; waves toggle changes it — Severity: Low (suspected); Category: visual
- Location: 1481-1483 disables `GL_CULL_FACE` only `if(cull_was_enabled && waves_enabled)`; flat quad winding at 1271-1272 is single-sided.
- Why suspected: swimming under flat (waves-off) water, the surface is backface-culled and disappears, while waves-on keeps it — inconsistent, unless the caller disables culling or another pass draws the underside (not verifiable in this file).
- How to test: camera below `WATER_LEVEL` looking up, waves off vs on.
- Suggested fix: disable culling for water unconditionally (one surface, cheap) or emit a downward-facing quad when camera_y < WATER_LEVEL.

## Gameplay / physics / feel risks
No gameplay physics here (pure rendering; swimming/buoyancy live elsewhere). Feel/visual risks are F1 (edge holes/phantom water after edits), F3 (frozen shimmer/sun on fallback path), F4 (tile overhang at shores), F7 (far-edge crescent while moving/rotating slowly), S7 (mode/intensity setting traps), S8 (long-session wave jitter), S9 (surface vanishing from underwater). Reflection color is view-dependent but updates in center-out row slices over multiple frames (budget 16384 cells/frame), so fast camera motion shows gradually refreshing reflection bands — mitigated by preserving old colors (909-912) and by trust falling back to live probes only on revision change. Wave displacement is visual only and clamped above the seabed zone (97-100, 1194, 1257), so it cannot interpenetrate shore faces below y+0.05; troughs can still open see-through gaps at grazing angles since vertex mode has no side faces.

## Suggestions (not bugs)
1. Use `water_wrap_fast` or incremental wrapping in `water_slice` (853) and `reflect_raycast` (562-563): the file already documents modulo-per-cell cost (582-587) but the worker still pays two divisions per cell plus two per ray step. Benefit: cheaper slices, shorter lock hold. Risk: low.
2. Remove or implement `snapshot_has_surface` (282, only ever set false at 789) and log `pthread_create` failure (952-955, currently silent retry every pass). Benefit: less dead state, diagnosable thread failure. Risk: none.
3. Seabed cache sentinel: a legitimately zero block color (`rgba(0,0,0,0)`) is recomputed every slice (604-608). Use a separate validity bitset or store `result | 0xFF000000`. Benefit: tiny perf. Risk: low; check alpha semantics of map colors first.
4. DDA tie-breaking in `reflect_raycast` (542-557): equal `tmax` values pick y/z over x, skipping the corner cell. Advance all tied axes or pick the entered cell consistently. Benefit: fewer reflection leaks through diagonal corners. Risk: low, visual only.
5. Fragment cost: enhanced path does 9 shadow taps + 6 ripple cosines + 4-light loop per fragment even at full fog. Early-out to fog color when `fog_distance` saturates, and skip shadow taps when `visibility` cannot matter. Benefit: fill-rate on weak Core GPUs. Risk: low-medium, needs visual diffing.
6. Sun tint uses only `u_SunColor.r` as a scalar (197, 248): if sun color is ever non-grayscale, water loses the tint. Multiply by the vec3. Benefit: correctness under colored sunsets. Risk: changes current look; gate behind visual check. Also note unconditional `#include <pthread.h>` (21) — fine for current targets, a portability shim would be needed for native Windows.

## Cross-file checks
One batched grep over `src/` (definitions/call sites only, no whole files read):
- water.h:26 `WATER_LEVEL 1.0F`; water.h:30-56 API declarations incl. snapshot-ready contract — used for S3/F5.
- common.h:125-151 `min`/`max` macros (double-evaluating, no side-effect args found in this file) and `rgba` channel masking + `red/green/blue/alpha` — used for S2 color-wrap analysis.
- map.c:50-52 default sizes 512×64×512; map.c:859-864 `map_isair_nolock`/`map_get_nolock` no bounds check, y inverted — S3. map.c:913 `water_map_changed()`, map.c:1069 `water_invalidate()` call sites (lock scope not shown) — S1.
- config.h:45,81,138-142 setting types; config.c:597,678-684 import sites (clamp arguments not in grep output), config.c:1315-1472 menu entries — S2/S7 left as suspected for this reason.
- main.c:486 `water_render()`, 1281 `water_reflection_pass()`, 1966 `water_init()`, 2346 `water_deinit()` call sites only — ordering not verified, hence S4 suspected. main.c:2494-2498,2567-2572 test/preset values (rd=128, intensity=2).
- chunk.c:91-114 `water_surface_enabled()` from chunk meshing — S5. camera.c:854/camera.h:91 `camera_CubeInFrustum(x,y,z,size,size_y)` signature; chunk.c:334 uses same y=0 pattern — frustum call at 1409 judged consistent.
- glx.c:103,791,1112,1142-1144 current-program/displaylist behavior hints; matrix.c:120-131 `matrix_upload` program dependence; tesselator.c:39 create signature (void, failures unreportable) — GL restore analysis at 1458-1524.
- lighting.c:197-245,318-377,428-515 same spot/flashlight shader pattern as this file's fragment shader — S6 judged inherited, packing ranges not verified.
- glx.c:2040 `isfinite(settings.render_distance)` defensive check — supports S2 plausibility.

## Coverage statement
Read all 1525 lines of src/water.c in one numbered pass (1-1525), plus the single batched cross-file grep listed above. Not verified: bodies of engine APIs (map locking semantics and call-site lock scope, glx/tesselator/displaylist internals, lighting/shadow uniform packing ranges, config clamp arguments, main-loop call ordering), actual settings ranges from UI/config, libvxl behavior for out-of-range indices, and any runtime/GL behavior — items depending on those are labelled suspected with test steps rather than confirmed. No other files were read in full.
