# Audit: src/particle.c
- Lines/bytes: 1074 lines, 51695 bytes.
- Role: Owns the global particle pool and its update/render paths for block debris, blood/casings, extension smoke/trail/muzzle-flash/rocket-wisp, rain, puddles and snow. It also contains all emitters for those types, including weather spawning around the local player/camera and the GL state handling for textured rain/animated-debris passes. Types are magic numbers (246 puddle, 249 wisp, 250 flash, 251 crumb, 252 smoke, 253 rain, 254 snow, 255 debris; other values treated as weapon casings).
- Overall risk verdict: **High-ish for a cosmetic system.** No evidence of a remotely-triggerable memory bug in normal flow, but landed snow is immortal and permanently fills its 12000 cap (F1), weather emitters index `players[-1]` if the local-id sentinel is negative (F2), GL state restoration is incomplete (F3), and transparent rain-quad texels write depth (F10). Several input-validation gaps (dt/amount/radius/NaN) are caller-dependent.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-41 | License, includes | GPL header; includes common/window/camera/map/water/matrix/particle/model/weapon/config/glx/tesselator/entitysystem/player/texture/lighting | OK |
| 42-66 | Globals, constants, stats | `particles`, 3 tesselators + anim tesselator, anim grid/FPS, weather timers, snow/puddle caps, stats counters | F9, S6 |
| 67-80 | `particle_deinit`, `particle_init` | Destroy entity system, free tesselators; create pool (256) and tesselators | S6 |
| 81-95 | `particle_anim_layout` | Infer sprite-sheet cols/rows from texture size; square/missing = 8x8 | S6 |
| 96-100 | `particle_update_ctx` | Hoisted dt + time | OK |
| 101-146 | `particle_update_single`: puddle/rain | 246 lifetime only; 253 gravity, cached-ground or axis `map_isair` death | F4, F7, S1, S3 |
| 147-178 | Update: fade gate, smoke/flash/crumb/wisp | Fade-time table, size death threshold; 252 rises, 249 drifts, 250/251 static, no collision | F6, S7 |
| 179-207 | Update: gravity, snow cached ground | -32 gravity, snow vy cap -6, landed-snow ground snap + fade reset | **F1**, F7 |
| 208-253 | Update: general collision/friction | Per-axis destination-cell bounce, polynomial friction, integrate | F4, S1, S3 |
| 254-259 | `particle_update` | Iterate pool, publish count stat | S1 |
| 260-268 | `particle_render_ctx` | Tesselators, anim layout, hoisted time, render-distance² | S6 (cols/rows zero-initialised by designated initializer if no anim; unused then) |
| 269-320 | `particle_render_single`: cull + puddle | Horizontal distance cull; 246 cube or XZ billboard shrinking with lifetime | F8 |
| 321-365 | Render: rain | 253 vertical XZ billboard, texture index clamped 0-2, UV quad | F8, S6 |
| 366-426 | Render: fade, crumb cube, smoke/flash/wisp billboard | Duplicate fade table, half-size threshold, XZ billboards | F6, F8 |
| 427-522 | Render: anim sprite / debris cube / snow / casing | Full billboard + sprite frame; 255 cube; 254 cube or 2 faces; else kv6 casing via matrix stack | F6, F8, S5, S8 |
| 523-541 | `particle_fixed_texture_state` | Fixed-function texture enable/env, no-op on Core/GLES2 | F3 |
| 542-617 | `particle_render` | Clear tesselators, iterate, draw generic, then anim (blend/alpha-test/no-cull), then rain (blend/no-cull) | **F3**, F10 |
| 618-637 | `particle_create_casing` | Spawn casing from player gun pos/orientation/dir, type=weapon | S5 |
| 638-672 | `particle_create` | Random-direction debris/blood, type 255, block=0 | S2 |
| 673-709 | `particle_create_block` | Same + block=1, random anim phase | S2 |
| 710-750 | `particle_create_crumb`, `particle_create_flash` | Immortal trail knot; static flash(es) | S2, S7 |
| 751-761 | `particle_crumb_is`, `particle_clear_crumbs` | Remove all type 251 via iterate | OK |
| 762-792 | `particle_create_smoke` | Ball-seeded rising puffs, radius floored at 0.1 | S2 |
| 793-824 | `particle_create_wisp` | Ball-seeded drifting wisps, radius floored at 0.1 | S2 |
| 825-909 | `particle_create_rain` | 50 drops / 0.05s tick in ±min(15,rd) box, +20..25 height, cached ground; calls puddles | **F2**, F5, F7, S3, S4 |
| 910-993 | `particle_create_puddles` | Cluster of 246 specks on column top, cap 900, water-level/top checks | F2, F5, F8, S3 |
| 994-1074 | `particle_create_snow` | 225 flakes / 0.05s tick in ±render_distance box, +40 height, cap scan 12000 | **F1, F2**, F5, F7, S3, S4 |

