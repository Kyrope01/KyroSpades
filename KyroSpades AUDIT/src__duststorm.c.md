# Audit: src/duststorm.c
- Lines/bytes: 823 lines, 25923 bytes. Role: client-side, off-by-default dust-storm weather: up to 5000 wind-blown motes, 6 dust-devil vortexes with 2500 funnel motes, gusts, billboard/cube rendering, and a full-screen sandy haze veil. All state is file-static fixed pools; no allocation in this file except two tesselators created lazily on first enabled update.
- Overall risk verdict: **Moderate-low.** No memory-safety bug is provable from this file alone (pools are fixed and index-checked where it matters), but there is a real GL-state leak affecting later passes, the haze/spawn logic ignores whether the camera is indoors/underground/high up, emit rate is ~3.5x its own comment (per-update cap/fps interaction unverified, see F6), and several visual pops/teleports contradict the header's claims. Caller caps `dt` via `fmin` (main.c:2986), so NaN/huge-`dt` wedging is not reachable that way; robustness against unvalidated settings still depends on config ranges not verified here.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-18 | License header | GPL notice | OK |
| 19-50 | Design comment + includes | Documents effect; pulls camera/config/glx/map/matrix/player/tesselator/window/lighting headers | F9 (claims vs code) |
| 51-116 | Constants, structs, static pools/state | `DUST_MOTE_MAX 5000`, `DUST_VORTEX_MAX 6`, `DUST_VORTEX_MOTE_MAX 2500`; mote/vortex/vortex-mote structs; tesselators, RNG, emit/gust timers | F9, F11 |
| 117-151 | `dust_rand/randf/rand_range/clamp/fade/palette_color` | xorshift32 RNG, colour packing/fade, sand palette | F10, S1 |
| 152-193 | `dust_origin/in_bounds/wind_angle/wind_strength/gust_vector` | Camera origin, map XZ bounds, time-varying wind + gust envelope | F8, S4 |
| 194-275 | `mote_ground_update`, `spawn_mote` | Throttled column-height sampling; spawn low/airborne motes biased toward camera out to render distance | F2, F3, F6, F7, F8, F13 |
| 276-334 | `spawn_vortex` | Desired devil count from render distance; 14 position attempts; avoids reusing slots still referenced by funnel motes | F4, F7, F13 |
| 335-366 | `spawn_vortex_mote` | Picks random active vortex, fills a free funnel-mote slot | F7, F11 |
| 367-382 | `update_mote_collision` | Retires mote if column rose >0.5 above it, else snaps to floor | F3 |
| 383-418 | `update_vortex_mote_position` | Warped tapering funnel position from age/life fraction `u`; throttled ground clamp | F4, F11 |
| 419-461 | `duststorm_update` prologue + gusts | Disabled early-out/reset, lazy tesselator creation + RNG seeding, gust state machine | F10, F12, S1, S2 |
| 462-490 | Emit timers | Mote/vortex/vortex-mote spawning with per-frame caps and timer clamps | F6 |
| 491-526 | Mote simulation loop | Ageing, swirl acceleration, integration, gust positional push, bounds/ground retirement | F3, F5, F8, S1 |
| 527-565 | Vortex simulation loop | Ageing, lingering-life cap on expiry, wind/gust drift, `base_y` terrain snap | F4 |
| 566-582 | Vortex-mote simulation loop | Index guard, ageing, funnel positioning (even for inactive vortex) | F4, S1 |
| 583-604 | `add_dust_cube` | 6 shaded cube faces, lighting tint | F8, F9 |
| 605-619 | `add_dust_billboard` | Camera-facing quad from view right/up | OK (layout unverified, S4) |
| 620-643 | `draw_dust_quads` | Cull/texture/lighting/team-colour state + tesselator draw | F1 |
| 644-699 | `duststorm_render` particle build | XZ distance cull; motes at constant alpha; vortex motes faded; cube-vs-billboard by `rain_snow_3d` | F5, F7, F9 |
| 700-731 | Particle draw pass | Blend/depth-mask save, identity model matrix, draw billboards then cubes, restore | F1 |
| 732-799 | Haze veil pass | Full-screen ortho gradient quad, depth/cull/blend state save/restore, matrix push/pop | F1, F2 |
| 800-823 | `duststorm_reset/deinit` | Memset pools, reset timers/gust; free tesselators once | OK; F7 note |

