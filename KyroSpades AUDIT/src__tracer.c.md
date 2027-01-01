# Audit: src/tracer.c
- Lines: 205, bytes: 6501. Role: owns the global tracer entity list; spawns tracers from shots (inheriting shooter velocity), advances them for 0.5 s or until a precomputed camera ray hit, renders weapon-specific KV6 models, draws minimap icons, submits optional per-tracer point lights, and plays impact sounds. Overall risk: **medium-high for correctness/feel, low for memory safety** — one high-severity distance-unit bug makes most tracers vanish and play impact sounds far short of their target; no in-file OOB/UAF was found (render/light type indices are guarded), but input validation (zero/NaN direction, dt, lifecycle) is absent.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-19 | License header | GPL notice | OK |
| 20-37 | Includes, `struct entity_system tracers` global | Dependencies; non-static global list | S4, Suggestions |
| 38-43 | `tracer_pvelocity` | `o = o*256/32 + player velocity` (intended \|o\|≈8) | S1; no null/finite check F6 |
| 44-51 | `struct tracer_minimap_info` | Minimap callback context | OK |
| 52-73 | `tracer_minimap_single` | Large-map and small-viewport icon drawing, rotated by heading | F5, S5, S7 |
| 74-85 | `tracer_minimap` | Builds context compound literal, iterates | OK (synchronous iterate, literal lifetime fine) |
| 86-103 | `tracer_add` | Offset spawn, store direction, raycast `camera_hit`, append | F4, F6, S1, S6 |
| 104-129 | `tracer_render_single` | Type-guarded model select, matrix push/pointAt/rotate/upload, pop | OK guards; S7 degenerate direction |
| 130-133 | `tracer_render` | Iterate render | OK; `()` prototype style |
| 134-139 | `struct tracer_light_profile` | Per-weapon light colour/radius/intensity type | OK |
| 140-162 | `tracer_submit_light_single` | Bounds-checked profile, submit point light at origin | OK guard; S3 volume |
| 163-170 | `tracer_submit_lights` | Early-out if setting/unsupported, else iterate | S3, S5 |
| 171-193 | `tracer_update_single` | Expiry/hit test, impact sound, else advance by `direction*32*dt` | **F1, F2, F3**, S2 |
| 194-197 | `tracer_update` | Iterate with `&dt` | S2 (no dt clamp) |
| 198-201 | `tracer_deinit` | `entitysys_destroy` | S4 |
| 202-205 | `tracer_init` | `entitysys_create(..., PLAYERS_MAX)` initial capacity | S4; `()` style |

## Confirmed bugs
### [F1] Travelled distance is squared but compared to linear hit distance — Severity: High; Category: logic/units
- Location: lines 176, 179-181. Evidence: `float len = distance3D(t->x, t->y, t->z, t->r.origin.x, ...);` … `if((t->hit.type != CAMERA_HITTYPE_NONE && len > t->hit.distance) || …)`. Cross-file: `distance3D` (common.h:134-135) is `((x2-x1)*(x2-x1)+…)` with **no sqrt** (other callers compare against `0.1F*0.1F` or wrap in `sqrt(...)`), while `hit.distance` is linear world units (camera.h:70-71; pie_menu.c:91-93 reconstructs `ox + vx*hit.distance`). The comment at 179-180 ("Both sides are distances") is therefore wrong.
- Why wrong / trigger: travelled `s` gives `len=s*s`; removal fires at `s > sqrt(hit.distance)`. Hit at 100 blocks → tracer dies after 10 blocks; hit at 25 → after 5; hit at 0.25 → survives to 0.5 (overshoots). Essentially every shot longer than 1 block is affected.
- Effect: tracer model and its light/minimap icon disappear far short of the wall/player, and `sound_impact` plays mid-air at that wrong point; long-range fire looks like it evaporates. Close shots punch visually through the target.
- Suggested fix: compare like with like, cheapest without sqrt and with sign/NaN guard: `bool reached = t->hit.type != CAMERA_HITTYPE_NONE && isfinite(t->hit.distance) && t->hit.distance >= 0.0F && len > t->hit.distance * t->hit.distance;` (or `sqrtf(distance3D(...)) > t->hit.distance`). Fix the 179-180 comment.

