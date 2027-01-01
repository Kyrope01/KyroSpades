# Audit: src/grenade.c
- Lines/bytes: 439 lines, 14847 bytes.
- Role: Client-side grenade entity system for KyroSpades and its TowerDefense variants (stock grenade, acid spit, boss head, RPG rocket): spawn/bookkeeping, voxel collision and bounce physics in a swizzled coordinate frame, swept rocket-vs-boss-ball hit test, kv6 rendering with partial-tick interpolation and tumble/rocket orientation, and fuse/impact burst effects (sound, camera shake, flash light, client-estimated damage numbers/blood). Server remains authoritative for damage; this file is presentation plus local flight simulation.
- Overall risk verdict: **Medium.** No unconditional crash found in normal play, but coordinate wrapping is half-implemented (collision wraps, position does not), packet-supplied huge/NaN float values can reach undefined float-to-int conversions with no finite check in the spawn path read, and collision is endpoint-only with whole-position rollback, giving tunneling and sticky bounces. Acid bounce sound contradicts its quiet-landing intent; lazy-load degradation is suspected only (S8).

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-19 | License header | GPL notice | OK |
| 20-40 | Includes | math + 17 project headers | OK |
| 41-58 | Globals/statics | `grenades` entity system; lazy acid/head/rocket kv6 models and acid sound with tried-flags | S7, S8 |
| 59-75 | `grenade_face` | One-time model load; picks head > rocket > acid model, else stock `model_grenade` | F6, S8 |
| 76-90 | `grenade_deinit/init/add` | Destroy/create entity system (cap. hint 32); stamp `created`, seed `prev_pos`, add copy | F8, S6, S7, S8 |
| 91-114 | `grenade_clipworld` | Wraps x/y once, height rules, `!map_isair(...)` solid test in swizzled frame | F1, F2 |
| 115-148 | `grenade_rocket_ball_met` | Swept segment-vs-sphere (r=2.8) test against boss balls | S2, S7; math verified |
| 149-187 | `grenade_rocket_move` | Swizzle, light gravity, straight step, boss-then-map hit, rollback on hit, unswizzle | F3 |
| 188-250 | `grenade_move` | Rocket dispatch; swizzle, gravity (accel 32 blk/s²), endpoint collision, one-axis bounce flip, 0.36 damping, rollback | F2, F3, F4, F12 |
| 251-254 | `grenade_inwater` | `pos.y < 1.0F` | OK |
| 255-325 | `grenade_render_single` | Interpolated position, model offset, tumble or rocket nose orientation, light + kv6 draw, matrix push/pop balanced | F5, S5, S6 |
| 326-329 | `grenade_render` | Iterate entities for draw | OK |
| 330-435 | `grenade_update_single` | Snapshot `prev_pos`; fuse/rocket-impact burst; bounce sound; acid quiet burst; explosion sound/shake/flash/light; local-owner damage numbers + blood; return true = remove | F6, F8, F9, F10, F11, S4, S9 |
| 436-439 | `grenade_update` | Iterate entities with `&dt` | OK |

## Confirmed bugs
### [F1] Position is never wrapped, only the collision lookup is — Severity: Medium; Category: logic/coordinate
- Location: 92-100, 168-170, 205-207, 261-269, 349-353, 370-389, 395-406.
- Evidence: `grenade_clipworld` wraps its integer arguments (`x += map_size_x;` etc.), but no code in the file ever normalises `g->pos.x`/`g->pos.z`; render translates by raw interpolated `rx,rz`, and explosion sound/shake/light/damage all use raw `g->pos`.
- Why wrong: The wrap in `clipworld` shows collision treats the world as toroidal horizontally, so flight continues correctly after crossing a border while the entity's stored position drifts outside the map; no compensating wrap was found in this file (whether terrain rendering repeats to match was not verified).
- Trigger: Any grenade/rocket thrown across the x or z map edge.
- In-game/runtime effect: Grenade may render outside the terrain copy the player sees (with `kv6_calclight` sampled off-map), explosion effects are placed off-map relative to wrapped players, camera-shake distance is wrong, and damage-number distance to (wrapped) players is huge so feedback silently disappears. Repeated border crossings accumulate offset.
- Suggested fix: After each move (and in `grenade_add`), wrap `pos.x` into `[0,map_size_x)` and `pos.z` into `[0,map_size_z)` with `fmodf`-style handling, and snap `prev_pos` to the wrapped value on a wrap tick so interpolation does not streak across the map.