## Confirmed bugs
### [F1] GL state leaked / blend function restored incorrectly — Severity: Medium; Category: GL/resource state
- Location: lines 621-643, 709-731, 750-797.
- Evidence: `glDisable(GL_TEXTURE_2D); glDisable(GL_LIGHTING);` (631-632, repeated 775-776) with no matching enable; `glx_set_team_color(1.0F,1.0F,1.0F);` (636, 780) never restored; blend save reads only `GL_BLEND_SRC_ALPHA/GL_BLEND_DST_ALPHA` (714-715, 755-756) then restores via `glBlendFunc((GLenum)blend_src,(GLenum)blend_dst)` (725, 783).
- Why wrong: texture/lighting disables (legacy non-core, non-ES builds) and team colour persist into whatever draws next — cross-file, `duststorm_render()` is called at main.c:505 immediately before snowstorm/lightning/tracer/grenade passes, so any of those (or later HUD/world code) that assumes texture/lighting/team-colour state inherits this file's. Restoring RGB blend factors from the *alpha* factors corrupts state whenever a prior pass used `glBlendFuncSeparate` with different RGB vs alpha factors. Cull, depth-test, depth-mask, blend-enable and matrices *are* restored correctly, which makes the omissions look accidental.
- Trigger: enable dust storm on a legacy-GL build, or after any separate-blend pass.
- Effect: untextured/unlit or wrongly tinted/blended subsequent geometry; hard to attribute since it appears in other systems.
- Suggested fix: save `glIsEnabled(GL_TEXTURE_2D/GL_LIGHTING)` and restore symmetrically in both places (or a small state-save struct); save all four of `GL_BLEND_SRC_RGB/DST_RGB/SRC_ALPHA/DST_ALPHA` and restore with `glBlendFuncSeparate`; save/restore team colour if the glx API exposes a getter, else reset to the documented default the next pass expects.

### [F2] Haze and spawning ignore camera height / indoors / underground — Severity: Medium; Category: gameplay/feature correctness
- Location: lines 212-234 (`spawn_mote` takes `py` and never uses it), 645-647, 701-748.
- Evidence: `static void spawn_mote(float px, float py, float pz)` — `py` unused; height is purely `surface + …` from `map_height_at`. Haze alpha ~0.075-0.135 is drawn whenever `settings.dust_storm` and tesselators exist, with no check of camera position vs terrain/roof/water.
- Why wrong: nothing distinguishes open desert from a cave, building interior, tunnel, underwater, or a spectator camera far above the map.
- Trigger: enable storm, go underground/indoors, or fly/spectate high above terrain.
- Effect: sandy veil over indoor/underground view (looks like a rendering bug, reduces visibility where no dust should be); conversely high above ground all motes spawn on the surface far below so the air around the camera is clear except the veil. Dust also spawns on roofs above an indoor player.
- Suggested fix: gate/fade haze and emission by an exposure test, e.g. camera Y vs `map_height_at(camera)` plus an air-column check above the camera (reuse the `map_isair` pattern at 301), smoothed over ~0.5s to avoid popping at doorways; blend spawn Y toward camera Y when camera is well above surface.

### [F3] Low dust dies on 1-block step-ups; collision is column-height only — Severity: Low; Category: physics/feel
- Location: lines 229-230, 368-382; header claim lines 29-30.
- Evidence: low motes spawn at `surface + 0.05F + rand*rand*1.25F`; collision retires when `q->y < q->ground_y - 0.5F`, else snaps `q->y = floor`.
- Why wrong: crossing onto a column 1 block higher, a mote survives only if its offset above the old surface was ≥0.5 — probability `1-sqrt(0.45/1.25)=40%`, so ~60% of low motes are deleted at every 1-block ledge, and survivors teleport up to the new floor. There is no horizontal/wall/ceiling test at all: motes pass through walls until the column-height test kills them, and under a bridge/canopy/roof the column top is the ground, so under-cover dust cannot exist.
- Trigger: low layer blowing across steps, stairs, slopes made of 1-block rises, doorways.
- Effect: ground dust visibly thins/pops at ledges instead of "ris[ing] over terrain instead of clipping through blocks" as documented.
- Suggested fix: if the rise is ≤~1.25, lift the mote (`y = floor`, small positive `vy`) instead of retiring; reserve retirement for rises >~2. Optionally probe the destination cell before integrating horizontally.

