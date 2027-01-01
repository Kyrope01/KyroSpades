# Audit: src/snowstorm.c
- Lines/bytes: 740 lines, 22851 bytes.
- Role: Client-side, off-by-default blizzard effect. Simulates up to 10,000 wind/gust/turbulence-driven snow motes plus up to 4 snow vortexes with 1,400 orbiting motes in static arrays, then renders camera-facing billboards (or shaded cubes) and a full-screen cold haze via a lazily created tesselator. No networking, file, or gameplay state is touched; all risk is visual correctness, GL state leakage, UB from unsanitized settings/dt, and hot-path cost.
- Overall risk verdict: No critical/high issues found (no heap ownership, no buffers indexed by untrusted data, all particle indices internally bounded). Medium risk overall: a column-top ground model that visibly teleports flakes, incomplete GL state restore, UB casts on non-finite `render_distance`, environment-blind spawning/haze, and a per-frame cost profile (per-flake lighting/trig and full tessellation rebuild, worst in cube mode) that can hurt low-end machines precisely when the storm is densest.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-26 | License + design comment | GPL header; describes fast diagonal snow, claims "no vortexes" | OK; comment stale (Suggestions) |
| 27-43 | Includes | math/stdint/string + engine headers | OK; `M_PI` portability S5 |
| 44-102 | Constants, structs, static state | Caps 10000/4/1400; `snow_mote`, `snow_vortex`, `snow_vortex_mote`; RNG/timers/gust globals | OK; dead `alpha` field F5 |
| 103-127 | `snow_rand/randf/rand_range/clamp/fade` | xorshift32, [0,1) float, clamp, alpha packing | OK except NaN inputs S1 |
| 128-156 | `snow_color/in_bounds/wind_angle/wind_strength` | Palette, map bounds test, time-based wind + gust envelope | OK; repeated `window_time()` F8 |
| 157-185 | `snow_gust_vector`, `snow_ground_update` | Gust vector; cached column-top ground height per flake | F1, F8, F11 |
| 186-236 | `spawn_snow` | Disc spawn around camera XZ at surface+1.5..28.5, wind velocity, steep/horizontal fall, free-slot scan | F3, F5, F7, F8, F11 |
| 237-294 | `spawn_snow_vortex` | Desired count from render distance, 12 placement attempts, air checks, unreferenced-slot search | F3, F10, F11, F12 |
| 295-323 | `spawn_snow_vortex_mote` | Picks random active vortex, fills lowest free mote slot (but not x/y/z) | S4 |
| 324-355 | `update_snow_vortex_mote_position` | Parametric spiral position, ground clamp | F1, F11, S1 |
| 356-419 | `snowstorm_update` entry, lazy init, gusts, emitters | dt/setting gates, tesselator create + RNG seed, gust state machine, capped emit loops | F4, S1, S6 |
| 420-464 | Main flake integration | Turbulence+gust acceleration, horizontal speed cap, integrate, bounds kill, ground landing | F1, F5, S1, S2 |
| 465-501 | Vortex integration | Age/expire (cap mote life), drift lerp, bounds kill, base_y snap to column top | F1, F10 |
| 502-518 | Vortex mote integration | Index validation, ageing, position update even if vortex inactive | F10, S1 |
| 519-537 | `snow_add_cube` | Lighting + per-face shade, 6 cube faces into tesselator | OK; cost F8 |
| 538-592 | `snowstorm_render` setup + main flakes | Billboard right/up from view matrix, XZ distance cull, stretch, billboard/cube emit | F3, F5, F6, F8 |
| 593-621 | Vortex mote render | Fade in/out alpha, billboard/cube emit | OK |
| 622-664 | Particle GL draw | Saves some GL state, identity model, blend/depth-mask/cull, draw, partial restore | F2 |
| 665-717 | Haze draw | Full-screen ortho gradient quad, depth test off, matrix/state restore | F2, F7, S3 |
| 718-732 | `snowstorm_reset` | Memsets particles/vortexes, resets timers/gust/`snow_was_active` | OK; tesselator buffer retained |
| 733-740 | `snowstorm_deinit` | Reset + free tesselator once | OK; update-after-deinit recreates (S4 note) |