### [F2] Undefined float-to-int conversion and single-step wrap on extreme/NaN coordinates — Severity: Medium; Category: crash/UB, untrusted input
- Location: 92-113, 174-176, 217-219; no validation in `grenade_add` (85-90).
- Evidence: `int lpx = floor(g->pos.x);` and `(int)floorf(g->pos.x)`; wrap is a single `if(x < 0) x += map_size_x;` / `if(x >= map_size_x) x -= map_size_x;`, then `return !map_isair((int)x, (map_size_y - 1) - sz, (int)y);`
- Why wrong: Converting NaN/Inf or a float outside `int` range to `int` is undefined behaviour in C. Even for in-range ints, one wrap step only corrects `[-map_size, 2*map_size)`; e.g. x=-600 with size 512 stays -88, x=1200 stays 688, and that still-out-of-range coordinate is passed to `map_isair`. Signed overflow is also possible in `x += map_size_x` near `INT_MAX`. Dead code at 111-112 (`else if(sz < 0)` after the `z < 0` return) shows the bounds logic was not re-checked.
- Trigger: A spawn packet/caller supplying huge, NaN, or Inf position/velocity (the sole caller, `network.c:1281-1326`, copies packet position/velocity/fuse with no finite/range check in the context read); packet values are the realistic trigger, since `dt` is fixed at `PHYSICS_STEP_TIME` (1/60, `main.c:2961,2973`) and rocket range/speed bound accumulation well below `int` range.
- In-game/runtime effect: UB (in practice `INT_MIN` on x86), then a wild coordinate into `map_isair` — crash or heap OOB read if `map_isair_locked` does not bounds-check (its body was not read; `map.c:843-845` only shows delegation).
- Suggested fix: Sanitise in `grenade_add`: reject/clamp non-finite `pos`/`velocity`/`fuse_length`; in `clipworld` use true modulo (`((x % n) + n) % n`, guarding `n <= 0`) instead of one conditional step.

### [F3] Endpoint-only collision: tunneling and corner cutting — Severity: Low; Category: physics
- Location: 171-179 (rocket), 217-240 (grenade).
- Evidence: Only the destination cell is tested: `else if(grenade_clipworld((int)floorf(g->pos.x), ...))` and `if(grenade_clipworld(lpx, lpy, lpz))`. The boss-ball test (120-148) is properly swept; the map test is not.
- Why wrong: A step longer than one cell, or a diagonal step crossing a corner cell, never samples the cells passed through. Step length is `|velocity| * dt * 32`; the rocket comment assumes "a block a tick", which nothing enforces.
- Trigger: Fast throw/rocket, thin (1-block) wall or floor, a diagonal rocket step (exactly 1 block/tick: speed 60 at fixed dt 1/60) clipping a corner cell, or a grenade falling far enough to reach ~1 block/tick; frame hitch is not a trigger in the current caller, which passes fixed `PHYSICS_STEP_TIME`.
- In-game/runtime effect: Grenades/rockets pass through walls/floors and burst on the far side, or clip through diagonal corners; desync from the server's booking, which the comments say reads the first solid cell entered.
- Suggested fix: Substep the move so each substep is < ~0.5 block (or DDA-voxel-traverse the segment), for both rocket and grenade paths.

### [F4] Bounce rolls back the whole position and flips at most one axis — Severity: Medium; Category: physics/feel
- Location: 227-239.
- Evidence: `if(...) g->velocity.z *= -1; else if(...) g->velocity.x *= -1; else if(...) g->velocity.y *= -1; g->pos = fpos;` then all axes `*= 0.36F`.
- Why wrong: (a) Tangential displacement that tick is discarded too, so sliding/rolling along a floor or wall is impossible; every contact tick cancels tangential travel and multiplies tangential velocity by 0.36. (b) Edge/corner hits changing two cell axes flip only the first matching axis; the other component still points into the wall, causing repeated contact ticks. (c) Diagonal hits where no branch matches flip nothing — velocity is merely damped toward the wall until slow, so the grenade sticks to faces/corners. (d) Resting contact is a point test: the grenade stops wherever it last was in the air cell above the floor, so it can hover up to ~1 block (compounded by the model offset and the line-265 TODO).
- Trigger: Any shallow-angle floor landing, wall slide, or corner impact — i.e. most bounces.
- In-game/runtime effect: Sticky, dead bounces; grenades glue to walls/corners, jitter under repeated gravity-into-floor contacts, and hover/sink visually at rest.
- Suggested fix: Resolve per-axis (move/test x, y, z separately or compute penetration axis from entry face), keep tangential motion, apply friction only tangentially, and rest the point on the cell boundary.