### [F2] Impact sound plays on timeout even if the hit was never reached — Severity: Medium; Category: logic/audio
- Location: lines 181-185. Evidence: `if((… len > t->hit.distance) || window_time() - t->created > 0.5F) { if(t->hit.type != CAMERA_HITTYPE_NONE) sound_create(SOUND_WORLD, &sound_impact, t->r.origin…); return true; }`
- Why wrong / trigger: the sound is gated only on "a hit exists somewhere", not on reaching it. Currently mostly masked by F1, but reachable today when updates stall (pause/hitch: `window_time()` jumps past 0.5 s while the tracer barely moved) or direction magnitude is small; after fixing F1 it becomes the normal path for hits beyond 128 blocks (256 blocks/s × 0.5 s; `camera_hit_range()` camera.c:353-356 can exceed 128 depending on render distance/map height).
- Effect: impact thud at the tracer's mid-flight position with no impact; misleading audio cue for shooter and bystanders.
- Suggested fix: split conditions: `bool reached = …; bool expired = window_time() - t->created > 0.5F; if(reached) sound_create(…impact point…); if(reached || expired) return true;`

### [F3] Check-before-move: tracer overshoots the hit, is drawn/sounded beyond it, never clamped — Severity: Medium; Category: gameplay/tunneling
- Location: lines 176-190. Evidence: hit test uses pre-move position; else-branch unconditionally `t->r.origin.x += t->r.direction.x * 32.0F * dt;` (×3); sound uses `t->r.origin` (line 183), not the hit point.
- Why wrong / trigger: at design speed 256 blocks/s a 60 Hz step is ≈4.27 blocks, so the crossing step lands up to ~4.3 blocks past the wall/player; removal only happens on a later update. A hitch/large `dt` makes the overshoot arbitrarily large.
- Effect: tracer (and its point light, lines 158-160) can appear/glow on the far side of a wall for a frame; impact sound is displaced inside/behind geometry. Frame-rate-dependent penetration depth.
- Suggested fix: integrate then clamp: compute step length, and if the segment crosses `hit.distance`, set origin to `start + normalize(direction)*hit.distance`, play sound there, and remove in the same update. Storing a normalized direction + speed in `struct Tracer` makes this and F1 trivial.

### [F4] Spawn is offset `direction/4` (≈2 blocks) and the hit ray starts there, skipping point-blank geometry — Severity: Medium; Category: logic/collision
- Location: lines 90-100. Evidence: `.x = t.r.origin.x = x + dx / 4.0F` (×3), then `camera_hit(&t.hit, -1, t.x, t.y, t.z, dx / len, …, camera_hit_range());`
- Why wrong / trigger: `tracer_pvelocity` scales direction to intended magnitude 8 (256/32) and update multiplies by 32 for 256 blocks/s (comment line 178), so the offset is ≈2 blocks ahead of the eye. Shooting a wall/teammate 1 block away spawns the tracer inside or beyond them; the raycast from there cannot register that wall/player, and `exclude_player=-1` (callers player.c:1287/weapon.c:405 pass the shooter id for their own ray) means nobody is excluded from the tracer's ray.
- Effect: point-blank shots show tracer/light/minimap beyond the wall, impact sound at a farther surface or none, no impact on the actual close target; if spawn lands inside a block AABB, `hit.distance` semantics are undefined from this file (see S8 note in S5).
- Suggested fix: raycast from the un-offset eye/muzzle with the shooter's id passed into `tracer_add`; apply the visual lead-in only as `min(offset, max(hit.distance - epsilon, 0))` along the ray, or drop the offset and rely on near-plane/model placement.

### [F5] Large minimap branch draws every tracer with no bounds culling — Severity: Low; Category: UI/logic
- Location: lines 57-60 vs 62-69. Evidence: large branch unconditionally `texture_draw_rotated(&texture_tracer, info->minimap_x + t->r.origin.x * info->scalef, info->minimap_y - t->r.origin.z * info->scalef, …)`; small branch first checks `tracer_x/y` within `viewport`.
- Why wrong / trigger: tracer origin outside the map (overshoot F3, spawn offset F4, shots leaving the 512-wide map passed at hud.c:4164) is drawn outside the large-map rectangle, over whatever HUD is beneath, unless `texture_draw_rotated` clips to the map rect (not verified — no evidence in snippets).
- Effect: stray tracer icons outside the map border; also wasted draw calls.
- Suggested fix: cull like the small branch, e.g. `if(t->r.origin.x < 0 || t->r.origin.x > info->viewport || t->r.origin.z < 0 || t->r.origin.z > info->viewport) return false;` after confirming `viewport` is the map extent in the large call.