## Confirmed bugs
### [F1] Column-top ground model teleports flakes up walls, roofs and cave mouths — Severity: Medium; Category: logic/gameplay-visual
- Location: lines 173-185, 449-463; same model at 341-351 (vortex motes) and 500 (vortex `base_y`).
- Evidence: `q->ground_y = (float)map_height_at(cx, cz) + 1.0F;` then `if(q->y <= q->ground_y + 0.04F) { q->y = q->ground_y + 0.04F; ... q->landed = 1; }`
- Why wrong: `ground_y` is the top of the whole column, not a surface the flake approached from above. There is no check that the flake was previously above `ground_y`, and no side/underneath collision. The landing branch therefore also fires when `ground_y` jumps above the flake.
- Trigger/specific case: Flake falling at y=5 beside a 20-high wall/bridge/tree, wind carries it into that column: `ground_y` becomes 21, condition true, flake instantly snaps to y=21.04 and "lands" on the roof. Same entering a cave mouth/tunnel under terrain (teleports to the surface), vortex motes clamped up by 350-351, and a drifting vortex's whole column of motes jumping when `base_y` crosses a cliff edge (500, no smoothing). Related: landed flakes never recheck ground (431-432 `continue`), and airborne `ground_y` is stale up to 0.28-0.60s within a cell (176-179), so a block removed under a landed flake leaves it floating up to 3.2s and a block placed in-column is fallen through, then snapped onto.
- In-game/runtime effect: Visible upward teleporting/piling on roofs and cliff tops during a storm; snow appearing on top of structures it blew into the side of.
- Suggested fix: Only land if previous y was above the surface: store `prev_y` before integrating and require `prev_y > ground_y + 0.04F && q->y <= ground_y + 0.04F`; if the flake is below the new column top, kill it or push it back to the previous cell instead of snapping up. Smooth/clamp vortex `base_y` changes per frame, and revalidate landed flakes' ground on the existing timer.

### [F2] GL state not fully restored: separate blend factors corrupted, texture/lighting left disabled — Severity: Medium; Category: GL/resource state
- Location: lines 628-635, 641-658, 688-710 (legacy branches 648-653, 693-698).
- Evidence: only `glGetIntegerv(GL_BLEND_SRC_ALPHA, &blend_src); glGetIntegerv(GL_BLEND_DST_ALPHA, &blend_dst);` is saved, restored with `glBlendFunc((GLenum)blend_src, (GLenum)blend_dst);`; `glDisable(GL_TEXTURE_2D); glDisable(GL_LIGHTING);` has no matching re-enable anywhere in the file.
- Why wrong: `glBlendFunc` sets both RGB and alpha factors, so restoring from the alpha pair overwrites any distinct RGB pair set via `glBlendFuncSeparate` (used elsewhere in this codebase, e.g. flashlight_glare.c:271-303, main.c:1530-1730, muzzleflash.c:561-614). Texture/lighting enable bits are simply leaked in the non-core/non-ES build. Blend enable, depth test, cull (via the always-taken haze path), depth mask, and matrices are restored correctly.
- Trigger/specific case: Any prior draw in the scene using separate blend factors, or expecting `GL_TEXTURE_2D`/`GL_LIGHTING` on; snowstorm renders mid-scene (main.c:504-509: after particle/duststorm, before lightning/tracer/grenade), so subsequent draws inherit the damage.
- In-game/runtime effect: Wrong blending (e.g. additive effects turning alpha-blended) or untextured/unlit geometry after the storm draws, in legacy GL builds; effect size depends on downstream code re-setting state.
- Suggested fix: Save/restore all four factors with `GL_BLEND_SRC_RGB/DST_RGB/SRC_ALPHA/DST_ALPHA` + `glBlendFuncSeparate`, and save/restore `GL_TEXTURE_2D`/`GL_LIGHTING` enable bits exactly like `blend_was/depth_was/cull_was`, in both draw passes (or restore once after haze).

### [F3] `settings.render_distance` used unsanitized: UB cast on NaN/Inf, invisible or uncullable storm otherwise — Severity: Medium; Category: edge case/UB/untrusted config
- Location: lines 190-198, 242-251, 543-562.
- Evidence: `int desired = 1 + (int)(settings.render_distance / 55.0F);` with no finite/range check; spawn clamps only `if(area < 8.0F) area = 8.0F;` while render culls with raw `max_dist_sq = max_dist * max_dist`.
- Why wrong: Float-to-int conversion of NaN/Inf (or > ~1.18e11) is UB in C. NaN also defeats every clamp comparison: spawn positions become NaN and are rejected by `snow_in_bounds`, vortex `max_area` stays NaN, and the render cull `dx*dx+dz*dz > NaN` is always false (everything drawn). Negative values are inconsistent: spawn area becomes 8 but cull radius is |value|, so e.g. -1 simulates a full storm that is almost entirely culled; huge finite values spread spawns over the whole disc so near-player density collapses. That non-finite render distance occurs in practice is evidenced by glx.c:2038-2040 explicitly guarding `isfinite(settings.render_distance)`.
- Trigger/specific case: Corrupt/hand-edited config `render_distance` set to NaN/Inf/negative/very large (the UB cast is in update, where the normal value is present); spectator fog distance (main.c:1146-1148 swaps it in only for drawing, restored at 1222/1285) can additionally make the render cull NaN/negative/huge. Small positive values also mismatch: e.g. `render_distance=4` spawns over area 8 but culls at 4.
- In-game/runtime effect: UB (in practice garbage vortex count), no snow, invisible snow, or snow drawn far beyond fog.
- Suggested fix: Sanitize once per update/render: `float rd = isfinite(settings.render_distance) ? snow_clamp(settings.render_distance, 8.0F, 256.0F) : 128.0F;` and use `rd` for spawn area, vortex desired/area, and cull radius alike.