### [F4] Dust-devil pops: life-cap changes `u`, `base_y` snaps, OOB death inconsistent — Severity: Low; Category: physics/feel
- Location: lines 384-401, 533-564.
- Evidence: position is a pure function of `u = q->age / q->life` (386); on vortex expiry surviving motes get `q->life = q->age + cap` (542), instantly increasing `u`; `v->base_y = (float)map_height_at(...) + 1.0F;` every frame (564) with no smoothing and no post-spawn air check (spawn checks `map_isair(h+2/h+5)` only at 301); expiry at 533 caps lingering life, but drifting out of bounds at 560-563 just sets `v->active = 0` with no cap.
- Why wrong: shortening `life` teleports each funnel mote upward/outward/angularly in one frame (e.g. age 1.0, life 2.7→2.2 moves `u` 0.37→0.45, ~0.8 blocks up a 10-high funnel) — the opposite of the "instead of popping" comment at 534-535. `base_y` snapping makes the whole funnel jump a block (or onto a roof/wall top) when its centre crosses a step, and it can drift into a building since only its centre column is sampled. OOB death leaves motes spiralling around a frozen out-of-map vortex for their full remaining life (≤2.7s) instead of the capped linger.
- Trigger: any devil expiring (every 5-15s per devil), crossing terrain steps/structures, or drifting off-map.
- Effect: visible funnel jump at death and at ledges; devils climbing walls.
- Suggested fix: preserve `u` when capping by scaling both age and life (`float s=(age+cap)/life; age*=s; life*=s;`); low-pass `base_y` toward target (rate-limit ~3 blocks/s); apply the same linger cap on the 560 path; re-check air at `base_y+2/+5` periodically and kill/fade if blocked.

### [F5] Regular motes pop in/out at full alpha; `alpha` field dead — Severity: Low; Category: rendering/feel
- Location: lines 254, 264, 669-675 (contrast vortex fade 687-692).
- Evidence: `q->alpha = 0.7F;` at spawn, but render hardcodes `float alpha = 0.7F;` and never reads `q->alpha`; no age/life fade for motes.
- Why wrong: motes appear at spawn (min distance 1.5 from camera, line 219, so often clearly visible) and vanish at death/retirement (F3, bounds) at full opacity; they can also drift through the camera plane as a full-screen 0.7-alpha quad/cube since spawn distance is not maintained.
- Trigger: always; most noticeable for near, large (size up to 0.145) motes.
- Effect: constant popping in an otherwise soft effect.
- Suggested fix: `alpha = 0.7F * min(1, age/0.25F) * min(1, (life-age)/0.4F)`, fade/retire within ~0.4 blocks of camera; delete or use the `alpha` fields.

### [F6] Emit rate ~909/s not "~260/s"; per-update cap/backlog can distort density if step is large — Severity: Medium; Category: performance/feel
- Location: lines 463-490.
- Evidence: comment "Dense dust: ~260 new motes per second" but `while(mote_emit_timer >= 0.0011F && emits < 40)` is 1/0.0011 ≈ 909/s; vortex motes 1/0.0022 ≈ 455/s capped at 28/update. Timers are clamped to 0.2/0.15s of backlog (473-474, 488-489) rather than discarded.
- Why wrong: steady-state motes ≈ 909 × mean life (0.46×4.4+0.54×2.8 ≈ 3.54s) ≈ 3200 of 5000, plus ~890 vortex motes — far denser/more CPU than documented, and in cube mode ~4100 particles × 6 faces ≈ 24.6k quads rebuilt per frame (max 45k). The 40-per-update cap binds only if a single update step exceeds 40/909≈44ms; cross-file, main.c:2986 caps `step=fmin(dt,PHYSICS_STEP_TIME)` with a catch-up loop (`max_catchup=4`; PHYSICS_STEP_TIME value/loop body not obtained), so low-fps thinning treating the cap as 40/frame is NOT established for the real caller and is withdrawn pending that value. If the cap ever binds, the retained 0.2s backlog then emits 40/update for ~5 updates as a burst instead of being discarded.
- Trigger: always (rate); density/burst only if update step >~44ms.
- Effect: higher CPU/GPU cost than the "bounded on older machines" claim suggests; possible burst if the cap binds.
- Suggested fix: decide the intended rate, set the interval to match (260/s ⇒ 0.00385F), scale cap with `dt` (`cap = ceil(rate*dt)+slack`) and drop backlog beyond one frame instead of clamping to 0.2s.