### [F6] No validation of direction: zero/NaN/Inf direction divides by zero and poisons the tracer — Severity: Low; Category: robustness/NaN
- Location: lines 87-102 (also 39-43). Evidence: `float len = len3D(dx, dy, dz); camera_hit(&t.hit, -1, …, dx / len, dy / len, dz / len, …);` with no `len`/finite check; `tracer_pvelocity` likewise dereferences `o`/`p` unchecked.
- Why wrong / trigger: `tracer_add(type,x,y,z,0,0,0)` → `dx/len` is NaN, raycast gets a NaN direction, stored direction is zero so update never moves it, render calls `matrix_pointAt(…,0,0,0)`, minimap `atan2(0,0)=0` gives an arbitrary heading. NaN/Inf components (e.g. unsanitised network orientation/velocity reaching player.c:1289-1292 — sanitisation not verified) propagate to origin, matrix upload, minimap draw and `lighting_submit_point` (lighting.c:853-855 checks radius/intensity, not position, in the snippet seen).
- Effect: stuck/garbage tracer for 0.5 s, possible NaN light/matrix affecting the frame; Inf direction gives Inf origin and an impact sound at Inf coordinates on removal.
- Suggested fix: at `tracer_add` entry: `if(!isfinite(x+y+z+dx+dy+dz)) return; float len=len3D(dx,dy,dz); if(!(len > 1e-6F) || !isfinite(len)) return;` and range-check `type` there too (see S5).

## Suspected issues / needs runtime test
### [S1] Direction-magnitude contract is implicit and apparently violated by turrets; speed/offset scale with \|direction\| — Severity: Medium (suspected); Category: contract/gameplay
- Location: lines 39-43, 90-92, 187-189. Evidence: design assumes \|direction\|=8 (speed `8*32=256`, offset 2), but smoke_ext_turrets.c:499 calls `tracer_add(1, mx, my, mz, fx * 48.0F, fy * 48.0F, fz * 48.0F)`. If `fx,fy,fz` is a unit forward, turret tracers move at 1536 blocks/s, spawn 12 blocks ahead (through walls), and cross the map within the 0.5 s life. Similarly `tracer_pvelocity` adds `p->physics.velocity` directly to an 8-magnitude vector and update amplifies it ×32: if velocity is in blocks/s, strafing deflects/accelerates the tracer hugely versus the hitscan shot (which used pre-`pvelocity` orientation); if velocity is per-tick, it may be intended. Neither `fx` normalisation nor velocity units were in the snippets consulted.
- Test: log \|direction\| at `tracer_add` for rifle/SMG/shotgun/turret and while strafing/falling; watch turret tracer spawn point vs muzzle. Fix by normalising in `tracer_add` and storing explicit speed per type.

### [S2] `dt` and wall-clock lifetime are unclamped and can disagree — Severity: Medium (suspected); Category: timing
- Location: lines 96, 174, 181, 187-189, 195-196. `dt` is used raw (negative/NaN/huge `dt` moves tracer backwards/NaNs/teleports it; NaN origin then fails every comparison until timeout), while expiry uses `window_time() - created`, so pause/slow-motion/fixed-step catch-up (caller main.c:2997 passes `step`, clamping not verified) can expire tracers that barely moved, or keep them if `window_time()` resets/wraps on map change (`created` in the future → negative age).
- Test: pause 1 s mid-shot, alt-tab hitch, and map reload with live tracers; check for vanished tracers, displaced impact sounds (F2/F3), NaN positions. Fix: clamp `dt` to `[0, 0.1]`-ish and age tracers by accumulated `dt`.