### [F4] RNG seed conversion is UB after ~72 minutes uptime; zero state possible — Severity: Low; Category: UB/portability
- Location: line 373 (with 104-109).
- Evidence: `snow_rng ^= (uint32_t)(window_time() * 1000000.0) | 1u;` and `window_time` returns float seconds (window.h:172; window.c:457-459 `return glfwGetTime();`).
- Why wrong: `window_time()*1e6` exceeds `UINT32_MAX` at 4294.97s; converting an out-of-range double to `uint32_t` is UB. Separately, if the seed value happens to equal current `snow_rng`, the xor yields 0, and xorshift32 is stuck at 0 forever (`snow_randf()` always 0: every spawn same angle/colour/life).
- Trigger/specific case: First enabling the storm more than ~71.6 minutes after launch (the lazy-init branch runs once).
- In-game/runtime effect: Benign on common x86/ARM codegen (truncation/saturation), but formally UB and a (vanishingly unlikely) permanently degenerate storm.
- Suggested fix: `snow_rng ^= (uint32_t)fmod(window_time() * 1000000.0, 4294967296.0) | 1u; if(!snow_rng) snow_rng = 0x85EBCA6Bu;`

### [F5] Main flakes never fade: dead `alpha` field, pop-in/pop-out and mid-air expiry — Severity: Low; Category: gameplay/visual
- Location: lines 201, 219-226, 460-462, 563, 588; cull at 560-562.
- Evidence: `float alpha = 1.0F;` hardcoded in render; `q->alpha` is written at spawn/landing but never read. Spawn height is surface+1.5..28.5 while steep flakes fall 14-30/s for 1.5-3.6s (21-108 blocks) and near-horizontal ones 1.8-5/s (2.7-18 blocks), so a share necessarily expires mid-air.
- Why wrong: Unlike vortex motes (602, fade in/out), main flakes appear at full alpha, vanish at full alpha on expiry/landing timeout, pop at the XZ cull radius, and pop when drifting through the camera (spawn minimum distance 2 at line 194 does not stop drift-in; no near fade).
- Trigger/specific case: Any storm, most noticeable for near-horizontal flakes expiring overhead and landed flakes disappearing from a pile.
- In-game/runtime effect: Visible popping in an otherwise dense effect; landed "pile-up" (455-456 comment) blinks out instead of melting.
- Suggested fix: Compute alpha from age/life like line 602 (short fade-in, fade-out over last ~0.3s, landed fade over last ~0.5s), multiply by near/far distance fades, and either delete `q->alpha` or actually use it.

### [F6] Streak elongation is along camera-right, not screen motion; fall-speed sign flipped — Severity: Low; Category: logic/visual
- Location: lines 566-575 (velocity convention at 220-222, 447).
- Evidence: `float sx = q->vx * right[0] + q->vy * right[1] + q->vz * right[2];` but actual velocity is `(vx, -vy, vz)` since `q->y -= q->vy * dt;`. Then `ex = rsize * st; ey = rsize / sqrtf(st);` always stretches the right axis and squashes up.
- Why wrong: The comment (564-565) promises elongation "along their screen motion", but the quad axes are never rotated toward (sx, sy); a purely vertical fall produces a wide, flat flake instead of a vertical streak, and with a pitched camera `sl` magnitude is also wrong due to the `+vy` sign.
- Trigger/specific case: Looking level at steep flakes (the common case): flakes read as horizontal dashes while falling vertically.
- In-game/runtime effect: Motion readability of the blizzard is reduced; flakes look like sideways streaks regardless of trajectory.
- Suggested fix: Use velocity `(vx, -vy, vz)`, build the billboard long axis from normalized screen motion `normalize(sx*right + sy*up)` (falling back to right when `sl` is tiny), and the short axis perpendicular in screen space.