## Confirmed bugs
### [F1] Landed snow resets its fade every frame and never dies — Severity: High; Category: logic / resource exhaustion; Location: lines 195-207 (with 151-157, 1029-1042)
Evidence: `if(p->y + movement_y <= p->ground_y) { p->y = p->ground_y; p->vy = 0.0F; p->fade = ctx->now; return false; }`
Why wrong: The comment says fade-from-landing so a flake gets its 16s settle time, but after landing `y == ground_y` and gravity makes `movement_y < 0` every subsequent update, so the branch re-fires and `fade = now` is refreshed forever. The size gate at 154-157 therefore always sees age ≈ 0. There is no landed flag or one-shot transition.
Trigger/specific case: Any snowflake reaching the ground (vx=vz=0, the only way snow is spawned at 1063-1065).
In-game/runtime effect: Landed flakes stay full-size forever; pool grows to `PARTICLE_SNOW_MAX` 12000, after which `particle_create_snow` returns early forever — snowfall permanently stops for the session while 12000 flakes are updated/tessellated every frame (24 verts each in 3D mode = 288k verts). Flakes also float forever if their block is removed.
Suggested fix: Only reset fade on the transition, e.g. add a landed state (reuse `lifetime` as landed flag or check `p->vy != 0.0F` before snapping — but vy is re-accelerated by gravity at 182 before the check, so test a dedicated flag / set `ground_y = -INF` after landing and handle resting separately). Simplest: `if(!p->lifetime) { p->lifetime = 1; p->fade = ctx->now; }` with lifetime zero-initialised at spawn, plus keep y pinned while landed.

### [F2] Weather emitters do not reject negative `local_player_id` — Severity: High; Category: OOB read; Location: lines 847-849, 923-925, 1014-1016
Evidence: `if(local_player_id >= PLAYERS_MAX) return; struct Player* local = &players[local_player_id]; if(!local || !local->connected) return;`
Why wrong: Only the upper bound is checked. `&players[idx]` is never NULL for any idx, so the `!local` check is dead and gives no protection. Cross-file, other code explicitly treats negative as a real sentinel (camera.c:197, hud.c:1540,2973 check `local_player_id < 0`), and the main-loop caller gates only on `settings.rain/snow && !storm_weather` (main.c:3002-3006), with no local-validity check in that block.
Trigger/specific case: `particle_create_rain/snow` (or puddles via rain) called while `camera_mode != CAMERAMODE_SPECTATOR` and `local_player_id == -1` (not yet joined / disconnected / between maps; enclosing main-loop gate not verified).
In-game/runtime effect: Reads `connected`/`pos` from `players[-1]` — crash or garbage spawn position/weather around a bogus point.
Suggested fix: `if(local_player_id < 0 || local_player_id >= PLAYERS_MAX) return;` in all three places (hoist a `particle_weather_origin()` helper, which also removes the triplicated block).