### [S3] Unbounded tracer count; per-tracer lights/sounds with no cap or prioritisation — Severity: Medium (suspected); Category: performance/DoS-ish
- Location: lines 102, 141-170, 183, 204. `PLAYERS_MAX` is only initial capacity — `entitysys_add` grows (entitysystem.c:67) — and nothing here caps live tracers, lights submitted, or impact sounds. Shotgun pellets each submit a radius-10 light (line 152) and each can play `sound_impact`; header (tracer.h:41) says the lighting queue is bounded, so excess presumably drops in submission (entity/swap-remove) order rather than by distance/importance, and tracers are submitted before glowing blocks (main.c:1197-1198).
- Test: many players + shotguns + turrets with tracer lights on; measure frame time, light popping/starvation of other lights, audio voice stealing. Fix: cap live tracers (drop oldest), submit lights nearest-first up to a budget, coalesce pellet impact sounds.

### [S4] Lifecycle not defensive: double-init leaks, use-after-deinit — Severity: Low (suspected); Category: memory/lifecycle
- Location: lines 37, 199-205. `entitysys_create` resets `buffer=NULL,count=0` (entitysystem.c:31-33), so a second `tracer_init()` without deinit leaks the old buffer; after `tracer_deinit()` the system is memset to 0 (entitysystem.c:44-45), so a stray `tracer_add` would enter the grow path with `object_size=0`. Observed callers init once (main.c:1977) and deinit at shutdown (main.c:2353), so this needs a restart/re-init path to matter. `tracers` is also a non-static global.
- Test: grep/init-deinit-init cycle under ASan/LSan. Fix: guard with an `initialized` flag, `static` the global if no extern user exists.

### [S5] Inconsistent handling of invalid type and minimap parameters; hardcoded small-map layout — Severity: Low (suspected); Category: robustness/UI
- Location: lines 53-69, 111-112, 155-156, 167. Render and lights reject `type` outside 0-2, but `tracer_add` stores any type and minimap/update/impact-sound still act on it (invisible-in-3D tracer on minimap). Small minimap: `viewport==0` passes the inclusive guard only at the exact corner, then `128.0F/viewport` is Inf and `0*Inf` gives NaN draw coordinates; `scalef<=0`/NaN likewise unguarded (callers hud.c:4164/4316 not verified). Layout constants `143`, `585`, `128` and unscaled `settings.window_width` vs scaled Y are magic-coupled to hud.c. `tracer_submit_lights` checks `settings.tracer_lights` but not a master dynamic-lights flag (config help says "requires Dynamic lights"); whether `lighting_supported()` covers that was not verified.
- Test: call with viewport 0, resize window/aspect, toggle dynamic lights off with tracer lights on. Fix: validate in `tracer_add`/`tracer_minimap`, share layout constants with hud.c.

### [S6] Self-referential designated initializer for spawn position — Severity: Low (suspected); Category: portability
- Location: lines 88-97. Evidence: `.x = t.r.origin.x = x + dx / 4.0F` writes into `t` during its own initialization, while `r.origin` is not itself a designated subobject (only `r.direction.*` is), so it relies on implicit zero-initialisation not clobbering the assigned origin and on initializer evaluation order. Works with the current toolchain evidently, but is fragile across compilers/optimisation levels.
- Test: build with clang/MSVC and `-O2`, print `t.r.origin` after `tracer_add`. Fix: initialise plainly, then assign `t.x = t.r.origin.x = …;` after the declaration.

### [S7] Degenerate heading, no render culling/fade — Severity: Low (suspected); Category: feel/performance
- Location: lines 58, 66, 114-126. Vertical shots (`dx=dz=0`) get minimap angle `-HALFPI` regardless of true heading; `matrix_pointAt` behaviour for direction parallel to its up axis was not verified. Render does a matrix push/pointAt/rotate/upload + `kv6_render` per tracer with no frustum/distance cull and no age fade, so tracers pop in at spawn offset and pop out at expiry/F1 removal; four separate entity passes per frame (update/render/minimap/lights) re-walk the list.
- Test: shoot straight up/down, watch minimap icon and model orientation; profile with S3 load. Fix: keep last valid heading / skip icon when horizontal component is ~0; add cheap distance cull and end-of-life fade if the model supports it.