### [F7] Spawning/haze are environment-blind: surface-relative, no camera-Y, no edge retry — Severity: Medium; Category: gameplay/visual, feature silently not working
- Location: lines 187-203, 254-262, 623-624, 666-677.
- Evidence: Spawn XZ is around `camera_x/camera_z` but Y is `surface + 1.5F + snow_randf() * 27.0F` (column top), never relative to `camera_y` (only used for haze lighting colour, 671-672); out-of-bounds spawns `return` with no retry (197-198, unlike vortex 12 attempts); `draw_haze` is unconditionally true once rendering (624, given the 540 early-out).
- Why wrong: The effect assumes the camera is near the surface. Underground/in a cave or building, flakes spawn and land on the roof/terrain above (invisible, still simulated) while the full-screen haze still washes the interior; flying/spectating well above surface+28.5 leaves no snow around the camera; near map edges/corners a large fraction of spawns is discarded, thinning the storm asymmetrically on the map-edge side. Default `render_distance` 128 (main.c:2498) also spreads spawns over a 128 disc with only `powf(rand,1.55)` bias: median spawn distance ≈45, only ~23% within 15 blocks, so most of the 10,000 pool is sub-pixel/fogged at spawn.
- Trigger/specific case: Enable storm, go underground or fly high, or stand in a map corner.
- In-game/runtime effect: Haze with no snow indoors/underground (looks like a screen tint bug), empty air at altitude, visibly thinner storm at borders.
- Suggested fix: Spawn in a Y band around `camera_y` clamped above the surface (e.g. `max(surface+1.5, camera_y-8)` .. `camera_y+20`), retry/reflect out-of-bounds XZ a few times like vortex spawn, cap effective spawn radius (e.g. min(render_distance, 48)) with stronger near bias, and skip haze when the camera column top is above the camera (under cover) if that is the intended look.

### [F8] Hot-path cost: full-array scans, per-flake locked map probes, per-flake lighting/trig, full re-tessellation — Severity: Low; Category: performance
- Location: lines 205-208, 305-308, 424-464, 503-517, 556-621; probes at 181/348/500.
- Evidence: Every spawn linearly scans from slot 0 for a dead flake (205); update and render each scan all 10,000 + 1,400 slots per frame; `snow_ground_update` calls `map_height_at` on every cell change (176), and at ~10 blocks/s horizontal speed a flake crosses a cell boundary roughly every 0.1s, while `map_height_at` takes a pthread rwlock per call (map.c:829-836; map.h:56 notes bulk readers should hold one lock and use `_nolock` variants). Render calls `lighting_particle_color` per drawn flake (588/617), update does 3 trig calls per alive flake (436-438), spawn does 2 `window_time()` + 4 double `sin` per flake via wind helpers (209-210). Cube mode emits 6 faces/flake: up to 68,400 quads / 273,600 vertices rebuilt and re-uploaded every frame, vs 11,400 quads billboarded.
- Why wrong: Steady-state demand is ~2000 spawns/s, but landing truncates the initial life (age resets at 460-461), so occupancy is not 2000 x (2.55s + 2.2s) as a naive sum suggests: steep flakes land after ~0.7s on average then linger ~2.2s, near-horizontal ones mostly expire airborne, giving roughly 5,000-6,000 alive (~1,800 airborne, the rest landed) before out-of-bounds rejection — well under the 10,000 cap. Spawn scans therefore normally find a dead hole well before slot 10,000, and ground probes (airborne flakes only, on cell change) are on the order of 2x10^4 locked `map_height_at` calls/sec. The real cost is render-side per-flake lighting/tessellation, with no frustum or Y culling (560-562 is XZ-only), so flakes behind the camera are fully tessellated, and cube mode multiplies tessellation by 6.
- Trigger/specific case: Storm on, `rain_snow_3d` on, low-end CPU; cost is paid even where most flakes are invisible (F7).
- In-game/runtime effect: Frame-time cost from CPU tessellation (worst in cube mode) and per-flake lighting, some lock traffic contending with the map collapse worker, and realloc growth of the tesselator (tesselator.c:295-329 doubles `quad_space`, retained until deinit; reset does not shrink it).
- Suggested fix: Keep a free-list/ring cursor for spawn slots; cache wind angle/strength/gust once per update instead of per spawn/vortex; only probe ground when `q->y` is within falling distance of last `ground_y` (or batch probes under one map read lock); add frustum/Y culling before lighting/tessellation; consider distance-based size/alpha so far flakes can be dropped from the pool entirely (F7 radius cap).