### [F3] `particle_render` does not restore GL state (anim-only path worst) — Severity: Medium; Category: GL/resource state; Location: lines 544-545, 573-587, 594-616, 526-541
Evidence: Saved `particle_cull_was_on/blend_was_on` are restored only inside `if(rain_quads > 0)` (614-615). The anim block unconditionally does `glEnable(GL_CULL_FACE); ... glDisable(GL_BLEND); particle_fixed_texture_state(false);` (583-586).
Why wrong: If animated debris is drawn but no rain: cull is forced on and blend forced off regardless of entry state. In all textured paths: blend func is overwritten (577/600) and never restored, alpha-test is forced off (584) even if it was on with another ref, fixed-function `GL_TEXTURE_2D` is disabled (536) even if it was enabled, texture env mode is set to MODULATE (533) and not restored, active texture is forced to TEXTURE0 (574/597), and the previously bound texture is replaced with 0 (582/611). The generic-particle draw (566) conversely inherits caller texture/blend/cull state untouched.
Trigger/specific case: Particle animations on, block broken, no rain; or any caller that renders after `particle_render` assuming its state (main.c:504-506 immediately calls duststorm/snowstorm render).
In-game/runtime effect: Subsequent passes can lose blending/alpha-test/texturing or gain culling — flickering/invisible geometry or wrong transparency in unrelated systems, order-dependent.
Suggested fix: Save/restore around the whole function: cull, blend + blend func, alpha-test enable/ref (via glx query or track), texture enable/env (fixed path), active texture and bound texture; restore unconditionally at exit, not only in the rain branch.

### [F4] Point/destination-only collision: tunneling and stuck-in-solid debris — Severity: Medium; Category: physics/collision; Location: lines 135-144, 210-224, 247-249
Evidence: Each axis tests only `!map_isair(p->x + movement_x, p->y, p->z)` at the destination point; no swept test, no particle radius, no depenetration.
Why wrong: (a) A step larger than a cell jumps clean through 1-block floors/walls if the landing cell is air. Debris/casings reach vy ≈ -34 (gravity -32 vs `pow4_tys` drag equilibrium) so at 30fps movement_y ≈ 1.15 blocks/frame — floor tunneling at low fps or after hitches. Rain's non-vertical path (135-140, currently unreachable since rain spawns vx=vz=0) has the same flaw. (b) A particle spawned inside a solid cell (blood/block debris at a hit surface) has every axis destination still solid, so movement is zeroed and velocity sign-flipped/decayed each frame: it stays stuck inside the block until fade instead of ejecting. (c) Any axis hit (wall/ceiling) sets `on_ground`, applying ground friction and <0.1 velocity zeroing to all axes (230-240), so wall grazes kill vertical motion.
Trigger/specific case: Casing/debris falling several blocks at ≤30fps; hit particles spawned at block faces.
In-game/runtime effect: Casings/debris fall through floors, blood specks embedded in walls, unnatural sticking.
Suggested fix: Substep movement so per-step displacement < ~0.5 cell (cap substeps), or sweep each axis cell-by-cell; if starting cell is solid, skip collision until it exits / push out along velocity. Set `on_ground` only for downward Y hits.

### [F5] Weather emitter rates are frame-rate dependent; timer remainder discarded — Severity: Medium; Category: dt/frame-rate dependence; Location: lines 831-838, 868, 912-915, 998-1005, 1027
Evidence: `rain_timer += rain_dt; if(rain_timer < 0.05F) return; rain_timer = 0.0F;` then a fixed 50 drops; snow identical with 225. Puddles do `puddle_timer += 0.05F` per rain tick regardless of actual elapsed time.
Why wrong: Resetting to 0 instead of `rain_timer -= 0.05F` discards overshoot, and particles-per-tick is not scaled by elapsed time. At 30fps a tick fires every 2 frames (0.0667s) → 750 drops/s not 1000; at 10fps every frame but half the time discarded → 500/s; at 144fps tick every 8 frames → ~900/s. Snow varies ~3375-4500/s likewise. Puddle cadence stretches with rain-tick period.
Trigger/specific case: Any frame rate that is not an exact divisor of 20Hz ticks.
In-game/runtime effect: Rain/snow density visibly depends on fps; low-fps machines get thinner weather (arguably a perf feature, but undocumented and non-monotonic).
Suggested fix: `rain_timer -= 0.05F` (loop while >= 0.05 to catch up, capped), or scale count by accumulated time with a fractional carry.

