# Audit: src/sky.c
- Lines/bytes: 450 lines, 22746 bytes.
- Role: Camera-oriented fullscreen sky/cloud shader plus weather-lightning state, bolt geometry generation, thunder trigger, point-light submission, and additive bolt rendering. It also owns lazy sky-program compilation and teardown. It does not modify the map, but it does modify substantial GL state.
- Overall risk verdict: **Medium-low; no confirmed memory-safety bug in-file.** Main risks are GL-state leakage on legacy paths, a bolt drawn through occluders, frame-rate-coupled RNG consumption, and several contract-dependent hazards (tiny maps, NaN inputs, caller draw order, context lifetime) that need cross-file/runtime confirmation.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-22 | Header, includes, sky program state | Includes; `sky_program`; 3-attempt compile latch state | F6, S9 |
| 23-36 | Lightning state | Flash/timer/RNG seed, bolt/branch/midpoint arrays, tesselator state | F5, S2, S12 |
| 37-49 | `lightning_rand/randf/weather_active` | xorshift32, `[0,1)` float, weather predicate requiring clouds+coverage+storm | OK; S8 coupling |
| 50-54 | `lightning_trigger_bolt` guard | Rejects non-positive map X/Z only | S1 tiny maps |
| 55-99 | Cloud-to-cloud bolt | Random centre/direction/length, clamped jagged points and 2 branches | F7, S1 |
| 100-143 | Cloud-to-ground bolt | Random strike, terrain height, random-walk points, 2 branches | F3, S1 |
| 144-151 | Bolt finalisation | Midpoint, `has_bolt=1`, local thunder sound | F7 |
| 152-174 | `lightning_update` | Flash decay, point light, timer, trigger | F4, F5, F10, S2 |
| 175-178 | `lightning_flash_intensity` | Returns raw flash | OK |
| 179-193 | `lightning_add_cube` | Six shaded faces, packed RGBA | F2 (all faces drawn) |
| 194-210 | `lightning_add_segment` | Interpolates cubes along segment, caps steps at 48 | F2, F8, S2 |
| 211-273 | `lightning_render_3d` | Rebuilds tessellation, additive draw, partial GL restore | F1, F2, F8, S6 |
| 274-287 | `cloud_weather_color` | Weather-priority cloud tint | OK |
| 288-304 | Shader headers/vertex shader | Core/ES/legacy variants, fullscreen clip position | S5, S11 |
| 305-372 | Fragment shader | Inverse-projection ray, gradient, sun glow, 24-step cloud march, lightning tint, alpha out | F8, S2, S3, S5, S7 |
| 373-437 | `sky_render` | Version/program gates, lazy compile, uniforms, quad, partial state restore | F6, F8, S6, S8 |
| 438-450 | `sky_deinit` | Deletes program/tessellator, resets some state | S9, S12 |

## Confirmed bugs

### [F1] Legacy/team-colour GL state is changed but not restored — Severity: Low; Category: GL state leak
- Location: lines 255-263, restore block 265-272.
- Evidence: `glDisable(GL_TEXTURE_2D); glDisable(GL_LIGHTING);` and `glx_set_team_color(1.0F,1.0F,1.0F);`, while restore only handles blend func/enable, depth, cull, depth mask, model matrix.
- Why wrong: On non-core, non-ES builds, texture/lighting enables that were on before the bolt remain off afterwards. Team colour is forced white with no saved value on programmable builds, though other in-tree users (e.g. model.c) set team colour before use and reset it to white, so that part only bites a caller relying on persistence.
- Trigger/effect: Any lightning frame followed by fixed-function textured/lit drawing, or team-coloured drawing that does not reset colour itself: untextured/unlit geometry or white team colour until something else reconfigures state. Exact victims depend on caller order.
- Suggested fix: Save `GL_TEXTURE_2D`/`GL_LIGHTING` enables (same preprocessor guards) and restore them; save/restore team colour if a getter exists, otherwise have `tesselator_draw` contractually reset it.

### [F2] Bolt ignores occlusion and draws every cube face additively — Severity: Low; Category: rendering/gameplay visibility
- Location: lines 184-192, 248-254.
- Evidence: all 6 faces are emitted; then `glDisable(GL_DEPTH_TEST); glDisable(GL_CULL_FACE); glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE);`
- Why wrong: Disabling depth *write* (line 252) is justified in the comment, but disabling depth *test* is not: the bolt is visible through terrain/buildings. With culling off, front/back/side faces of each cube all add, so brightness/shape depend on view angle and overlapping segment joints double-add.
- Trigger/effect: Strike behind a hill/building still shows at full strength; close bolts wash out to a thick white mass rather than a shaded voxel bolt.
- Suggested fix: Keep `GL_DEPTH_TEST` enabled (with depth mask off), enable culling; if seeing the flash through cover is desired, keep only the sky/light flash, not the bolt geometry.