### [F10] Vortex lifecycle inconsistencies: drift-out motes not capped, frozen-orbit linger, respawn blocked by references — Severity: Low; Category: logic/state machine
- Location: lines 263-292, 466-501, 503-517.
- Evidence: Expiry/out-of-bounds at 471 caps mote remaining life to 1-2s before `v->active = 0`, but drift-out at 496-498 deactivates with no cap; motes keep orbiting the inactive vortex's frozen centre/base_y (516 passes `&snow_vortexes[q->vortex]` regardless of `active`); spawn refuses inactive-but-referenced slots (267-275) and the caller still resets the spawn timer to 2.4-5.2s on failure (406-408).
- Why wrong: Two exit paths give different linger behaviour (up to 2.4s full life orbiting a point outside the map vs capped fade), and a far-away active vortex keeps counting toward the desired-count budget (242-246), while a dead-but-referenced vortex keeps only its slot (not the budget) unavailable — if all slots are referenced, respawn fails despite `active < desired` — delaying a replacement near the player after teleporting/moving fast. There is also no distance-to-camera kill for vortexes.
- Trigger/specific case: Vortex drifts across the map border; player flies/teleports away from active vortexes.
- In-game/runtime effect: Snow devils lingering outside the world edge or absent near the player for several seconds after moving.
- Suggested fix: Factor the mote-cap into a `kill_vortex(i)` helper used by both exits; on spawn failure retry sooner (e.g. 0.5s); deactivate/recycle vortexes farther than render distance from the camera.

### [F11] Empty columns get ground at the map ceiling: snow piles on an invisible roof — Severity: Low; Category: edge case (cross-file contract)
- Location: lines 181, 199-201, 260-262, 348, 500.
- Evidence: All ground/spawn heights derive from `map_height_at`, which returns `map_size_y - 1` for an empty column (map.c:834-835, "Empty column: ground-height fallback").
- Why wrong: Over a completely empty column (dug-out pit to void, void areas of custom maps) `surface`/`ground_y` become `map_size_y`, so flakes spawn above the map and land/pile at ceiling height in mid-air; a vortex would likewise spawn at the ceiling if `map_isair(h+2/h+5)` returns air for those above-map y values (libvxl out-of-bounds behaviour not verified; `map_isair_nolock` maps them to negative internal y, map.c:859-861). The `if(y < 1.0F) y = 1.0F;` guard (202-203) never addresses this end. Vortex motes additionally keep a stale `ground_y` when out of bounds (347-349 has no else, unlike 182-183).
- Trigger/specific case: Storm over a bottomless pit/void column.
- In-game/runtime effect: Floating snow layer/vortex at world ceiling over the pit.
- Suggested fix: Treat `h >= map_size_y - 1` (or a dedicated empty-column signal if available) as no-ground: kill flakes entering such columns / refuse vortex placement, and set mote `ground_y = 1.0F` out of bounds for consistency.

### [F12] Vortex spawn distance exceeds its own max area and the render cull at small render distances — Severity: Low; Category: logic/visual
- Location: lines 247-256; mote cull at 598-600.
- Evidence: `max_area` is capped to 30, floored to 8, then `float dist = 5.0F + snow_randf() * max_area;` so spawn distance is 5..(5+max_area), up to 35, not up to `max_area`.
- Why wrong: For `render_distance=20`, vortexes spawn up to 25 away but their motes are culled beyond 20; for `render_distance=8` (`max_area=8`) they spawn 5-13 away. Only at `render_distance >= 35` is every spawn inside the cull. Since desired count is 1 below render distance 55 (242), the sole vortex can be entirely invisible and may expire (life 4-10s, drift is slow) before entering cull range, while still consuming the desired-count budget and mote emissions.
- Trigger/specific case: Storm on with render distance under ~35, worst at the minimum settings.
- In-game/runtime effect: Missing/rare snow devils at low render distance despite the feature being on.
- Suggested fix: `dist = 5.0F + snow_randf() * fmaxf(0.0F, max_area - 5.0F);` and clamp effective spawn distance to the render cull; if 5..35 is intended, rename `max_area` and do not count/emit for vortexes beyond the cull.