### [F6] Update/render fade thresholds disagree by 2x — particles go invisible before they die — Severity: Low; Category: logic/visual; Location: lines 154-157 vs 373-376
Evidence: Update kills when `p->size * (1 - age/fade_time) < 0.01F`; render hides when `p->size / 2.0F * (1 - age/fade_time) < 0.01F`.
Why wrong: Render threshold is reached first. E.g. size 0.1 debris/casing: invisible from age fraction 0.8, alive until 0.9; size 0.04: invisible at 0.5, alive to 0.75. Casings use a fixed-size kv6 model that doesn't shrink at all (506-517) yet pop out at fraction 0.8. Crumbs (251) with size < 0.02 are never drawn but live until cleared; size ≤ 0.01 crumbs die on first update despite the "never fades" design (370-372).
Trigger/specific case: Every generic particle's tail; small trail crumbs.
In-game/runtime effect: Premature pop-out, wasted simulation/collision for invisible particles.
Suggested fix: Share one helper `particle_fade_size(p, now)` used by both, with one threshold; exempt 251 from the size-death gate or clamp crumb size at creation.

### [F7] Cached `ground_y` is stale and spawn-height logic teleports/kills weather indoors — Severity: Low; Category: gameplay logic; Location: lines 900, 1067, 195-203, 125-130
Evidence: `ground_y` is sampled once at spawn (`map_height_at(...) + 0.5F` rain, `+ 1.0F` snow) and never refreshed.
Why wrong: Blocks placed/removed after spawn are ignored: rain falls through a newly-placed roof to the old ground, dies in mid-air over a removed block; snow lands on air (permanently, per F1). If the player is underground/indoors under a tall structure, snow spawns at player_y+40 which can be *below* `ground_y` (roof top): first update sees `y + movement_y <= ground_y` and snaps the flake *up* to the roof. Rain in the same spot dies instantly — so indoor/cave weather consumes emitter budget and (snow) cap for invisible roof flakes.
Trigger/specific case: Building/digging during weather; standing in a cave or tall building while it snows.
In-game/runtime effect: Weather through roofs, floating snow, no snow left after exiting a cave (compounded by F1).
Suggested fix: Reject spawns whose spawn y is below `ground_y` (column top above spawn), and/or re-sample height when close to ground; at minimum don't snap upward (`if(p->y > p->ground_y && p->y + movement_y <= p->ground_y)`).

### [F8] Billboard/face orientation makes weather vanish from some angles; puddles aren't flat — Severity: Low; Category: visual/gameplay feel; Location: lines 282-319, 327-365, 400-426, 490-504
Evidence: Puddle/smoke/rain billboards use only the XZ camera direction (`dx = camera_x - p->x; dz = camera_z - p->z`); 2D snow draws only `CUBE_FACE_X_N/X_P` (502-503); puddle quad is vertical, centred at `h + 1.02` with half-size ~0.03-0.065 (978, 286, 310-315).
Why wrong: XZ billboards are edge-on (invisible) looking straight down/up; rain streaks disappear in top-down view. 2D snow faces have ±X normals, so flakes are thin/invisible looking along Z and only full-width looking along X — snow density appears to change as you yaw. Puddles, described as "flat on the ground" (107), render as tiny vertical specks, not ground discs; clusters (radius up to ~5.5, 952-953) read as sparse dots, and parts on sloped terrain step/float at differing heights.
Trigger/specific case: Looking down at rain; rotating 90° in snow with `rain_snow_3d` off.
In-game/runtime effect: Weather pop/thinning by view angle; puddles barely read as puddles.
Suggested fix: Use the full 3D billboard basis already implemented for anim sprites (434-458) for smoke/puddle, add Y-facing quad for puddles lying flat, and draw snow 2D as a billboard or 4 side faces.