## Gameplay / physics / feel risks
- Dominated by F1: tracer travel distance is effectively `sqrt(hit distance)`, so perceived bullet speed/range and impact audio are wrong at all but ~1-block range; fixing F1 will suddenly expose F2 (timeout impacts beyond 128 blocks) and make F3 overshoot the limiting visual error — fix all three together.
- F4 makes point-blank combat read incorrectly (tracer through the wall/teammate you just shot), and S1 may make turret tracers spawn 12 blocks from the muzzle and move 6× too fast, undermining dodge/readability.
- Movement-dependent tracer speed/deflection (S1) and frame-step-dependent penetration (F3) mean the visual projectile does not match the hitscan result, especially while strafing or at low FPS.
- No gravity/drop on tracers (straight line, lines 187-189) — consistent with hitscan, noted only as design.

## Suggestions (not bugs)
1. Store normalized direction + explicit speed (and accumulated age) in `struct Tracer`; removes F1/F3/S1/S2 classes of error and the repeated `len3D`/`distance3D` work. Effort: small, touches tracer.h.
2. Hoist `window_time()` out of `tracer_update_single` (pass `now` with `dt` in a context struct, as particle.c does); avoids a clock call per tracer per tick. Low risk.
3. Avoid the duplicate raycast: callers already run `camera_hit` for the shot (player.c:1287, weapon.c:405); pass hit/exclude-id into `tracer_add` instead of re-raycasting per pellet (lines 99-100), adjusting for the F4 spawn fix. Saves the most expensive per-shot work here.
4. Share one weapon-profile table between render (hardcoded `>2`, line 111, and compound-literal model array lines 120-124, rebuilt per tracer) and lights (`sizeof` check, line 155) so adding a weapon cannot desync them.
5. Named constants for 256 speed / 0.5 s life / spawn lead / minimap layout instead of literals `32.0F`, `0.5F`, `143`, `585`, `128`; use `(void)` in `tracer_render`/`tracer_init` definitions to match tracer.h; drop unused `<stdlib.h>`/`<string.h>` if headers don't require them.
6. Use `sqrtf`/`atan2f` (lines 58, 66, 99 via `len3D` macro using double `sqrt`) to avoid double promotion in hot paths; negligible alone, free with Suggestion 1.

## Cross-file checks
- tracer.h:28-44 — `struct Tracer` fields (`hit,x,y,z,r,type,created`), prototypes, "bounded per-frame lighting queue" comment. Why: struct layout/API contracts.
- common.h:134-140,155 — `distance3D` is squared distance, `len3D` uses `sqrt`, `HALFPI`. Why: F1 units.
- camera.h:56-72; camera.c:353-356,381-384,409-414,453-455 — hit types, `camera_hit_range()` formula, `hit.distance` assignment. Why: linear-distance semantics, F2 range.
- player.c:1287-1292; weapon.c:493-496 — callers raycast with shooter excluded, then `tracer_pvelocity` + `tracer_add(weapon, eye…)`. Why: F4, duplicate raycast, S1.
- smoke_ext_turrets.c:499 — `tracer_add(1,…,fx*48,fy*48,fz*48)`. Why: S1 magnitude contract.
- hud.c:4164,4316 — large call passes viewport 512; small call passes `view_x,view_z,viewport`. Why: F5/S5.
- main.c:508,1197-1199,1977,2353,2997 — render/submit-lights/init/deinit/update call sites. Why: lifecycle and ordering.
- entitysystem.c:28-33,42-53,64-69; entitysystem.h:40-52 — create/destroy/iterate (callback `true` removes)/grow-on-add. Why: S3/S4, removal semantics.
- lighting.c:851-855; lighting.h:70-75 — submit checks radius/intensity finite/positive. Why: F6/S3.
- config.c:701,1585-1590 — `tracer_lights` is 0/1, help text "requires Dynamic lights". Why: S5.

## Coverage statement
Read every line of src/tracer.c (1-205 of 205) from numbered output. Cross-file evidence is limited to the snippets listed above; whole other files were not read. Not verified: `fx/fy/fz` normalisation in turrets, `physics.velocity` units, whether incoming orientation `o` is unit length, `texture_draw_rotated` clipping, `matrix_pointAt` degenerate-axis behaviour, `lighting_supported()`/dynamic-lights gating and queue drop policy, `sound_create` distance/voice culling, `window_time()` epoch/wrap/pause behaviour, `step` clamping in main.c, hud.c minimap layout derivation, and the tail of `entitysys_add` realloc-failure handling. Findings depending on those are labelled suspected with tests.