## Suspected issues / needs runtime test
### [S1] `dt` is not sanitized inside the function: NaN poisoning and huge-step emptying — Severity: Low (suspected); Category: edge case
- Location: lines 357-359, 394-418, 424-463, 503-517, 328, 341.
- Evidence: Only `if(dt <= 0.0F) return;` — NaN passes. NaN dt poisons `snow_emit_timer/gust_timer` permanently (NaN arithmetic, clamps compare false) until toggled off/reset, and in vortex motes gives `u = NaN`, NaN position, then `(int)x` at 341 is UB. A huge finite dt mostly expires flakes at the age check (428-430) before integration (a ~0.5-2s step instead integrates some flakes in one jump, past the bounds/landing checks at 449-454), and vortexes/motes all expire — storm empties, then refills over ~5s.
- Why suspected (downgraded): The sole caller found passes `step = fmin(dt, PHYSICS_STEP_TIME)` in a `while(step > 0 && ... && catchup_count < 4)` loop (main.c:2986-3010), so NaN/huge frame dt does not reach this function as NaN/huge `dt` (`fmin` discards NaN, the cap bounds magnitude; the value of `PHYSICS_STEP_TIME` itself was not verified). This is now only API-robustness if a future caller passes raw dt.
- How to test: Confirm `PHYSICS_STEP_TIME` is a sane positive constant; only a direct unit call with NaN/huge dt exercises the poisoning.
- Suggested fix: `if(!(dt > 0.0F)) return; if(dt > 0.1F) dt = 0.1F;` at entry regardless of caller guarantees.

### [S2] Long-session time precision: float `window_time` drives all phase math — Severity: Low (suspected); Category: portability/visual
- Location: lines 141-156, 329-340, 435-438, 670.
- Evidence: `window_time()` returns float (window.h:172); snow casts it to float phase `t` for turbulence/mote positions. Float32 spacing is ~0.002s at 4.5h, ~0.008s at 24h, ~0.06s at a week, so `sinf(t*1.9F + ...)` phases step visibly; the SDL branch caches its performance-counter origin so the value is seconds since start (window.c:1019-1024), so this is only a long-session effect, not a since-boot offset.
- How to test: Run/fake `window_time` at large offsets (e.g. +86400, +604800) and compare turbulence smoothness.
- Suggested fix: Accumulate a local double/float storm clock from dt (reset on toggle) for phase math instead of absolute wall time.

### [S3] Haze may cover non-world/HiDPI-mismatched output; degenerate window size — Severity: Low (suspected); Category: GL/UI
- Location: lines 624-626, 666-692. `draw_haze` is always true when rendering, quad uses `settings.window_width/height` with `matrix_ortho(...,0,w,0,h,...)`, depth test disabled.
- Why suspected: Render is not gated on world readiness at the call site snippet (main.c:506) while update is (main.c:3008-3010), and whether `window_width/height` are drawable pixels vs logical points on HiDPI was not verified; w/h = 0 (minimized) makes a degenerate ortho (possible inf/NaN matrix, restored afterwards).
- How to test: Toggle storm, disconnect/map-transfer and resize/minimize/HiDPI-scale; check haze coverage and whether it tints loading screens.
- Suggested fix: Early-out if `w <= 0 || h <= 0`; confirm units against the HUD ortho convention; gate haze on the same world-ready condition as update if tinting menus is unintended.

### [S4] Vortex mote position uninitialized at spawn; update-after-deinit resurrects tesselator — Severity: Low (suspected); Category: robustness
- Location: lines 296-323 (no `q->x/y/z` assignment), 370-376, 734-740.
- Evidence: A reused mote keeps its previous position (or 0,0,0 after reset) until `update_snow_vortex_mote_position` runs later in the same update (516), so current call order masks it, and the render alpha gate (`q->age/0.15F` at 602, age=0 at spawn) would also mask a render before that update; likewise `snowstorm_update` after `snowstorm_deinit` recreates the tesselator, which is only correct if a GL context is current.
- How to test: Code inspection suffices; would only bite if render is ever called between spawn and mote update, or deinit/update ordering changes.
- Suggested fix: Initialize `q->x/y/z` to the vortex centre at spawn; document/assert the deinit contract.

### [S5] `M_PI` availability and gust/turbulence feel (no drag) — Severity: Low (suspected); Category: portability/gameplay-feel
- Location: lines 28, 151, 166; acceleration 436-445.
- Evidence: `<math.h>` is included before `common.h` (28 vs 32) and no `M_PI` definition was found in common/glx/matrix headers, so strict-C/MSVC-style builds may fail where feature-test macros are not already set. Separately, gust acceleration (`gx*1.2F`) and turbulence integrate into velocity with no drag/relaxation toward baseline wind (only the 34 cap), and turbulence phase `t*1.9F + q->y*0.11F` is near-stationary for flakes falling at vy≈17.3, giving sustained one-direction acceleration to the cap.
- How to test: Build with `-std=c11 -pedantic` / MSVC; in-game, watch whether post-gust flakes retain surge speed until death and whether a subset streaks horizontally at cap speed.
- Suggested fix: Define a local `SNOW_PI` constant; add mild velocity relaxation toward the current wind vector.