### [F3] Ground-strike endpoint does not match sampled terrain — Severity: Low; Category: logic/visual
- Location: lines 104-123, 134-140.
- Evidence: `ground_y` is sampled at `(gx,gz)` (109), then interior points random-walk `cx/cz` by up to ±2.25 per step (116-117) and the final point keeps the walked `cx/cz` at `ground_y` (121-123).
- Why wrong: The actual ground-contact XZ can be several units from the sampled column; on slopes/edges the bolt ends floating above or buried in terrain. Branches likewise floor at the original `ground_y` while moving in XZ.
- Trigger/effect: Strike near a cliff/roof edge visibly misses the surface.
- Suggested fix: Ease jitter to zero at `t=1` (return to `gx,gz`), or resample `map_height_at` at the final/branch XZ and clamp Y to that.

### [F4] `dt` handling drops the point light at `dt==0` and fires a fresh strike after a hitch — Severity: Low; Category: timing/state
- Location: lines 152-173.
- Evidence: `if(dt<=0.0F) return;` precedes flash decay and `lighting_submit_point`; on a huge `dt`, timer expiry sets `lightning_flash=1.0F` and triggers regardless of overshoot, then resets timer to 4-13s.
- Why wrong: A paused/`dt==0` frame still renders the frozen bolt (render checks only flash) but submits no lightning light. After tab-out/hitch, instead of the pending strike being long past, a full-strength bolt+thunder fires on resume; elapsed intervals beyond one strike are discarded.
- Trigger/effect: Pause during flash loses illumination; alt-tab during a storm returns to an immediate strike.
- Suggested fix: Submit the light before the `dt<=0` early return (or from render); clamp effective `dt` for weather simulation and/or subtract overshoot from the next timer.

### [F5] Inactive-weather RNG consumption makes lightning frame-rate dependent — Severity: Low; Category: determinism/feel
- Location: lines 24-26, 164-166.
- Evidence: While weather is inactive, every `lightning_update` call executes `lightning_timer = 2.5F + lightning_randf()*4.0F;`. Seed is a fixed constant, never reseeded.
- Why wrong: The xorshift sequence advances per update call, not per second, so bolt shape/sound/first-strike delay after enabling weather depend on frame/update rate. Identical sessions also replay the same sequence modulo that consumption.
- Trigger/effect: 30 Hz vs 240 Hz clients/machines get different strike patterns; pattern is predictable across launches.
- Suggested fix: Only set the idle timer on the active→inactive transition (track previous state), and seed once from time/entropy if variety is wanted.

### [F6] Compile retry still latches after ~3 frames — Severity: Low; Category: error handling/feature loss
- Location: lines 17-21, 386-391.
- Evidence: Comment complains the old code latched on transient failure; new code increments attempts before compiling and stops at `SKY_COMPILE_ATTEMPTS 3`, with no time-based reset except `sky_deinit`.
- Why wrong: Three consecutive frames is ~50 ms at 60 Hz; any driver/context hiccup longer than that still removes the sky for the session, only slightly less eagerly than before.
- Trigger/effect: Transient shader-compile failure during startup/context recreation → permanent fallback sky until restart/deinit cycle.
- Suggested fix: Retry on a time budget (e.g. next attempt after 1s, doubling), or reset attempts when GL version/context generation changes.

### [F7] Thunder is instant, local, full-volume regardless of bolt distance/placement — Severity: Low; Category: audio/feel
- Location: lines 60-66, 102-107, 149-150.
- Evidence: Bolt centre is 18-52 units from camera (then clamped to map, possibly much farther if camera is outside), but `sound_create(SOUND_LOCAL, &sound_lightning[sound_idx], 0,0,0)`.
- Why wrong: No distance attenuation or sound-speed delay; a clamped/edge strike the player cannot see still thunders at full volume instantly with the flash.
- Trigger/effect: Spectator/out-of-map camera or strike behind terrain: disembodied thunder, no directional/distance cue.
- Suggested fix: Use world-positioned sound at the strike/midpoint, or delay+attenuate by camera distance; skip sound if the clamped bolt is far from the camera.