### [F7] Spawn distribution wastes pool: beyond-cull vortexes, edge waste, no distance retirement after teleport — Severity: Low; Category: logic/feel
- Location: lines 215-223, 281-299, 462-490, 650-668; absence of distance check in update loops 493-581.
- Evidence: vortex distance `7.0F + sqrtf(dust_randf()) * area` reaches `render_distance+7`, while render culls beyond `render_distance` (XZ): P(spawn beyond cull) ≈ 39% at render distance 32, 21% at 64, 11% at 128 — yet those vortexes count against `desired` (286-287) and `vortex_spawn_timer` is reset even when spawning fails (477-480). Mote `area` is clamped to ≥8 (216-217) but render cull `max_dist` is not, so render distance <8 spawns invisible motes. Motes get one spawn attempt: near a map edge/corner the out-of-bounds fraction of the disc is simply lost (222-223), thinning dust at borders. Nothing retires particles for being far from the camera.
- Trigger: small render distance; map edges; respawn/teleport/spectator jump; shrinking render distance.
- Effect: fewer visible devils than `desired` (worst at low render distance where devils matter most); after a teleport the pool stays occupied at the old location for up to 6.2s (motes) / 15s (vortexes), so the new location has a dust/devil drought.
- Suggested fix: sample vortex distance within `[7, min(area, …)]` (e.g. `7 + sqrt(rand)*max(0,area-7)`); retry mote spawn a few times on out-of-bounds like `spawn_vortex` does; retire motes/vortexes farther than ~1.2×render distance from camera in update; only reset `vortex_spawn_timer` to the long interval on success.

### [F8] Hot-path redundancy: per-mote gust trig/pow, per-spawn wind/time, linear pool scans — Severity: Low; Category: performance
- Location: lines 225 vs 236-241, 345-348, 493-516, 548-555.
- Evidence: `dust_gust_vector()` is called inside the per-mote loop (510) and recomputes `sinf`+`powf` per mote (188-189) although it is frame-constant — up to ~3200-5000 `powf`/frame during gusts. Each `spawn_mote` calls `map_height_at` (225) *before* searching for a free slot, so a full pool still pays map queries, and each successful spawn calls `dust_wind_angle()+dust_wind_strength()` (240-241: two `window_time()` + 4 trig) — likewise per vortex per frame (548-549). Free-slot search always scans from index 0 (236, 345), so spawn cost grows with occupancy; `spawn_vortex`'s referenced-scan is 6×2500 (308-313). Render also calls `lighting_particle_color` per particle (590, 617; cost unverified).
- Trigger: storm enabled, especially during gusts / near-full pools / cube mode.
- Effect: avoidable per-frame CPU in an effect sold as cheap; contributes to F6's low-fps thinning.
- Suggested fix: hoist gust vector and wind angle/strength to once per update and pass into spawns; find the free slot before the map query (or keep a ring-cursor/free count); cache `window_time()` per frame.

### [F9] Header/feature mismatches and dead state — Severity: Low; Category: correctness/maintainability
- Location: lines 20-33, 54, 61, 84, 91, 254/264/358, 669-698, 701-706.
- Evidence: header says "only the few larger motes are drawn as cubes" but code draws *all* particles as cubes iff `settings.rain_snow_3d`, else all billboards (670-698); header says "fog … while the storm is active" but this file touches no fog state; haze comment says "varying gently with wind and time" but alpha depends only on time (703-704) and its `0.04F` floor is unreachable (formula range ≈0.075-0.135); `DUST_BILLBOARD_SIZE`, mote/vortex-mote `alpha`, vortex-mote `detached` and `vx/vy/vz` are written or defined but never read; `spawning` (443) is always true after the early-out at 423; wind angle is bounded to ±1.5 rad (165) so `cos` is always positive — prevailing wind and base drift always have a +X component (gust angle adds ±0.75 rad at 457, so gusts alone can briefly lean -X), never a prevailing wind from the other half of the compass.
- Trigger: reading/tuning the effect; long observation (always-east drift piles deaths at the +X map edge).
- Effect: tuners/users misled about cost and behaviour; dead fields invite wrong fixes.
- Suggested fix: align header with code (or implement size-based cube selection + fog tint), delete dead fields/macro, add a slowly varying prevailing-wind heading if east-only drift is unintended.