### [S6] Emit caps + timer backlog make density step-rate dependent (formerly F9) — Severity: Low (suspected); Category: logic/frame-rate dependence
- Location: lines 394-418.
- Evidence: `while(snow_emit_timer >= 0.0005F && emits < 48)` (2000/s nominal, cap reached only when step dt > 0.024s) and backlog clamp `if(snow_emit_timer > 0.12F) snow_emit_timer = 0.12F;` (same pattern 412-418 for vortex motes, cap binds below ~9.3 steps/s).
- Why suspected: The caller does not pass raw frame dt: `step = fmin(dt, PHYSICS_STEP_TIME)` with up to 4 catchup iterations (main.c:2986-3010), so low FPS alone creates multiple capped steps (or slow-motion past the catchup cap), not one large step. If `PHYSICS_STEP_TIME <= 0.024` (e.g. 1/60, value not verified) the cap never binds and no backlog forms. If it exceeds 0.024, spawn rate falls (at step 1/30: 1440/s of simulation time) while the timer stays pinned at the 0.12 backlog, which then drains at 48/frame for ~16 frames once steps return to 1/60 (net -0.0073s/frame), a clump of same-age flakes.
- How to test: Read the `PHYSICS_STEP_TIME` definition; if it is <=0.024 this is dead code, not a bug.
- Suggested fix: Scale the per-step cap with dt (`cap = ceil(dt/0.0005)+slack`) or drop backlog beyond one step's worth (`snow_emit_timer = fminf(snow_emit_timer, dt)`) instead of retaining 0.12s.

## Gameplay / physics / feel risks
Cosmetic and client-side only: no collision, damage, or server state, so gameplay impact is limited to visibility (dense flakes + ~7% haze at 670) for players who opt in. The feel risks are F1 (teleporting onto roofs), F5 (popping), F6 (wrong streak axis), F7 (no snow at altitude/underground, thin at borders), S6 (density would depend on step rate only if the physics step exceeds 24ms), F10 (vortexes left behind), and S5 (gust velocity never relaxes; phase-locked turbulence). Landed flakes form a static, full-alpha layer that blinks out (F5) and can float after block edits (F1).