### [F8] Hot-path waste: per-frame uniform lookups, full bolt rebuild, fixed 24-step cloud march — Severity: Low; Category: performance
- Location: lines 201-209, 219-230, 340-364, 410-421.
- Evidence: 10 `glx_uniform_location` string lookups every `sky_render`; bolt tessellation cleared/rebuilt each rendered flash frame (19 segments; the 48-step cap would allow 5586 quads but generated segment lengths make that unreachable — realistically on the order of 10^2 cubes / several hundred quads, with `sinf` per cube); fragment shader marches 24 steps × 4-hash noise per pixel whenever coverage > 0, even at coverage 0.001 where density is almost never visible.
- Why wrong: Uniform locations are invariant per program; bolt geometry is static during the 0.31s flash (only alpha changes); cloud cost is fullscreen and coverage-independent.
- Trigger/effect: CPU driver overhead per frame, GPU cost on integrated/ES hardware, possible frame-time spike exactly during storms.
- Suggested fix: Cache uniform locations at compile time (invalidate in deinit); build bolt tessellation once per strike and vary alpha via colour/uniform if supported; scale cloud steps by coverage/resolution or skip march below a small epsilon.

### [F10] Point light lags the bolt by one frame on the triggering frame — Severity: Low; Category: timing/state
- Location: lines 160-173.
- Evidence: `lighting_submit_point` is submitted (160-163) before the timer check that sets `lightning_flash = 1.0F` and calls `lightning_trigger_bolt()` (169-172); main.c:3077-3078 calls `lightning_update` immediately before `display()`.
- Why wrong: On the strike frame the bolt geometry and sky `u_Lightning` tint render at full flash, but no lightning point light has been submitted yet; it first appears next update, by which time flash has already decayed.
- Trigger/effect: Every strike; one-frame mismatch between visible bolt/sky flash and scene illumination (ambient flash via `lightning_flash_intensity` partly masks it).
- Suggested fix: Trigger before the submission check, or submit again after triggering when a bolt fires.

## Suspected issues / needs runtime test

### [S1] Tiny maps: contradictory clamps can pass out-of-range coordinates to `map_height_at` — Severity: High if reachable, else Low; Category: OOB/edge case
- Location: lines 51, 65-66, 75-79, 106-109, 118-119.
- Evidence: Only `map_size_x/z <= 0` is rejected. For size < 8, `fmaxf(4.0F, fminf(size-4.0F, cx))` returns 4.0 even if that is ≥ size; for size ≤ 2, ground clamp returns `gx=2.0`, then `map_height_at((int)gx,(int)gz)` indexes outside the map (size 3-4 gives valid index 2). Point clamps similarly return 1.0 for size 1. Verified map.c:829-837: `map_height_at` itself does no bounds check, it delegates to `libvxl_map_gettop`, whose OOB behaviour is the remaining unknown; no in-tree assignment making maps tiny was found (defaults 512x512).
- Test: Load/create minimum-size maps (1×1, 2×2, 4×4, 7×7) in rain with clouds on, force strikes (or unit-test the clamp math), run under ASan. Confirm whether `map_height_at` bounds-checks internally — not verified here.
- Suggested fix: `clamp(v, lo, hi)` helper that handles `hi<lo` by returning `fminf(lo,hi)`/centre; require size ≥ 8 for bolts or clamp strike coords into `[0,size-1]`.

### [S2] NaN/degenerate inputs can poison flash, timer, ray, or sun glow until recovery — Severity: Medium; Category: numeric robustness
- Location: lines 153-172, 198-201, fragment lines 329, 333, 414.
- Evidence: `dt<=0` is false for NaN, so flash/timer become NaN and neither `>0.02` nor `<=0` fires while weather stays active; recovery happens when weather goes inactive (timer reset at 165) and a later strike sets flash=1 — not permanent, but meanwhile NaN flash also poisons sky `u_Lightning` (368) and, via lighting.c:43, daylight. In shader, `normalize(u_SunDirection)` with a zero vector and `normalize(...)` of a zero/singular-projection ray are undefined and typically NaN; `NaN * u_Daylight * u_Gradient` stays NaN even when those are 0, poisoning the whole sky. (Segment `len` NaN is not reachable via camera NaN: the `fminf`/`fmaxf` clamps discard NaN and yield finite points. `sun_dir` defaults to a non-zero vector at map.c:62 and no writer zeroing it was found.)
- Test: Inject NaN `dt`, zero `sun_dir`, and a degenerate projection in a debug build; check recovery next frame.
- Suggested fix: `if(!(dt>0.0F) || !isfinite(dt))` guard with light submission preserved (F4); pass a pre-normalised sun with zero-length fallback (lighting.c:128-133 maintains one, sky bypasses it); guard ray length in shader.