### [F10] RNG can be seeded to the xorshift fixed point 0 — Severity: Low; Category: logic
- Location: lines 105, 118-127, 437.
- Evidence: `dust_rng ^= (uint32_t)(window_time() * 1000000.0) | 1u;` with initial `0x9E3779B9u`; if the time term equals that constant, `dust_rng` becomes 0, and xorshift of 0 is 0 forever.
- Trigger: first enabling the storm at the one `window_time()` value satisfying the equality (probability tiny per run, but deterministic; also RNG is seeded only once ever — `duststorm_reset` does not reseed, so toggling/reconnecting replays the same sequence continuation).
- Effect: `dust_randf()` always 0: all motes spawn at angle 0, distance 1.5, same palette colour, identical lifetimes — a visibly broken stream until restart.
- Suggested fix: after seeding, `if(!dust_rng) dust_rng = 0x9E3779B9u;` (same guard in `dust_rand` is cheaper insurance).

### [F11] Vortex-mote stale state: `x/y/z` uninitialised at spawn, `ground_y` never reset out of bounds — Severity: Low; Category: logic
- Location: lines 336-365, 403-414 (contrast mote path 205-208).
- Evidence: `spawn_vortex_mote` sets neither `q->x/y/z` (stale from a previous life, or 0,0,0) nor a fallback ground; in `update_vortex_mote_position`, out-of-bounds cells leave `q->ground_y` at its stale value, whereas `mote_ground_update` explicitly sets `ground_y = 1.0F` out of bounds.
- Why wrong: correctness relies on update always positioning the mote before render (true for the current caller order, but fragile — e.g. a future render-before-update or a same-frame early-out draws it at the stale/origin position). At map edges the funnel floor clamp `y = max(y, stale_ground_y+0.03)` can float motes above, or fail to lift them over, edge terrain.
- Trigger: map-edge vortexes (centre ≥2 from edge per 297-298, but funnel radius reaches ~2.9, so motes do cross); any call-order change.
- Effect: edge funnel motes hovering/clipping; latent one-frame wrong-position draw.
- Suggested fix: initialise `x/z` to the vortex centre and `y` to `base_y` at spawn; set `ground_y = 1.0F` in the out-of-bounds branch for symmetry.