## Suggestions (not bugs)
1. Update the stale header comment (20-26, "There are no vortexes") and snowstorm.h description to match the vortex/haze implementation — prevents future maintainers deleting "dead" vortex code. Low effort/risk.
2. Remove dead code: redundant `if(settings.snow_storm)` at 394, `drawn == 0 && !draw_haze` at 625 (unreachable), `q->alpha` if F5 is fixed differently, and the double `snow_fade` in `snow_add_cube` (526/534, first fade's alpha is discarded). Low effort.
3. Factor the duplicated gust-envelope computation (149-154 vs 165-167) into one helper returning envelope; cache `snow_wind_angle/strength/gust_vector` once per update (also part of F8). Low effort, small perf win.
4. Precompute shaded palette colours per face in `snow_add_cube` instead of per-flake channel math (525-535); lighting still needs per-flake application, but the shade multiply/clamp (clamps at 530-532 are unreachable since shade ≤ 1.0 and channels are bytes) can be folded in. Low effort.
5. Add a tiny distance-based size floor/fade so far flakes do not shimmer as single pixels before the hard cull (560-562); combine with F5 fades. Low-medium effort, visual only.
6. Seed the RNG also on re-enable after reset, not only first tesselator creation (370-376 vs 719-732), so repeated toggles do not replay a continuing sequence from a predictable state. Trivial.

## Cross-file checks
- main.c:504-509, 2349-2355, 2986-3010 — render/deinit/update call sites, scene ordering (F2), world-ready gating asymmetry (S3), `step = fmin(dt, PHYSICS_STEP_TIME)` catchup loop (S1/S6).
- network.c:833-834 and 2188-2189/2314-2315/2436-2437/2614-2615 — `snowstorm_reset` on map transfer/connection reset; refill behaviour.
- snowstorm.h:4-9 — public API surface.
- config.h:45-47, 160-163 — `render_distance` float, window size ints, `snow_storm`/`rain_snow_3d` ints (F3).
- main.c:1146-1148, 1222, 1285, 2498, 2572 — spectator fog swaps `render_distance`; default 128 (F3/F7). glx.c:2038-2040 — non-finite render distance guard elsewhere (F3). hud.c:8245-8252 — storm mutually exclusive with rain/snow/dust in settings UI.
- map.h:29-31, 56-58, 78; map.c:829-845 — map sizes, per-call rwlock in `map_height_at`, empty-column ceiling fallback, `map_isair` locking wrapper (F1/F8/F11).
- window.h:172; window.c:457-459, 1019-1024 — `window_time` returns float seconds since start, GLFW vs SDL (cached origin) implementations (F4/S2).
- lighting.h:42-48; lighting.c:1206-1214 — `lighting_particle_color` contract, 0xAABBGGRR packing, light clamp 0..1.5 (F8; channel order verified consistent with common.h:144-148 `rgb` macro).
- tesselator.h:65-82; tesselator.c:39-42, 295-329, 420-489, 559-562 — create returns void (no failure to ignore), doubling realloc growth, addf/addf_simple/cube-face signatures (F8).
- matrix.h:24-28 (cglm `mat4`); duststorm.c:653-654, muzzleflash.c:641-642 — billboard right/up extraction matches existing convention, not transposed.
- flashlight_glare.c:271-303, main.c:1530-1730, muzzleflash.c:561-614 — codebase convention of saving/restoring separate blend factors (F2). camera.c:730-745, glx.c:1579-1591, font.c:429-446 — texture enable save/restore conventions (F2). model.c:801-881 — team colour is set before use and reset to white, so snowstorm leaving white (655/700) is consistent.
- particle.c:859-863 — ordinary rain clamps spawn area to 15 and spawns relative to `player_y+20`, contrasting F7.
- Arithmetic checked: 2000 emits/s, emit cap binds only at step >24ms (S6); steady-state ≈1,800 airborne / ≈5,000-6,000 total alive vs 10,000 cap (landing truncates initial life); 68,400 cube quads max; seed overflow at 4294.97s; vortex radius ≤ ~2.31; vortex spawn distance ≤35 vs cull (F12); fall-distance ranges vs spawn height (F5).

## Coverage statement
Read lines 1-740 of src/snowstorm.c in full (740 lines, 22851 bytes), every block in the table above. Cross-file evidence is limited to the grep snippets listed under Cross-file checks; no other file was read in full. Not verified: the value of `PHYSICS_STEP_TIME` bounding the caller `step` in main.c, config-file validation ranges for `render_distance`/window size, `tesselator_draw/free` internals and GL state they touch, `map_isair` out-of-bounds behaviour, `lighting_particle_light` cost, HUD draw order relative to haze, HiDPI window-size units, and any runtime behaviour (no build or execution performed). Findings depending on those are labelled suspected (S1-S6) rather than confirmed.

## Verification pass 1
- Source lines re-read: 740; findings checked: 16; corrections: (1) F8 steady-state occupancy/probe arithmetic corrected (landing truncates initial life; ~5,000-6,000 alive, ~2x10^4 probes/s, not ~9,500/10^5) and severity Medium->Low; (2) F9 moved from confirmed to suspected S6 — caller `step=fmin(dt,PHYSICS_STEP_TIME)` catchup loop means low FPS does not create a large step, cap binds only if physics step >24ms, and backlog drain is ~16 frames at 60fps not ~5; (3) S1 severity Medium->Low and huge-dt mechanism corrected (age expiry before integration), NaN/huge frame dt bounded by caller fmin/cap; (4) S2 SDL since-boot speculation removed (origin cached, seconds since start, window.c:1019-1024); (5) F3 spectator-fog nuance corrected (swap is draw-only, UB cast uses normal value in update) and small-positive render_distance spawn/cull mismatch added; (6) F10 desired-budget wording corrected (dead-but-referenced vortex blocks only its slot, not the budget); (7) F11 vortex-at-ceiling sub-claim qualified on unverified libvxl out-of-bounds `map_isair`; (8) S4 noted render alpha gate also masks stale mote position; header/coverage-row/cross-file/gameplay/arithmetic/coverage-statement references updated to match (F12/S6, S1-S6); false positives removed/downgraded: F9 confirmed->S6 suspected (severity downgrades: F8, F9/S6, S1); missed findings added: F12 (vortex spawn distance 5+max_area up to 35 exceeds max_area/render cull below render_distance 35); coverage fixes: none to ranges — table already tiled 1-740 contiguously and block ranges match source; only finding-ID references in rows 237-294 and 356-419 updated; remaining unverified: `PHYSICS_STEP_TIME` value, config-file validation ranges for render_distance/window size, libvxl out-of-bounds `map_isair`, tesselator_draw/free internals and GL state they touch, lighting cost, HUD order vs haze, HiDPI window-size units, runtime behaviour (no build/execution).