### [F5] Tumble orientation snaps to identity at low speed and is keyed to absolute time — Severity: Low; Category: rendering/feel
- Location: 274-294.
- Evidence: Rotation is applied only `if(fabs(g->velocity.x) > 0.05F || ...)`; angle is `-window_time() * 720.0F`.
- Why wrong: Below the threshold no rotation is applied at all, so the model snaps from its current tumble angle to upright in one frame. Using absolute `window_time()` phase-locks every grenade's tumble together, and the float angle grows unbounded (at 1 h it is ~2.6M degrees; float spacing there is ~0.25°, worsening with session length), so rotation quantises/jitters late in long sessions. The zero-axis guard at 288-292 is correct and well explained.
- Trigger: Grenade slowing to rest; any two grenades in flight; multi-hour session.
- In-game/runtime effect: Visible orientation pop on settling; synchronised tumbling; eventual rotational jitter.
- Suggested fix: Store a per-grenade tumble angle advanced by `dt` only while moving, and keep applying the last angle at rest.

### [F6] Variant flags are neither exclusive nor handled consistently — Severity: Low; Category: logic
- Location: 68-74, 190-191, 340-354, 361-368.
- Evidence: Model priority is head > rocket > acid; movement priority is rocket first; burst priority is acid first. Bounce sound at 352-353 plays for acid/head too.
- Why wrong: In the sole caller (`network.c:1297-1315`) acid/head are else-if and rocket requires `!grenade.acid`, so acid cannot combine; but head+rocket can if a boss-head packet has `fuse_length < 0`, and then it renders as head while flying/bursting as rocket. Separately, an acid spit that bounces before its fuse plays the stock steel grenade-bounce sound, contradicting the stated "lands quiet… sound of steel would imply powder" intent at 356-360.
- Trigger: Boss-head packet with negative fuse (head+rocket); acid hitting a wall/floor before fuse expiry (it bounces like a grenade rather than splashing on impact).
- In-game/runtime effect: Wrong model/flight/burst pairing; acid audibly clanks.
- Suggested fix: Normalise flags in `grenade_add` to a single enum/priority used by all three sites; skip bounce sound for acid (or splash on first impact).