### [S3] Sky alpha contract unverified (draw order itself is correct) — Severity: Low; Category: integration
- Location: lines 248-264, 405-423, 369-371.
- Evidence: Sky is a fullscreen quad with depth test and blend disabled, so anything drawn before it would be overwritten — but verified main.c:1231-1233 explicitly draws sky before scene geometry, and the bolt is drawn inside `drawScene` (main.c:507), so the bolt is not painted over. Remaining issue: fragment alpha `1.0-cloud_opacity` is claimed to carry sun visibility to a flare pass, yet alpha is 1 anywhere without clouds (night, looking away from sun) — correctness depends entirely on how the flare pass and later world draws treat framebuffer alpha.
- Test: Inspect flare pass alpha sampling at night/away-from-sun.
- Suggested fix: Encode sun visibility only if that is truly the contract.

### [S5] GLSL ES precision/portability risks in sky shader — Severity: Medium; Category: portability/visual
- Location: lines 293-296, 341-356, 417.
- Evidence: Vertex shader leaves `v_Clip` at default (highp) precision while fragment declares mediump when highp is unavailable — varying precision mismatch can fail linking on strict ES 2.0 drivers. If it links, mediump inverse-view translation and `p.x += u_CloudOffset*8.0` (offset up to 1280 → +10240 units) quantise badly: cloud swimming/snapping far from origin or late in a session. The 1280 wrap itself is arithmetically seamless in exact math (noise argument shifts by exactly 256, matching `hash2`'s `mod 256`).
- Test: Run on a mediump-only ES device/emulator with strict linking; watch clouds after long uptime and at map corners.
- Suggested fix: Declare matching varying precision in both shaders; keep cloud offset in voxel/noise space and reduce modulo before adding large translations.

### [S6] Inherited GL state can silently break sky/bolt while returning success — Severity: Low; Category: GL state
- Location: lines 234-254, 398-409, 436.
- Evidence: Colour mask, scissor, stencil, polygon mode, and blend equation are neither saved nor set. `glBlendFunc` does not reset a non-additive blend equation for the bolt. If colour writes are masked, `sky_render` still returns `true`, so a caller using the return value to skip its fallback clear (main.c:1233 stores `sky_drawn`) could present stale pixels.
- Test: Grep callers for colour-mask/scissor/blend-equation use around sky/bolt draws; toggle each in a debug harness.
- Suggested fix: Set/restore colour mask and blend equation explicitly; document scissor as intentionally inherited if so.

### [S7] Uniform ranges are trusted; only config import was seen clamping them — Severity: Low; Category: input validation
- Location: lines 331, 355, 413-417.
- Evidence: Gradient/coverage are used raw in `mix`/threshold math; config.c:675/677 clamps imported values to [0,1] (config NaN becomes 1 via fminf/fmaxf NaN-discarding), defaults are 0.5, but UI setters via settings_tmp (config.c:1403/1421) ranges were not verified. Out-of-range values extrapolate zenith colour and cloud threshold; NaN fog/daylight would NaN the sky (S2). (`window_time()` is monotonic seconds-since-start in both window.c backends, so the negative-`fmod` concern does not apply.)
- Test: Audit all writers of `sky_gradient_intensity`/`sky_cloud_coverage`; try extreme values via settings UI.
- Suggested fix: Clamp at the uniform-upload site as defence in depth.

### [S8] Feature coupling may silently disable sky/lightning/cloud-speed — Severity: Low; Category: feature logic
- Location: lines 46-49, 382-385, 417.
- Evidence: Lightning requires `sky_clouds && coverage>0.01` in addition to a storm, so rain with clouds disabled produces no thunder/bolt even though the bolt is independent 3D geometry. On programmable builds, sky also requires `glx_default_shader_program()` to exist although it uses its own program. Cloud drift speed is hardcoded (`window_time()*0.05`); `sky_cloud_speed` appears only in config.c:554's skip-list of retired names excluded from config saving, i.e. deliberately retired rather than a live ignored setting.
- Test: Toggle clouds off during rain; break default shader only.
- Suggested fix: Decouple lightning from cloud rendering (or document it); drop/justify the default-program gate.

### [S9] Context loss/recreation without `sky_deinit` leaves stale GL objects — Severity: Medium; Category: lifecycle
- Location: lines 16, 34-35, 386-391, 439-449.
- Evidence: Program and tessellator are cached in statics with no context-generation check. If the GL context is destroyed/recreated without deinit, `sky_program` names a dead/foreign object and compile attempts may already be exhausted; conversely deinit after context destruction issues GL deletes with no context.
- Test: Exercise window/context recreation paths and check whether `sky_deinit` is always called first (verified main.c:2358: `sky_deinit()` runs before `glx_deinit()`/`window_deinit()` at shutdown; only a hypothetical mid-session context recreation without deinit remains).
- Suggested fix: Tie cached objects to a context generation counter from glx, or guarantee+assert deinit-before-context-loss.

### [S11] Shader variable named `distance` shadows a GLSL built-in — Severity: Low; Category: portability
- Location: fragment line 349.
- Evidence: `float distance = start + ...;` redeclares the built-in function name. Most compilers accept shadowing; strict/older drivers occasionally reject or warn.
- Test: Compile on legacy 120 and ES targets in CI with driver logs captured.
- Suggested fix: Rename to `march_dist` — zero-risk.

### [S12] `sky_deinit` resets only part of lightning state and does not latch off — Severity: Low; Category: lifecycle
- Location: lines 439-450.
- Evidence: Resets program/attempts/flash/has_bolt/tessellator, but not `lightning_timer`, RNG, points/branches/midpoint. `lightning_update`/`lightning_render_3d` have no deinited guard.
- Why suspected, not confirmed: The only in-tree call site is shutdown (main.c:2358, before glx/window teardown) and no caller updates/renders lightning after deinit or reinitialises sky in-session was found, so ghost lightning / immediate first strike after reinit requires a future lifecycle change.
- Test: Add a menu/reinit cycle that deinits then re-enables weather; check first-strike timing and post-deinit update behaviour.
- Suggested fix: Reset timer to the initial delay (and optionally RNG/points); add an explicit enabled flag if revival is ever intended.

## Gameplay / physics / feel risks
- No physics/collision in this file. Feel risks are F2 (bolt through cover, overbright), F3 (floating strike endpoint), F4/F5 (pause/hitch and frame-rate-dependent strikes), F7 (instant full-volume thunder), S8 (no lightning if clouds off).
- Bolt geometry is static for the whole ~0.31s flash with a linear decay and no flicker/re-strike envelope; alpha saturates for the first ~0.12s. Real lightning flicker would read better and mask the static geometry.
- Cloud march aliasing: at grazing angles `step_len` reaches ~13 units (320/24) while voxels are 8 units, so samples skip voxels — expect shimmering holes at the horizon; `abs(ray.y)<=0.001` also removes clouds entirely in a thin horizontal band, noticeable when the camera is inside the 96-128 layer looking level. Hardcoded 96-128 layer/top (112) assumes a tall world; on shorter/taller maps clouds/bolts may sit oddly relative to terrain, and ground above y=102 gets a bolt ending at the cap (line 110-111) inside the terrain.
- Sky-arc bolts flatten against map borders due to per-point clamping; ground bolts near borders similarly pile up at `x/z=1` or `size-1`.

## Suggestions (not bugs)
1. Cache uniform locations + build bolt geometry once per strike (F8). Benefit: less CPU/driver work in storms. Risk/effort: low; must invalidate on deinit/recompile.
2. Add a flicker envelope (e.g. 2-3 decaying pulses) shared by bolt alpha, sky `u_Lightning`, point light, and `lightning_flash_intensity`. Benefit: much better feel, hides static geometry. Effort: small.
3. Named constants for cloud layer (96/112/128) shared between shader string and bolt code. Benefit: prevents silent desync. Effort: trivial.
4. Adaptive cloud steps by coverage and a horizon fade instead of the `abs(ray.y)` cutoff. Benefit: GPU savings + fewer horizon artifacts. Effort: small shader change, needs visual tuning.
5. Clamp helper + finite guards at file boundaries (`dt`, camera, settings). Benefit: kills S1/S2 classes. Effort: small.
6. Remove possibly-unused includes (`texture.h` has no obvious use here). Benefit: build hygiene. Risk: transitive-include breakage; verify by compiling.
7. Early-out cloud march when coverage is tiny but non-zero, mirroring the lightning 0.01 threshold. Benefit: avoids 24-step march for invisible clouds. Risk: visible pop at threshold; fade instead.

## Cross-file checks
- sky.h:7-14 — public API matches definitions (`sky_render`, `sky_deinit`, `lightning_update`, `lightning_flash_intensity`, `lightning_render_3d`).
- main.c:507, 1231-1233, 2358-2362, 3077-3078 — bolt render inside `drawScene`; sky explicitly drawn before scene geometry; deinit before glx/window teardown; `lightning_update(dt_float)` immediately before `display()` (1:1 update:render in the main loop; `dt_float` clamping provenance still not established, F4).
- config.c:675-677 — gradient/coverage clamped [0,1] on import; defaults 0.5 (main.c:2563/2566); config.c:554 lists `sky_cloud_speed` among retired names skipped when saving (S8).
- sound.c:220 — `sound_lightning[4]`, matching `rand % 4` index at line 149. No OOB there.
- lighting.c:36, 43, 125-133, 851 — sunlight scale, flash added to daylight, a normalised-sun cache exists (sky bypasses it, S2), point-light submission entry point.
- flashlight_glare.c:91-97, 276-302 — comparable program/uniform/state pattern; caches uniform locations, unlike sky (F8).
- camera.c:42, 711-751 — camera globals and similar program save/restore pattern.
- Verified on verification pass: `map_height_at` (map.c:829, no bounds check, delegates to libvxl — S1), `glx_shader` (glx.c:658-776, returns 0 on every failure path, never -1 — former S4 removed), `tesselator_create` (tesselator.c:39, void, mallocs guarded by CHECK_ALLOCATION_ERROR), `window_time` monotonic in both backends. Still unverified: `glx_uniform_location`, `rgb`, matrix stack limits, libvxl OOB behaviour.

## Coverage statement
- Read: lines 1-450 (entire file) from numbered output; one batched cross-file grep call plus arithmetic checks (bolt quad cap 5586 (unreachable, see F8), flash duration 0.3125s, cloud-offset wrap 25600s/seamless in exact math, tiny-map clamp examples).
- Not verified: libvxl OOB behaviour, UI settings ranges, GL driver behaviour (ES precision, `distance` shadowing), context recreation paths, `dt_float` clamping, and any runtime/visual behaviour. No coverage is claimed for other files beyond the grep snippets cited.

## Verification pass 1
- Source lines re-read: 450; findings checked: 20 (F1-F9, S1-S11); corrections: 13 — (1) F1 severity Medium->Low + team-colour persistence caveat; (2) F2 severity Medium->Low; (3) F8 5586-quad worst case marked unreachable given generated segment lengths; (4) old F9 moved to suspected S12 (only shutdown call site, no post-deinit update/reinit in tree); (5) S1 tiny-map threshold corrected to size<=2 for ground sample + map_height_at wrapper verified bounds-check-free delegating to libvxl; (6) S2 NaN poisoning is recoverable not permanent, segment-NaN UB subclaim removed (clamps discard NaN), sun_dir default non-zero, NaN flash also poisons sky/daylight; (7) S3 draw order resolved correct (main.c:1231-1233 sky before scene, bolt in drawScene), retitled to alpha contract only, severity Medium->Low; (8) S4 removed (glx_shader returns 0 on all failures, never -1; tesselator_create void with CHECK_ALLOCATION_ERROR); (9) S7 negative window_time subclaim removed (monotonic), config-NaN clamps to 1; (10) S8 sky_cloud_speed is deliberately retired (config skip-list), subclaim removed; (11) S9 shutdown deinit order verified before glx/window teardown; (12) S10 removed (lightning_update immediately before display(), 1:1 in main loop); (13) coverage-table IDs, cross-file checks and coverage statement updated to match.
- False positives removed/downgraded: S4 and S10 removed entirely; old F9 downgraded to S12; S3 order claim and S2/S7/S8 subclaims removed as above.
- Missed findings added: F10 (point light lags bolt by one frame on triggering frame).
- Coverage fixes: none needed for ranges (1-450 tiles contiguously); only finding-ID references in table updated (S4/S10 removed, F9->S12, F10 added).
- Remaining unverified: libvxl_map_gettop OOB behaviour on tiny maps, dt_float clamping upstream, UI settings_tmp ranges, ES precision/distance-shadowing driver behaviour, flare alpha contract, mid-session context recreation, runtime/visual behaviour.