### [F9] `particle_stats_total_created` signed-overflow on long sessions — Severity: Low; Category: overflow; Location: lines 63-65, increments throughout (e.g. 906, 1072)
Evidence: `int particle_stats_total_created` incremented per spawn; snow alone is up to 4500/s, rain 1000/s.
Why wrong: Rain alone at ~1000/s reaches INT_MAX in ~596 hours; signed overflow is UB, not wrap. The naive combined ~5500/s (~108h) is not sustained while F1 stands, because snow creation stops permanently at the 12000 cap after ~12k increments (unless the pool is repeatedly cleared/refilled or F1 is fixed, in which case ~108h applies; rain+snow can co-run, main.c:3002-3006). `particle_stats_count = particles.count` (258) also truncates size_t→int in principle.
Trigger/specific case: ~25-day session with rain on (or ~4.5 days combined weather if F1 is fixed / pool repeatedly refilled).
In-game/runtime effect: UB in theory; in practice stat goes negative/garbage.
Suggested fix: Make counters `long long`/`size_t` (header change) or saturate.

### [F10] Rain pass writes depth for transparent texels — Severity: Low; Category: GL/visual; Location: lines 594-616 (contrast 568-587)
Evidence: The rain pass enables blend and disables cull, binds each raindrop texture and draws (597-608), but nothing in this file disables depth writes (`glDepthMask`) or enables an alpha test for rain. The anim pass directly above does enable alpha test (578) precisely so, per its comment (568-572), transparent frame padding never writes depth.
Why wrong: Blended texels with alpha 0 still pass the depth test and write depth (assuming the caller's depth mask is on, as for world rendering, and `tesselator_draw` does not manage it internally — unverified). The invisible margins of each rain quad therefore stamp a rectangular depth occluder.
Trigger/specific case: Rain present with overlapping streaks, or a transparent pass drawn afterwards (main.c:505-507 immediately draws duststorm/snowstorm/lightning after `particle_render`).
In-game/runtime effect: Farther rain streaks and later transparent effects can be occluded by invisible quad margins — rectangular cut-outs / rain self-occlusion sparkle.
Suggested fix: `glDepthMask(GL_FALSE)` around the rain draws and restore it (with the other state in F3), or enable the same alpha-test cutoff as the anim pass for rain.

## Suspected issues / needs runtime test
### [S1] No dt validation in `particle_update` — Severity: Medium (suspected); Category: edge cases; Location: lines 102-105, 226-227, 255-258
Evidence: `float dt = ctx->dt;` used unchecked; friction polynomials `pow1_tys/pow4_tys` exceed 1 for dt ≳ 0.90 (pow1 ≈ 1.25 at dt=1) or dt < 0, and pow1 ≠ 1 at dt=0 (0.999991).
Why suspected: Caller passes `step` (main.c:2998), suggesting a fixed/clamped step, but that contract isn't visible in this file. With dt=NaN: puddle/rain lifetimes become NaN and `<= 0` is false (immortal), velocities/positions become NaN, and NaN is passed to `map_isair`. Negative dt reverses gravity/lifetimes and amplifies velocity via friction > 1.
How to test: Call `particle_update(NAN/-0.016/1.0)` with each type alive; check pool drains and no NaN positions persist. Fix regardless: `if(!(dt > 0.0F)) return; dt = min(dt, 0.1F);` in `particle_update`.

### [S2] Emitter APIs accept unbounded `amount` and NaN/Inf radius/size/velocity — Severity: Medium (suspected); Category: untrusted input / memory; Location: lines 639-672, 674-709, 733-750, 766-824, 714-729
Evidence: Loops `for(k = 0; k < amount; k++) entitysys_add(...)` with no clamp (negative amount is a safe no-op); smoke/wisp only floor radius (`if(radius < 0.1F) radius = 0.1F;`) which NaN bypasses.
Why suspected: Seen callers pass small constants (amount 1-8), but smoke is driven from `smoke_ext_render.c:196` with `radius, puffs` derived elsewhere (possibly server packets — not verified). NaN size ⇒ update gate `size < 0.01F` false and render gate false: an immortal particle tessellating NaN coords every frame. Huge amount ⇒ unbounded pool growth/hang/OOM in `entitysys_add`.
How to test: Trace smoke packet fields to `particle_create_smoke` args; fuzz amount/radius. Fix: clamp amount (e.g. ≤ 512/call), `if(!(radius >= 0.1F)) radius = 0.1F;` plus an upper radius clamp, reject non-finite pos/size in a shared add wrapper.

### [S3] Float→int truncation / NaN cast in map queries — Severity: Medium (suspected); Category: UB / coordinate error; Location: lines 135-140, 210-220, 877-900, 943-950, 1053-1067
Evidence: Update passes floats to `map_isair(p->x + movement_x, ...)` while puddle code casts explicitly `map_isair((int)cx, (int)WATER_LEVEL, (int)cz)`; spawns do `map_height_at((int)spawn_x, (int)spawn_z)` after bounds checks written as `spawn_x < 0 || spawn_x >= map_size_x`.
Why suspected: `map_height_at(int,int)` is confirmed (map.c:829); `map_isair`'s signature wasn't captured in cross-file grep. If it takes ints (likely), float coords truncate toward zero — wrong cell for negative coordinates (particle west/south of origin collides with cell 0). NaN camera/player pos passes all `<`/`>=` bounds checks (both false) and reaches `(int)NaN`, which is UB. Huge finite coords likewise.
How to test: Check map.h signature; set camera pos NaN in spectator + rain. Fix: `isfinite` checks on origin, `floorf` before cast, explicit `(int)floorf(...)` at call sites.

### [S4] Rain/snow don't check `map_height_at` failure — Severity: Low (suspected); Category: edge case; Location: lines 900, 1067 vs 947-949, 973-975
Evidence: Puddles check `if(center_h < 0 || center_h >= map_size_y - 1) return;`; rain/snow use the return unchecked.
Why suspected: The puddle checks imply `map_height_at` can return -1 (empty/water column). Then rain `ground_y = -0.5` falls through the world floor; snow `ground_y = 0` settles at world bottom.
How to test: Rain/snow over a column with no solid blocks. Fix: skip spawn if height < 0.

### [S5] Casing creation/render degenerate cases — Severity: Low (suspected); Category: null/degenerate input; Location: lines 619-636, 505-518
Evidence: `particle_create_casing` dereferences `p` unchecked; `.type = p->weapon` truncates to `unsigned char` (particle.h:31).
Why suspected: Callers pass `&players[k]`/`&players[local_player_id]` (player.c:1293, weapon.c:548 — the latter without visible bounds check in the snippet). The degenerate `matrix_pointAt` case (ox=oz=0, oy scaled to 0 after 0.5s) is NOT a bug: matrix.c:92-94 guards `if(l)` before normalising. If a weapon enum ever reached 246-255 it would collide with weather types.
How to test: Check weapon enum range and caller bounds. Fix: null/bounds guard, static-assert weapon < 246.

### [S6] Init/deinit non-idempotent; missing-texture handling — Severity: Low (suspected); Category: lifecycle/resources; Location: lines 67-80, 82-95, 554-560, 603-608
Evidence: `particle_init` unconditionally re-creates pool/tesselators with no guard; `particle_deinit` doesn't reset timers/stats; anim layout treats missing texture (w/h ≤ 0) as 8x8; rain binds `rain_textures[i]->texture_id` without the nonzero check anim gets at 554.
Why suspected: `entitysys_create` overwrites the struct (entitysystem.c:28-31 snippet) so double-init likely leaks the old buffer; update/render/create after deinit operate on freed/zeroed tesselators (safety depends on tesselator.c, not verified). A rain texture that failed to load (id 0) would draw untextured white streaks instead of being skipped; an anim texture with id but bad dims would sample a wrong 8x8 grid.
How to test: init→init, deinit→render, delete rain PNGs. Fix: `static bool ready` guard, reset timers in init, skip rain pass if any texture id is 0, require w/h > 0 for anim.

### [S7] Trail crumbs unbounded and immortal by design — Severity: Low (suspected); Category: resource growth; Location: lines 151-153, 386-395, 714-729, 759-761
Evidence: Type 251 fade_time 1e9; only removal is `particle_clear_crumbs()`.
Why suspected: Caller (`smoke_ext_render.c:65,77`) does clear on redraw, but if a trail grows without redraw or clear is missed on disconnect/map change, crumbs accumulate with no cap and are distance-culled only at render, still iterated in update+render forever.
How to test: Long trail session, watch `particle_stats_count`; disconnect mid-trail. Fix: cap crumbs (evict oldest) and clear on map disconnect if not already done elsewhere.

### [S8] Float time (`fade`) precision and anim frame cast on clock jumps — Severity: Low (suspected); Category: portability/overflow; Location: lines 154, 373, 460-462, 985; particle.h:33
Evidence: `float fade` and `float now` from `window_time()`, which returns `float` glfwGetTime() seconds since init (window.c:457-458, window.h:172); `int frame = (int)((ctx->now - p->fade) * PARTICLE_ANIM_FPS + p->anim_phase);`
Why suspected: Float ulp reaches ~0.008s at ~18h and ~0.06s at ~6 days, quantising the 0.2s flash and fade steps. A large backward clock jump makes the frame cast overflow (UB) before the modulo guard; modulo itself correctly handles ordinary negatives.
How to test: Run with fake large time / long uptime. Fix: store fade as double, or clamp age to [0, fade_time] before use.

## Gameplay / physics / feel risks
- F1+F7: snow permanently stops after ~12000 landed flakes; cave/indoor time accelerates cap exhaustion.
- F4: casings/debris tunneling through floors at low fps; wall-graze friction (on_ground on any axis) makes debris stick to walls.
- F5: weather density is fps-dependent (750 vs 1000 drops/s between 30 and 60fps).
- F8: rain invisible top-down, 2D snow yaw-dependent, puddles read as specks.
- F6: debris/casing pop-out before fade ends. F10: transparent rain-quad margins stamp depth over later transparent passes. Smoke (252) has no drag on vx/vz and no collision (by design, server-shaped) so puffs drift through walls; flash `amount > 1` spawns identical overlapping quads (733-750) — pure overdraw, no visual change since opaque.
- Rain has no fade-in/out and dies at `ground_y = top + 0.5` with streak half-height 0.4-0.7, so streaks visibly sink into the ground block before dying; snow centre settles exactly on the surface so half the flake is buried.
- Hot path: update+render iterate the whole pool (up to ~12k snow + ~1-1.5k rain typical (4k worst-case if ground death is missed) + 900 puddles + debris) every frame; snow/puddle cap scans are O(pool) per tick (930-934, 1035-1042); `window_time()` and 5-7 `rand()` calls per spawned weather particle (890-905, 1057-1070) despite hoisting elsewhere; debris does up to 3 `map_isair` calls per frame (locking cost per particle.h:34 comment). Square spawn area vs circular render cull wastes ~21% of snow spawns in corners; snow spawn box is ±render_distance (1047-1048) so density drops as render distance grows.

## Suggestions (not bugs)
1. Extract shared helpers: fade-time table (duplicated 151-153/370-372), weather-origin lookup (triplicated 842-855/919-928/1009-1022), random-direction spawn (`particle_create`/`particle_create_block` are near-identical). Benefit: F2/F6-class drift disappears. Risk: low, mechanical.
2. Replace magic type numbers with an enum in particle.h shared by update/render/emitters. Benefit: prevents S5 collisions, self-documenting. Risk: low.
3. Add a global pool cap with oldest-first eviction for non-weather particles. Benefit: bounds S2/S7 worst cases. Risk: medium — eviction policy may drop casings visibly; keep weather caps as-is.
4. Hoist `window_time()` once per emitter tick and use a small local RNG instead of `rand()` in weather spawns. Benefit: less libc call overhead at 5500 spawns/s. Risk: low.
5. Skip the generic-particle colour set (380-381) on paths that don't use `tess` (anim/casing), and early-out `particle_render` when pool is empty. Benefit: minor hot-path savings. Risk: low.
6. Give `particle_init`/`particle_render` `(void)` parameter lists to match particle.h:48,51. Benefit: prototype checking in older C modes. Risk: none.

## Cross-file checks
- particle.h:27-40 — `struct Particle` layout: `unsigned char type/block`, `float fade/size/ground_y/lifetime/anim_phase`, `int texture_id`. Used for F6/S5/S8.
- entitysystem.h:40-43, entitysystem.c:28-31/42-45/48-49/64-67 — pool is `void* buffer; size_t count/length`; create overwrites, destroy memsets, iterate callback-true removes. Used for S6, puddle/snow direct buffer scans (930-931, 1035-1036 are consistent with this layout).
- map.c:50-52, map.h:29-31 — `map_size_x/y/z` are `int` (512/64/512 defaults). map.c:829 — `int map_height_at(int,int)`. `distance2D` is a squared-distance macro (common.h:133), so the cull at 276-277 is correct. `map_isair`'s signature was not captured, so S3 remains unverified. `window_time()` is float glfwGetTime (window.c:457-458); `matrix_pointAt` guards zero length (matrix.c:92-94).
- config.h:45,159,163-164 — `render_distance` is float, `rain/rain_snow_3d/particle_animations` are int.
- camera.c:197, hud.c:1540,2973 — negative `local_player_id` explicitly guarded elsewhere (basis for F2).
- Callers: main.c:504 (render, duststorm/snowstorm after), 1970/2349 (init/deinit once), 2998-3007 (`particle_update(step)`, rain/snow gated only by settings/storm in that block); player.c:1204-1322, weapon.c:437-548, network.c:358-390, map.c:590 (debris amounts 2-8); grenade.c:349 (wisp amount 3); smoke_ext_render.c:65-197 (crumb/clear/smoke with externally-derived radius/puffs — derivation not read); smoke_ext_turrets.c:492-497 (flash). Arithmetic check: friction polynomials evaluated at dt 0-1 (pow1 > 1 beyond ~0.9); snow 225/0.05 = 4500/s, rain 50/0.05 = 1000/s.

## Coverage statement
Read all 1074 lines of src/particle.c in one numbered pass (lines 1-1074), plus the cross-file snippets listed above from a single batched grep. Not verified: `map_isair`/`len3D` signatures and semantics, `entitysys_add` growth/OOM behaviour, `tesselator_*` safety on zeroed/freed structs and whether `tesselator_draw` manages texture/blend/depth state internally (relevant to F3/F10), `lighting_particle_color` cost/format, smoke packet field validation upstream of `smoke_ext_render.c:196`, the enclosing main-loop gate around main.c:2998-3007, and whether `step` is clamped (S1). Verified in pass 1: `distance2D` squared macro, float `window_time`/glfwGetTime origin, `matrix_pointAt` zero guard. No runtime testing was performed.

## Verification pass 1
- Source lines re-read: 1074; findings checked: 17; corrections: (1) coverage row 260-268 cols/rows are zero-initialised, not uninit; (2) F2 evidence citation fixed (aimtrainer.c:23 is a struct field, not the global; camera.c:197/hud.c:1540,2973 guards + main.c:3002-3006 settings-only gate); (3) F4 stuck-in-solid wording (stuck/decaying flips, not positional jitter); (4) F9 overflow arithmetic (rain alone ~596h; combined ~108h unsustained while F1 caps snow creation); (5) S5 matrix_pointAt sub-claim removed (see below); (6) distance2D verified squared macro (common.h:133), cull at 276-277 correct, removed from unverified; (7) S8 window_time origin verified float glfwGetTime (window.c:457-458); (8) hot-path rain live estimate ~4k -> ~1-1.5k typical. Header/coverage/gameplay updated for F10.
- False positives removed/downgraded: S5 degenerate matrix_pointAt/NaN-matrix sub-claim removed — matrix.c:92-94 guards `if(l)`; S5 itself kept for unchecked `p`/weapon-type truncation. No whole finding removed; no severity changes (F1-F9, S1-S8 otherwise re-verified: line numbers, evidence, reachability and severity stand).
- Missed findings added: F10 (rain pass writes depth for transparent texels, lines 594-616).
- Coverage fixes: tiling already contiguous 1-1074 with no gaps/overlaps; only the 260-268 zero-init note and F10 tag on the 542-617 row.
- Remaining unverified: `map_isair` signature (S3), `step` clamp (S1), enclosing main-loop gate for F2, `tesselator_draw` internal GL/depth state (F3/F10), `entitysys_add` OOM behaviour (S2/S6), smoke packet validation (S2), weapon enum range (S5), `map_height_at` failure value (S4). No runtime testing.