### [F8] Non-finite or extreme fuse makes an immortal grenade — Severity: Low; Category: edge case
- Location: 85-90, 339, 410-415.
- Evidence: `bool burst = window_time() - g->created > g->fuse_length;` with no validation of `fuse_length` in `grenade_add`; `int dmg = (dist_sqr < 0.01F) ? 100 : (int)fminf(ceilf(4096.0F / dist_sqr), 100.0F);`
- Why wrong: `fuse_length = NaN` makes the comparison always false and `+Inf`/huge fuses effectively never expire — the entity bounces forever and is never removed; repeated spawns accumulate entities without bound (no cap in `grenade_add`). A zero fuse bursts on the first update before moving; negative fuse is the caller's rocket signal except for acid, which bursts on first update. The damage cast is not a NaN-UB example: NaN coordinates pass the cube test, but `fminf(ceilf(NaN), 100.0F)` returns 100, so the cast is defined (it would report max damage for a NaN-position burst, already covered by F2's sanitisation gap). `dmg <= 0` at 414 is otherwise dead code inside the 16-block cube (minimum ~6 at the corner).
- Trigger: Malformed packet fuse (NaN also fails the caller's `fuse_length < 0` rocket test, so it stays a grenade).
- In-game/runtime effect: Permanent bouncing grenades and entity/CPU growth (mitigated only by the fact a hostile server could spam spawns anyway).
- Suggested fix: In `grenade_add`, require `isfinite` on fuse/pos/velocity and clamp fuse to a sane range; guard `isfinite(dist_sqr)` before the damage cast.

### [F9] Rocket smoke trail is emitted per update call, not per distance/time — Severity: Low; Category: feel/performance
- Location: 348-350.
- Evidence: `particle_create_wisp(0xFFFFFF, g->pos.x, g->pos.y, g->pos.z, 0.5F, 3);` unconditionally once per non-burst tick, at the endpoint only.
- Why wrong: Trail is emitted once per fixed 60 Hz tick rather than by distance travelled, and the normal rocket already moves 1 block/tick, leaving gaps between successive endpoint puffs instead of a continuous trail; tick-rate dependence would only appear if `PHYSICS_STEP_TIME` changed.
- Trigger: Every normal rocket flight; many simultaneous rockets (unbounded particle spawn).
- In-game/runtime effect: Dotted/sparse or over-dense trail; particle-system load spikes.
- Suggested fix: Emit along the segment `prev_pos -> pos` spaced by distance, with a per-rocket budget.

### [F10] Fuse expiry is evaluated before movement, so bursts use last tick's position — Severity: Low; Category: logic/feel
- Location: 339-354.
- Evidence: `bool burst = window_time() - g->created > g->fuse_length;` then movement only `if(!burst)` (rocket) / `else if(!burst && grenade_move(...))`.
- Why wrong: On the expiry tick the grenade does not move, so the explosion (and rocket range-end burst) is placed up to one step behind where the fuse actually ran out; whether `created` being stamped at local receipt (line 86) extends the apparent fuse depends on whether the server's fuse already accounts for latency (not verified). Rocket impact rollback to the pre-step position (172/177) is intentional per the 150-155 comment, though still up to a full step from the surface.
- Trigger: Every fuse burst; fast grenades/rockets most noticeably.
- In-game/runtime effect: Explosions visibly/audibly offset from the model and from the server's burst point; damage-number distances computed from the stale point.
- Suggested fix: Move first, then test expiry (or interpolate the burst point by the fractional overshoot), and place impact bursts at the contact point.

### [F11] Zero/near-zero-velocity rocket hangs for its full range fuse — Severity: Low; Category: stuck state
- Location: 340-350 (rocket update), 295-309 (zero-velocity orientation fallback); trigger set in caller `network.c:1311-1323`.
- Evidence: Caller sets `rocket=1` and `fuse_length = GRENADE_ROCKET_RANGE / GRENADE_ROCKET_SPEED` (300/60 = 5 s) whenever packet fuse is negative and not acid, but only normalises velocity `if(vlen > 0.0001F)`; a near-zero direction is left as-is. This file has no minimum-speed/stall check, and rocket gravity (`GRENADE_ROCKET_GRAVITY` 0.138) barely moves it.
- Why wrong: A directionless rocket neither flies nor bursts on impact; it hovers at spawn emitting a wisp every tick until the 5 s range fuse expires. Render already anticipates zero velocity (default +x facing), so the state is reachable by design of the guards.
- Trigger: Malformed/buggy packet with fuse<0 and velocity magnitude <=0.0001 (or a server launch bug).
- In-game/runtime effect: Stationary rocket model + smoke for 5 s, then an explosion at the launch point with full shake/light/damage feedback.
- Suggested fix: Reject/clamp in `grenade_add` (rocket with speed below a floor bursts immediately or is dropped), or fix the caller to not set rocket when `vlen` is degenerate.

### [F12] Grenade embedded in solid is never ejected — Severity: Low; Category: physics/stuck state
- Location: 221-239.
- Evidence: On contact the position is rolled back to `g->pos = fpos;` unconditionally, with no check whether `fpos` itself is inside a solid cell and no push-out search; velocity is flipped (maybe) and damped by 0.36 each such tick.
- Why wrong: If the previous position is already solid (spawn inside terrain, or a block placed/edited onto a resting grenade), every tick re-collides and returns to the same embedded point; gravity cannot free it and only a one-step exit to an air cell (tunneling, F3) or fuse expiry ends the state. Rocket path differs: it bursts on first solid step (174-178).
- Trigger: Packet spawn position inside a block; map edit onto a live grenade.
- In-game/runtime effect: Grenade stuck/jittering inside terrain (possible repeated bounce sound while speed >0.1) until it explodes inside the block.
- Suggested fix: If `fpos` cell is solid, skip collision for that tick (let it fall out) or search neighbouring air cells and eject to the nearest one.

## Suspected issues / needs runtime test
### [S2] Boss-ball pointer dereferenced without NULL check — Severity: Low (suspected)
- Location: 122-130. Evidence: `const struct smoke_boss* b = smoke_ext_boss_get(k); const float ox = b->x - from->x, ...`
- Why suspected: `smoke_ext_boss_get` returns NULL when the index is not found (`smoke_ext.c:493-500`). With `count` taken immediately before the loop this is safe single-threaded, but if the boss list is mutated concurrently (network thread) or between count and get, `b` is NULL and dereferenced. Other callers share the pattern (`smoke_ext_boss.c:412,537`).
- How to test: Confirm threading model for `smoke_ext` state; stress rocket fire during boss-list updates under ASan/TSan.

### [S4] Damage numbers/blood ignore occlusion and use eye point — Severity: Low (suspected)
- Location: 396-427.
- Evidence: Only a 16-block cube test (`fabsf(dx) >= 16.0F || ...`) and `4096/dist_sqr` falloff from `players[i].physics.eye`; no line-of-sight/raycast.
- Why suspected: Players behind thick walls within the cube get damage numbers and full-strength blood spatter (`* 6.0F` regardless of damage) even if the server applied no damage — misleading feedback, contradicting the "estimate" comment's intent. Cube (not sphere) also reports ~6 damage at 27 blocks diagonal while reporting nothing at exactly 16 on-axis.
- How to test: Throw own grenade on the far side of a wall from an enemy within 16 blocks; compare numbers vs actual HP change.

### [S5] Rocket orientation singularities — Severity: Low (suspected)
- Location: 295-316.
- Evidence: Normalised velocity (or default `(1,0,0)` if near zero) passed to `matrix_pointAt`, then fixed 90°+180° Y rotations.
- Why suspected: A near-vertical rocket shot makes the direction near-parallel to the usual up axis; whether `matrix_pointAt` (`matrix.c:92`, body not read) degenerates to NaN/flipped basis there is unverified. Zero-velocity rockets snap to facing +x. The 90+180 could be one 270° rotation (cosmetic).
- How to test: Fire rockets straight up/down and at near-zero speed; inspect model orientation for flips/disappearance.

### [S6] Unclamped interpolation alpha, unvalidated team/model state in render — Severity: Low (suspected)
- Location: 260-269, 320-322.
- Evidence: `alpha = settings.render_interpolation ? physics_tick_alpha : 1.0F;` used unclamped; `kv6_render(face, g->team)` with `team` an unvalidated `unsigned char`; `face->zpiv/zsiz/scale` used without checking the model loaded.
- Why suspected: `physics_tick_alpha` is documented 0..1 (`player.h:224`) and set in `main.c:3053-3058`, but if it ever leaves that range (pause, hitch) grenades extrapolate/oscillate between `prev_pos` and `pos`. A bogus `team` byte may index a palette OOB inside `kv6_render`; an unloaded `model_grenade` (scale 0) would render at the raw point or not at all.
- How to test: Pause/step physics with interpolation on; spawn grenade with team=255 under ASan.

### [S7] Hot-path costs: locking map queries, O(n²) boss lookup, no entity cap — Severity: Low (suspected)
- Location: 113, 122-146, 85-90, 221-235.
- Evidence: Up to 3 `grenade_clipworld`/`map_isair` calls per grenade per tick (`map.c:839-845` confirms `map_isair` synchronizes via `map_isair_locked`, with a `_nolock` sibling for bulk readers); `smoke_ext_boss_count()` scans the boss array and each `smoke_ext_boss_get(k)` rescans from the start (`smoke_ext.c:486-500`), so the rocket test is O(bosses²) per rocket per tick; `grenade_add` has no cap.
- Why suspected: Boss count is probably small and grenade counts modest, so impact may be negligible; but grenade spam (see F8) multiplies all three.
- How to test: Profile with many grenades/rockets and several bosses; check whether `map_isair` takes a mutex per call.

### [S8] Lazy asset loads are one-shot, ignore failure, and are never released or reset — Severity: Low (suspected); Category: resource/state
- Location: 49-57, 60-67, 77-83, 362-366.
- Evidence: `grenade_models_tried = true;` is set before three `kv6_reload(...)` calls whose return values are ignored (other callers check `!= 0`, e.g. `model.c:84`, `skins.c:130`); same pattern for `sound_load` at 364. `grenade_deinit` only calls `entitysys_destroy(&grenades);`.
- Why suspected: The permanent fallback is the documented intent for a folder that does not ship the asset (lines 43-55), so this is only a bug if assets/mode change within one process, which was not verified. If the first render/burst happens before the mode's asset tree is available, the fallback (stock model / silence) is permanent for the session, including across map/mode changes. Models and the acid sound buffer are never freed and the tried-flags never reset on deinit/init, so a re-init in a different mode keeps stale assets.
- How to test / trigger: Mode/folder assets appearing after first use; disconnect/reconnect or mode switch reusing the process.
- In-game/runtime effect: Spit/head/rocket permanently render as stock grenades or stay silent; small leak/stale-asset retention at shutdown/re-init. (Fallback itself is safe: `model.h:102-104` says `kv6_reload` preserves the old model on failure, and the statics are zero-initialised, so `voxels` stays NULL and line 68-74 falls through.)
- Suggested fix: Load at init/mode-change (not first render, which also causes a file-IO hitch mid-frame), check return codes, and free + reset flags in `grenade_deinit`.

### [S9] Rocket burst reuses grenade damage estimate — Severity: Low (suspected)
- Location: 355-429 (burst path shared by rocket/head/stock; only acid returns early at 361-368).
- Evidence: Damage feedback uses the classic grenade falloff `min(4096/dist_sqr,100)` in a 16-block cube regardless of `g->rocket`; no rocket-specific damage/radius constants appear in this file.
- Why suspected: If server RPG damage/radius differs from a grenade's (values not read), local-owner damage numbers/blood for rocket hits systematically misreport, in the same way S4's through-wall estimate does.
- How to test: Compare displayed numbers vs actual HP loss for own rocket hits at several distances; check server rocket damage constants.

## Gameplay / physics / feel risks
- Border throws vanish/misplace effects (F1) and fast projectiles tunnel (F3): the two most player-visible defects.
- Sticky, energy-killing bounces and corner glue (F4/F12), resting hover, zero-velocity rocket hang (F11), tumble snap on settle (F5), burst position lag (F10), dotted rocket trail (F9).
- Acid clanking on bounce and possibly bouncing instead of splashing (F6); misleading through-wall damage feedback (S4).
- Verified correct: the swept segment-sphere math in `grenade_rocket_ball_met` (projection, miss distance, entry parameter `(proj - sqrtf(disc*len2))/len2`) including start-inside and behind-segment cases; the zero-tumble-axis guard (288-292); matrix push/pop balance in render; camera-shake magnitude clamped to 0.7.

## Suggestions (not bugs)
1. Sanitise once in `grenade_add` (finite pos/velocity/fuse, clamp fuse, normalise variant flags, wrap position): kills F2/F6/F8 triggers at one choke point. Low risk.
2. Extract the duplicated swizzle/unswizzle (156-187 vs 189-250) into helpers taking pos/velocity, with the height constant named (e.g. `MAP_HEIGHT-1`): removes a whole class of axis/sign slips. Low risk, mechanical.
3. Use `floorf`/`fabsf` consistently (217-219, 224 use double `floor`/`fabs`): minor hot-path and consistency win.
4. Cache `players[g->owner_id].team` outside the damage loop (400) and skip disconnected owners: clarity + tiny perf.
5. Add a bounce-sound cooldown per grenade: rolling contacts can retrigger `sound_create` while tangential speed exceeds 0.1 (224-225, 351-354); resting retrigger is unlikely since 0.36 damping beats per-tick gravity.
6. Load variant models/sound during init or mode load instead of first render/burst: removes mid-frame file-IO hitch (see S8).
7. Declare definitions with `(void)` to match `grenade.h:51-55` (`grenade_init()` line 81, `grenade_render()` line 327 currently use unspecified-parameter lists, deprecated pre-C23 style).
8. Make `grenade_render_single`/`grenade_update_single` static if no external caller needs them (no external caller found; not declared in `grenade.h`), and NULL-check `obj`/`user` defensively at 257/332-333.
9. Combine the rocket's 90°+180° Y rotations into one 270° rotation (310, 316) with the explanatory comment kept.

## Cross-file checks
- `grenade.h:35` `GRENADE_ROCKET_GRAVITY 0.138F`; `grenade.h:38-49` `struct Grenade` field types (uchar team/owner/flags, float fuse/created); `grenade.h:51-55` prototypes — to judge F6/F8/S1 and suggestion 7.
- `smoke_ext.c:486-500` `smoke_ext_boss_count/get` (get can return NULL; both rescan) and `smoke_ext.h:169-184` `struct smoke_boss` wire-coordinate fields — S2/S7 and the ball-met coordinate frame.
- `map.c:50-52` map sizes initialise to 512/64/512 with no other assignment found (former S3 removed); `map.c:839-845` `map_isair` synchronizes via `map_isair_locked` (locked body not read) — F2 impact remains conditional on its bounds behaviour, S7 locking is confirmed.
- `entitysystem.h:47-52` / `entitysystem.c:28,42,48,64` declarations/locations only (bodies not read) — create/add/destroy/iterate contract and return-true-removes semantics assumed, not verified.
- Call sites only: `main.c:1982` `grenade_init()`, `main.c:2354` `grenade_deinit()`, `main.c:2973` `grenade_update(PHYSICS_STEP_TIME)`, `network.c:1326` `grenade_add(&grenade)` — step is fixed 1/60 (`main.c:2961`); `network.c:1281-1326` copies packet pos/velocity/fuse and sets variant flags (acid/head else-if, rocket only if fuse<0 and not acid, rocket fuse reset to range/speed) with no finite check in the context read.
- `player.h:32-34` `PLAYERS_MAX` is 256, so uchar `owner_id` is always in bounds for `players[g->owner_id]` (former S1 removed). `player.h:224`, `main.c:101,3053-3058` `physics_tick_alpha` 0..1 contract — S6.
- `model.h:102-104` `kv6_reload` preserves old model on failure; `model.c:84`, `skins.c:130` show checked return values — F7. `sound.h:134,140` `sound_create/load` declarations only; empty-buffer-silence claim in the line 53-55 comment not verified.
- Arithmetic checks: single-step wrap examples (F2), shake max `min(9/2,1)*0.7 = 0.7`, damage at cube corner `4096/(3*15.9²) ≈ 5.4 → ceil 6` (S4); `fminf(NaN,100)=100` (F8 correction).

## Coverage statement
Read lines 1-439 in full (entire file, 14847 bytes) with line numbers; block table tiles 1 to EOF contiguously. Cross-file consultation was limited to the grep snippets listed above; bodies of `map_isair_locked`, `entitysys_*`, `kv6_reload/render`, `sound_create/load`, `matrix_pointAt`, `window_time`, the server-side fuse/damage values were NOT read, so findings depending on them (F2 downstream crash, S2, S5, S6, S7, S8, S9) are labelled conditional/suspected accordingly. No runtime testing was performed.

## Verification pass 1
- Source lines re-read: 439; findings checked: 17 (F1-F10, S1-S7); corrections: (1) verdict/F1 toroidal-render certainty softened; (2) F2 severity High->Medium and trigger corrected (fixed dt, bounded rocket accumulation, packet values are the trigger); (3) F3 severity Medium->Low and hitch/dt trigger removed (fixed 1/60 step, rocket 1 block/tick, falling-grenade corner case kept); (4) F6 combined-flag reachability corrected (acid cannot combine in sole caller; head+rocket can); (5) F7 downgraded/moved to S8; (6) F8 NaN-damage-UB sub-claim removed (`fminf(NaN,100)=100`), severity Medium->Low, negative-fuse nuance corrected; (7) F9 tick-rate claim corrected to fixed-tick spacing; (8) F10 latency claim made conditional and rocket rollback noted as intentional; (9) S1 removed; (10) S3 removed; (11) S7 locking evidence upgraded to confirmed (`map.c:839-845`); (12) suggestions 5/6/8 corrected; (13) cross-file/coverage/gameplay references updated; (14) F11 added; (15) F12 added; (16) S9 added.
- False positives removed/downgraded: S1 removed (`PLAYERS_MAX`=256, uchar owner always in bounds), S3 removed (`map_size_y`=64 at `map.c:51`, no other assignment found, hardcoded 63 matches), F7 downgraded to S8 (permanent fallback is documented intent; mode-change-in-process unverified); plus F8's NaN-cast sub-claim removed.
- Missed findings added: F11 (zero-velocity rocket hangs 5 s), F12 (embedded-in-solid grenade never ejected), S9 (rocket burst reuses grenade damage estimate).
- Coverage fixes: none to ranges — table already tiled 1-439 contiguously with matching blocks; only finding-ID references in rows updated (S1/S3 out, S8/F11/F12/S9 in).
- Remaining unverified: `map_isair_locked` bounds behaviour, `entitysys_*` iterate/remove/destroy contracts, `matrix_pointAt` up-axis degeneracy, `kv6_render` team palette indexing, empty acid-sound buffer silence, boss-list threading (S2), server fuse-latency accounting and rocket damage values, terrain-repeat rendering at map borders (F1 visual extent).