### [F12] RNG seed cast overflows uint32 after ~71.6 min uptime (UB) — Severity: Low; Category: robustness/UB
- Location: lines 105, 433-439.
- Evidence: `dust_rng ^= (uint32_t)(window_time() * 1000000.0) | 1u;` — `window_time()` is float seconds (window.h:172; glfw build window.c:457-458 returns `glfwGetTime()`), so the double product exceeds UINT32_MAX once uptime passes 4294.97s; converting an out-of-range double to uint32_t is undefined behaviour in C. The cast also re-runs on every deinit/re-enable cycle, not only first enable.
- Why wrong: distinct from F10's exact-zero seed; this is reachable simply by first enabling (or re-enabling after deinit) the storm late in a long session.
- Trigger: enable dust storm after ~71.6 minutes of process uptime.
- Effect: UB; in practice an implementation-defined seed (and it can still combine with F10's zero fixed point).
- Suggested fix: reduce before casting, e.g. `(uint32_t)((uint64_t)(window_time() * 1000000.0) & 0xFFFFFFFFu)` or seed from a 32-bit hash of the float bits, plus F10's zero guard.

### [F13] Empty columns spawn/park dust at map ceiling — Severity: Low; Category: logic/feel
- Location: lines 205-208, 225-232, 300-301, 564; map.c:829-835.
- Evidence: `map_height_at` returns `map_size_y - 1` for an empty column (map.c:834-835), indistinguishable here from a legitimately top-high column. So `spawn_mote` sets `surface = map_size_y` and spawns at ceiling height, `spawn_vortex` sets `base_y = map_size_y` and probes `map_isair(h+2/h+5)` above the map (see S3), and a vortex drifting over an empty column snaps `base_y` to the ceiling at 564. Motes merely entering an empty column are retired by F3's test, so spawning there is inconsistent.
- Trigger: fully dug-out/void column inside map bounds (or devil drifting over one).
- Effect: dust/devil appearing at the top of the world over a pit; possible out-of-range `map_isair` Y.
- Suggested fix: make the height API distinguish empty (e.g. return -1) and skip spawn / keep previous `base_y` for empty columns; at minimum clamp the `map_isair` Y probes.

## Suspected issues / needs runtime test
### [S1] No validation of `render_distance` / window size (dt part disproved by caller cap) — Severity: Low (suspected); Category: robustness/UB
- Location: lines 215-219, 281, 420-422, 650-651, 737-762; `dust_fade` 137-140.
- Evidence: in-file only `if(dt <= 0.0F) return;` would pass NaN and accept huge `dt`, BUT the sole caller passes `step=fmin(dt,PHYSICS_STEP_TIME)` (main.c:2986,3009): `fmin` discards NaN/Inf in favour of the cap and negative steps hit the early-out, so NaN/huge-`dt` wedging/UB is not reachable via that caller (PHYSICS_STEP_TIME value not obtained). Remaining: `(int)(settings.render_distance / 40.0F)` (281) is UB for NaN/huge render distance, NaN render distance silently disables spawning (`dust_in_bounds` false) while disabling render culling (`dist_sq > NaN` false), and zero/negative `window_width/height` makes the haze ortho degenerate (762). `dust_fade` with NaN alpha likewise converts NaN to unsigned.
- Why suspected: config/UI may range-limit render distance/window size; that was not verified (no render_distance handling found in config.c; only the float field at config.h:45).
- How to test: check config/UI min/max for render distance and window size.
- Suggested fix regardless: clamp render distance to a sane finite range once per update/render; skip haze if `w <= 0 || h <= 0` (a finite `dt` clamp is defence-in-depth only, caller already caps it).

### [S2] Tesselator creation failure ignored — Severity: Medium (suspected); Category: resource/error handling
- Location: lines 433-439, 648-649, 782, 818-822.
- Evidence: `tesselator_create(...); tesselator_create(...); dust_tess_ready = 1;` with no success check; thereafter `tesselator_clear/addf*/draw/free` are used unconditionally, and buffers must grow to up to 7500 billboard or 45000 cube quads.
- Why suspected: `tesselator_create`'s signature/failure mode and growth policy were not obtained (grep results were dominated by call sites); it may be infallible-by-abort or dynamically growing.
- How to test: read tesselator.h/.c definitions; run under memory pressure/ASan with storm + cube mode at max occupancy.
- Suggested fix: if creation can fail, only set `dust_tess_ready` on success and retry next frame; if it aborts on OOM, note that as accepted policy.

### [S3] Possible out-of-bounds queries into map/lighting — Severity: Low (suspected); Category: memory safety (integration)
- Location: lines 301, 590, 617, 739-740.
- Evidence: `map_isair((int)x, h + 2, (int)z)` / `h + 5` with `h` from `map_height_at` — if a column top is near `map_size_y-1`, Y is out of range unless `map_isair` bounds-checks. `lighting_particle_color` is called with vortex-mote positions that can be slightly outside the map XZ (F11) and up to ~12 above `base_y`, and with raw camera coordinates for haze (739-740), which may be outside the map entirely; only its light-clamping (lighting.c:1208-1211) was seen, not its indexing.
- How to test: read `map_isair`/`map_height_at`/`lighting_particle_light` definitions for bounds handling; ASan run with storm at map corners, on the tallest structure, camera outside the map.
- Suggested fix: clamp Y to `map_size_y-1` at 301 and clamp sample points into the map before lighting calls if callees don't.

### [S4] Time precision, `M_PI`, billboard basis assumptions — Severity: Low (suspected); Category: portability/feel
- Location: lines 164-178, 387, 500-505, 653-660.
- Evidence: `window_time()` returns `float` (window.h:172), so after hours of uptime its ULP is ~0.008s at 24h and `sinf((float)now * …)` swirl/funnel terms (387, 500-505) will step/jitter; wind functions use `double t` but are fed the float. `M_PI` (173, 188) is used with only `<math.h>` — not guaranteed under strict ISO/MSVC without feature macros, and no `M_PI` define was found in common.h. Billboard right/up are extracted as `matrix_view[0..2][0]` / `[0..2][1]` (653-654), correct for column-major glm-style view matrices but unverified against matrix.h here.
- How to test: build with `-std=c11 -pedantic`/MSVC; fake `window_time` to 86400+ and watch funnel motion; pitch/roll camera (incl. death-cam roll) and check billboards stay camera-facing and upright.
- Suggested fix: use a local `DUST_PI` constant; derive swirl phase from an accumulating wrapped phase instead of absolute time.

### [S5] No render interpolation; trajectory integration is frame-rate dependent — Severity: Low (suspected); Category: feel
- Location: lines 500-516, 556-559.
- Evidence: semi-implicit Euler with raw `dt`, gust as positional offset (513-515, no momentum on gust end), vortex drift lerp `fminf(dt*0.45F,1.0F)` (exponential approximation whose time constant varies with fps), and rendering directly from simulation state with no interpolation.
- Why suspected: if `step` (main.c:3009) is a fixed timestep decoupled from render rate, dust will judder at high-refresh displays; if `step` is frame dt, motion subtly differs at 30 vs 144 Hz. Caller semantics unverified.
- How to test: compare mote paths/density at capped 30/60/144 fps; check whether update and render rates differ.
- Suggested fix: if fixed-step, store previous positions and interpolate, or update dust with render dt (it is purely cosmetic); use `1-expf(-0.45F*dt)` for the drift lerp.

## Gameplay / physics / feel risks
- Core look risks are F3 (ledges delete ground dust), F4 (devil death/terrain pops), F5 (mote pop-in/out, camera-plane quads), F2 (veil indoors/underground, no dust around a high camera) and F6/F7 (density varies with render distance, map-edge proximity and teleports).
- Motion character: existing motes keep spawn velocity for life (no drag/steering toward current wind; only swirl acceleration and gust positional push), so wind shifts (slow, ±1.5 rad, always +X per F9) barely affect airborne dust; gusts shove position without adding velocity, so dust stops dead when the gust envelope ends.
- Transparent particles are drawn unsorted with depth-write off (720-724): overlapping motes/cubes will alpha-sort incorrectly against each other and against later transparent passes; drawn before snow/lightning/tracer passes (main.c:505-508), so the haze veil sits *under* those effects but over the world — check that layering is intended.
- No Y/frustum culling in render (XZ only, 666-668): motes far above/below the camera still cost lighting + vertices (perf, see Suggestions).

## Suggestions (not bugs)
1. Hoist frame-constant wind/gust/time and add a free-slot ring cursor (F8): large CPU saving during gusts, low risk.
2. Preserve `u` on linger-cap and smooth `base_y` (F4): removes the most visible devil pops, small change.
3. Add mote fade in/out + near-camera fade using the existing dead `alpha` fields (F5): cheap, big polish.
4. Distance-retire particles and cap vortex spawn radius inside cull distance (F7): fixes teleport drought and wasted devils.
5. Central GL state save/restore helper shared with snowstorm (F1): prevents recurrence across weather files; medium effort if touching both.
6. Finite-clamp render distance and window size at entry (S1; dt already caller-capped): a few lines, eliminates a class of wedge/UB.
7. Cap cube-mode particle count or use billboards beyond ~15 blocks (F6): bounds the 45k-quad worst case on old machines.
8. Remove dead fields/macro, fix header/comments to match code, guard RNG zero (F9/F10): zero runtime risk, prevents mis-tuning.
9. Add Y-distance cull (`|y-camera_y| > max_dist`) in render loops: trivial saving when flying/underground.
10. In `add_dust_cube`, drop the redundant first `dust_fade` and dead `>255` clamps (shade ≤1.0): clarity only.

## Cross-file checks
- duststorm.h:7-10 — public API is exactly update/render/reset/deinit; header repeats "off by default".
- main.c:505 — `duststorm_render()` after `particle_render()`, before snowstorm/lightning/tracer/grenade (basis for F1/F2 layering claims); main.c:2351 — `duststorm_deinit()` at shutdown; main.c:2986,3009 — `double step = fmin(dt, PHYSICS_STEP_TIME); int max_catchup = 4;` then `duststorm_update(step)` gated by `weather_world_ready` (dt cap verified, PHYSICS_STEP_TIME value/catch-up loop body not obtained, hence F6 qualification/S5).
- network.c:833, 2188, 2314, 2436, 2617 — `duststorm_reset()` on map seek/connection resets (so pool state does not survive reconnects; teleport within a session still hits F7).
- config.c:720-721 — `dust_storm` import normalised to 0/1, `rain_snow_3d` raw `atoi` (truthy use is safe); config.c:2787-2789 — snow storm and dust storm are mutually exclusive, rain disabled under storms. Render-distance range/default *not* obtained.
- window.h:172 — `float window_time(void);`, window.c:457-458 glfw build returns `glfwGetTime()` cast to float (basis for S4/F12; also means lines 164/169 `double t` only widens a float).
- common.h:144-146 — `rgba` packs unsigned-safe, `rgb` is signed-int packing with alpha 0 (values used here fit int; `dust_fade` adds alpha) — palette/haze colours consistent with low-byte-red claim.
- lighting.h:45-48 and lighting.c:1131-1139,1206-1212 — `lighting_particle_light` returns sun-only for non-finite coords, `lighting_particle_color` clamps light [0,1.5]; its per-light map indexing *not* seen (hence S3). map.c:829-835 — `map_height_at` returns `map_size_y-1` for an empty column (basis for F13); map.c:843-845,859-861 — `map_isair` delegates to libvxl with `map_size_y-1-y` (bounds behaviour unseen, S3). tesselator.h:65/tesselator.c:39-47 — `tesselator_create` returns void, lazily allocates (quad_space=128, pointers NULL), so S2 concerns add/growth failure. glx.c:350-356 — `glx_set_team_color` also overwrites the saved `default_team_color` HUD restores from, strengthening F1.
- Arithmetic verified by script: emit rates 909/s and 455/s; caps bind to 400/s at 10 fps; steady-state ≈3214 motes; low-mote ledge survival 40%; vortex beyond-cull probabilities 39%/21%/11% at render distance 32/64/128; mote median spawn distance 11.9/22.8/44.7/88.4 at those distances and 256; cube worst case 45000 quads.
- Not obtained: `map_isair_locked`/libvxl bounds behaviour, `tesselator_addf*/draw` growth/failure, `matrix_view` layout (matrix.h:26 only `extern mat4`), PHYSICS_STEP_TIME value, settings ranges/defaults.

## Coverage statement
- Read: every line of src/duststorm.c, lines 1-823 (823 lines, 25923 bytes), in one numbered pass; block table above tiles 1-EOF contiguously.
- Cross-file: one batched grep pass over src/ for callers, settings fields, map/lighting/tesselator/matrix/window APIs and macros, plus arithmetic checks — snippets listed above.
- Could NOT verify: PHYSICS_STEP_TIME value and exact catch-up loop iteration (step=fmin cap verified); config ranges/defaults for `render_distance`, `window_width/height`; bounds behaviour inside `map_height_at`/`map_isair`/`lighting_particle_light`; tesselator allocation/growth/failure semantics and cube-face winding; `matrix_view` memory layout; whether later render passes restore the GL state F1 leaks; any runtime/visual behaviour (no build or execution performed). Findings depending on those are labelled suspected, not confirmed.

## Verification pass 1
- Source lines re-read: 823; findings checked: 16 (F1-F11, S1-S5); corrections: 6 groups — (1) header verdict dt/fps claims qualified, (2) F6 low-fps/40-per-frame claim withdrawn (cap is per-update, caller step=fmin-capped with catch-up, PHYSICS_STEP_TIME unverified), (3) F9 gust always-+X corrected (gust ±0.75 rad can lean -X), (4) S1 dt NaN/huge part disproved by main.c:2986 fmin cap and severity Medium->Low, (5) coverage-table IDs for F12/F13, (6) cross-file/coverage notes updated with verified step/map_height_at/lighting/tesselator/team-colour/window_time evidence; false positives removed/downgraded: S1 dt-wedge subclaim, F6 fps-density subclaim; missed findings added: F12 (RNG seed uint32 overflow UB after ~71.6min), F13 (empty-column ceiling spawn via map_height_at fallback); coverage fixes: none needed (table already tiles 1-823 contiguously), only finding-ID annotations; remaining unverified: PHYSICS_STEP_TIME value/catch-up loop, render_distance/window config ranges, libvxl/map_isair bounds, tesselator growth failure, matrix_view layout, runtime/visual behaviour.
