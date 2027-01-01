# Audit: src/cameracontroller.c

- Lines/bytes: 1009 lines, 39627 bytes.
- Role: All camera modes for the client — FPS (input polling, crouch transition, tool auto-fallback, orientation smoothing/raw/free aim, view bob/shake/land-dip/gun-lag feel state), death cam physics, killer-spectate, free-fly spectator with rotation inertia and roll, third/first-person bodyview spectating, and team-selection overview. It writes the shared `camera_x/y/z`, `camera_vx/vy/vz`, `matrix_view`, and local player's input/orientation. No allocation, no file/network parsing, no direct GL calls in this file.
- Overall risk verdict: **Medium.** No memory-unsafe code found in-file (`local_player_id` is `unsigned char`, so its indexing cannot leave `players[256]`; see downgraded S1), but several confirmed gameplay defects: the death cam can fail to ever settle/transition at common frame rates, view bob is scaled 100x too weak versus the setting's actual range, the spectator camera tunnels at high speed settings, and spectator mouse-look loses brief-flick angle. Counts after verification pass 1: 11 confirmed (F1,F3-F9,F11,F14,F15; F10 was already absent, F2/F12/F13 downgraded to S14/S13/S12), 12 suspected (S1,S2,S5-S14; S3/S4 removed as disproved).

## Block-by-block coverage

| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-35 | License, includes | GPL header; includes aimtrainer/window/map/player/camera/matrix/hud/config/demo/network/edit_mode | OK |
| 36-51 | Bodyview globals, `cameracontroller_can_spectate` | Mode/target/zoom globals; killer-spectate bypass id; range check then team rule via `player_can_spectate` | F3, F8 |
| 52-105 | Feel-state globals + adders | `crouch_cam_offset`, gun-lag state, `cameracontroller_add_shake`/`add_damage_shake`/`land_dip` (gated, upper-clamped accumulators), bob phase/strength | S6 (no lower/finite clamp) |
| 106-139 | `cameracontroller_death_init` | Death mode, knockback velocity from killer position, clears some feel state | F9, F15 |
| 140-155 | `cameracontroller_spectate_killer` | Bodyview mode 0 on killer, sets bypass id, clears some feel state | F3, F15 |
| 156-223 | `cameracontroller_death` | Gravity/drag/bounce AABB death cam, dt clamped to 1/30, transitions to bodyview when slow | F1, F11, S14 |
| 224-235 | `cameracontroller_death_render`, `last_cy` | lookAt along local orientation; legacy gun-lag global | S5 |
| 236-259 | `cameracontroller_update_crouch` | One-time crouch/uncrouch eye transition, instant-mode camera offset | S2 |
| 260-477 | `cameracontroller_fps` | Tool auto-fallback, input polling, crouch/sprint exclusivity, decays, interpolation, gun-lag, bob advance, buttons, orientation smoothing/raw/free-aim | S1, S7, S8 |
| 478-519 | `cameracontroller_fps_render` | Render-only bob/shake/free-aim ADS offsets into lookAt | F4, S7, S9 |
| 520-569 | Spectator state, rotate queue, reset, roll getter, `spec_ease_rotation` | Velocity/roll/rotation-inertia state and rate limiter | F14, S10 |
| 570-806 | `cameracontroller_spectator` | FPV movement basis with roll, rotation inertia, velocity easing, axis-separated AABB collision, bodyview snap | F5, F6, F8, F11, F14, S10, S13 |
| 807-873 | `cameracontroller_spectator_render` | Bodyview-eye lookAt or rolled-up free-fly lookAt | OK (pole fallback present) |
| 874-959 | `cameracontroller_bodyview` | Target revalidation, 0.05-step terrain traverse for zoom, third-person position, eye override when mode=1 | F7, F8, S11 |
| 960-996 | `cameracontroller_bodyview_render` | Eye-orientation lookAt (mode 1) or orbit lookAt (mode 0) | F7 |
| 997-1005 | `cameracontroller_selection` | Hardcoded overview position | S12 |
| 1006-1009 | `cameracontroller_selection_render` | Rotate/translate view matrix | S12 |

## Confirmed bugs

### [F1] Death cam bounce never settles at common frame rates; transition to bodyview may never fire — Severity: Medium; Category: gameplay/state machine
Location: lines 167-188, 217-218.
Evidence: `float vy = cameracontroller_death_velocity_y - dt * 32.0F;` … `vy = -vy * 0.5F;` … `if(len3D(vx, vy, vz) < 0.05F) camera_mode = CAMERAMODE_BODYVIEW;`
Why wrong: Resting contact is a forced bounce cycle, not a rest state. Each frame gravity subtracts `32*dt`, the terrain/floor branch reflects and halves. The fixed point of the outgoing speed is `u = 32*dt/3`: at dt=1/60, u≈0.178 — permanently above the 0.05 transition threshold, with horizontal velocity already dragged to ~0. Only above ~213 FPS (dt<0.0047) does u drop under 0.05. There is no impact-speed cutoff ("if |vy| small, zero it") and no grounded flag. Compounding this, the floor branch (178-180) computes `ny = camera_height * 0.5F` but never assigns `camera_y = ny`, so the camera also never actually rests on the y=0 floor plane; it hovers at whatever height it had and re-triggers the branch.
Trigger: Die by fall/team-change/class-change (the `cameracontroller_death_init` path), land on flat ground, run at <=144 FPS. (Main caps each camera step at 1/60 and repeats it as catch-up, main.c:2986-2996, so the in-function 1/30 clamp is not reached via the sole caller; u at 1/60 still exceeds the threshold.)
Effect: Camera jitters/bounces in place for the whole respawn wait instead of settling and handing over to bodyview spectating; behaviour differs by frame rate, exactly what the dt clamp comment tries to avoid.
Suggested fix: On vertical collision, if `fabsf(vy) < 1.0F` (tune) set `vy = 0` and snap `camera_y` to the contact height (at minimum assign `camera_y = ny` in the floor branch); only reflect above that impact speed. Base the bodyview transition on grounded + horizontal speed, or add a max death-cam duration.


### [F3] Killer-spectate team bypass is never revoked — Severity: Low; Category: logic/info leak
Location: lines 41, 43-50, 110, 140-154.
Evidence: `cameracontroller_killer_spectate_id` is set in `cameracontroller_spectate_killer` and cleared only in `cameracontroller_death_init`. Nothing clears it on respawn (network.c:780 sets FPS/spectator mode only), on leaving bodyview, on disconnect, or after a timeout.
Why wrong: `cameracontroller_can_spectate` grants spectating that player id (if connected+alive) indefinitely, bypassing the team restriction in `player_can_spectate`. The id is a slot number, not an identity. Proven leak windows are narrow, which is why this is Low not Medium: (a) during the same death-spectate, the killer disconnects and a different enemy takes the slot — auto-validation (lines 767/882) keeps spectating the new occupant; (b) the killer dies, the camera auto-advances, then the killer respawns and a later auto-advance re-selects them. Ordinary post-respawn voluntary spectating online was not shown: team-change/fall/class deaths clear it via `death_init`, and a further kill overwrites it (network.c:1139-1150; note `enemy_kill` there does not actually check team, so teammate kills also call `spectate_killer`). Manual RMB cycling uses `player_can_spectate` directly (hud.c:4908), so it cannot select the bypassed enemy.
Trigger: Killer slot reused by another enemy, or killer respawns and is auto-reselected, during death spectating.
Effect: Spectating an enemy beyond the intended killer-cam person/moment.
Suggested fix: Clear the id when leaving death spectating/respawn, and revalidate identity (e.g. clear if the slot disconnects); at minimum clear it in the FPS entry path.


### [F4] View bob intensity divided by 100 but the setting is 0.0-10.0 (default 2.0) — bob is ~100x too weak — Severity: Medium; Category: feature silently not working
Location: lines 487-492.
Evidence: `float intensity = settings.view_bob_intensity / 100.0F; // 0-1000 -> 0.0x to 10.0x, default 200 = 2.0x`
Why wrong: Cross-file, the setting's actual contract is a plain multiplier: `config.h:211 float view_bob_intensity; /* multiplier … 0.0 to 10.0 */`, import clamp `fmaxf(0.0F, fminf(10.0F, atof(value)))` (config.c:738), default `settings.view_bob_intensity = 2.0F` (main.c:2657). So default intensity here is 0.02, and even maxed setting gives 0.1. Peak lateral offset = 0.09 × strength(target capped at 1.0) × 0.02 ≈ 0.0018 blocks — invisible. The "TACTICAL BOB doubled magnitude" tuning is negated.
Trigger: Always, with any reachable setting value.
Effect: View bob feature effectively does nothing; users cranking the slider to max still get 10x less than the intended default.
Suggested fix: `float intensity = fmaxf(0.0F, settings.view_bob_intensity);` and re-tune base magnitudes (0.09/0.064 at 2.0x = 0.18 lateral peak, which may itself be excessive — verify against the intended feel).

### [F5] Spectator camera tunnels through walls at high speed / low FPS — Severity: Medium; Category: physics/collision
Location: lines 691-757.
Evidence: `target_speed = camera_speed * settings.spectator_speed;` (32 × up to 4.0 per config clamp = 128 u/s), then a single destination AABB test per axis (737-757), no dt clamp or substepping — unlike the death cam's explicit anti-tunnel clamp.
Why wrong: Main caps each camera step at 1/60 (main.c:2986-2996, repeated as catch-up at low FPS), so at 128 u/s one step is still 2.13 blocks > 0.8 AABB + 1-block wall; tunneling a 1-block wall needs spectator_speed above roughly 3.4 (108 u/s). Axis separation doesn't help; the destination simply isn't inside the wall.
Trigger: Spectator speed setting above ~3.4, fly at a 1-block wall/floor.
Effect: Spectator escapes the map / enters terrain (where F11 then traps it), clips into enemy bases — again an information leak for a spectator, and a stuck-camera trap.
Suggested fix: Substep movement so per-step displacement ≤ ~0.4 blocks (cap iterations), or sweep the AABB; reuse the death cam's bounded-step approach but bound displacement, not just dt.

### [F6] `camera_vx/vy/vz` units are inconsistent across modes — Severity: Low; Category: units inconsistency
Location: lines 798-803 vs 473-475, 789-791, 940-942, 220-222.
Evidence: Spectator writes per-step displacement (`camera_vx = camera_movement_x;` = `spec_vel_x * dt`, line 733); FPS/bodyview write raw `physics.velocity`, which player physics integrates as `pos += velocity * dt * 32` (player.c:2734-2736), i.e. velocity/32 in blocks/sec terms; death writes true blocks/sec (3 u/s knockback, gravity 32).
Why wrong: The sole consumer found is OpenAL listener velocity (`sound.c:880 alListener3f(AL_VELOCITY, camera_vx * SOUND_SCALE, …)`, SOUND_SCALE=0.6), nominally units/sec. So FPS/bodyview are ~32x too small, spectator at dt=1/60 is ~60x too small (about 1.9x smaller than the FPS convention for the same speed, not 60x relative to FPS as originally stated), and death is correct.
Trigger: Move/spectate past a sound source; compare Doppler across modes.
Effect: Doppler effectively absent in FPS/spectator, inconsistent between modes.
Suggested fix: Define the units once: write blocks/sec everywhere (`physics.velocity * 32` in FPS/bodyview, `spec_vel_*` in spectator, zeroing collided axes), or document and match the legacy /32 scale in spectator/death.


### [F7] Bodyview with no spectatable target: update freezes, render still orbits player 0 — Severity: Low; Category: state machine
Location: lines 876-893, 978-994.
Evidence: On `!found`, `cameracontroller_bodyview` sets `bodyview_mode = 0; bodyview_player = 0; return;` without updating `camera_x/y/z` or changing `camera_mode`. `cameracontroller_bodyview_render`'s else-branch then lookAts from `players[0].pos` with the stale zoom.
Why wrong: Update and render disagree about the target; camera position (used for chunk visibility/sound) freezes wherever it was, while the view orbits slot 0, who may be disconnected, the local corpse, or the server slot. No fallback to spectator/selection mode, unlike spectator mode which degrades to free-fly (759-804). This state repeats every frame (256-iteration scan included).
Trigger: Bodyview while alone on a team / all teammates disconnected (can_spectate requires same team or spectator-local).
Effect: Frozen position with a view orbiting an arbitrary player; looks like a hung camera.
Suggested fix: On `!found`, switch `camera_mode = CAMERAMODE_SPECTATOR` (and reset spectator velocity), or at least make render use the frozen camera position/angles.

### [F8] Spectate target selection accepts dead players (and self) — Severity: Low; Category: logic
Location: lines 43-50, 761-783, 876-898, 946-957.
Evidence: `player_can_spectate` (player.c:627-636) checks only `connected` and team — not `alive`, not `p != local`. The auto-advance loops in spectator/bodyview rely solely on it; the eye-snap branches additionally require `alive` (783, 948), so a dead target is "found" but never snapped to.
Why wrong: In bodyview mode the third-person camera orbits a corpse (pos of a dead player, `player_height2` even special-cases `!alive` → +1.0, suggesting this happens in practice); in spectator mode the loop stops advancing on a dead teammate and free-fly continues, so the player appears unable to spectate anyone until manual cycling (hud.c cycling has the same flaw, out of scope). The local player's own slot also satisfies the team test when the local team is not TEAM_SPECTATOR (a spectator local is excluded by the team test).
Trigger: Spectate when the next same-team slot is dead.
Effect: Corpse-cam / spectating silently not engaging.
Suggested fix: Add `players[id].alive && id != local_player_id` in `cameracontroller_can_spectate` (keeping the killer branch's existing alive check).

### [F9] Death-cam knockback direction is dead code; origin sentinel conflates "no killer" with killer at (0,0,0) — Severity: Low; Category: feature not working
Location: lines 108-127, 129.
Evidence: Velocity is derived only `if(x != 0.0F || y != 0.0F || z != 0.0F)`. The only caller found passes exactly that sentinel: `cameracontroller_death_init(local_player_id, 0, 0, 0);` (network.c:1149); any connected/alive non-fall/team/class killer (enemy or teammate; network.c:1139-1147 does not check team) goes through `spectate_killer` instead.
Why wrong: The directional fling (3 u/s away from killer) can never trigger; death cam always starts stationary and just drops. `player` is stored unchecked (129), but the sole caller passes `local_player_id` (`unsigned char`, 0-255) and later loops sanitize it, so no OOB is shown.
Trigger: Every fall/team/class/suicide/disconnected-killer death.
Effect: Intended death-cam motion absent; combined with F1 the camera mostly sits and jitters.
Suggested fix: Pass the killer/last-damage position from the caller (network.c already stores `local_player_last_damage_x/y/z` at 1135-1137) or delete the dead computation; validate `player` range here like `spectate_killer` does.

### [F11] No depenetration: camera starting inside terrain is trapped (spectator and death) — Severity: Low; Category: collision edge case
Location: lines 182-211, 737-757.
Evidence: Every axis move is rejected if the destination AABB intersects terrain; if the current position already intersects, all small destinations intersect too, so all movement/velocity is zeroed/flipped indefinitely.
Why wrong: No push-out, no "allow move if it reduces overlap", no unstuck. Death cam inside a block additionally keeps flipping vy (F1 cycle) and never transitions.
Trigger: Spectator spawn/teleport into terrain, terrain edited/placed onto spectator, F5 tunneling landing inside a wall, dying embedded in a block.
Effect: Permanently stuck camera until mode change/respawn.
Suggested fix: If the starting AABB intersects, allow movement that doesn't increase overlap, or nudge the camera up/out along the smallest penetration axis before the axis tests.



### [F14] Spectator rotation inertia does not conserve pooled mouse angle; brief flicks lose most of it — Severity: Low; Category: input/feel
Location: lines 536-568, 672-685.
Evidence: Mouse deltas are pooled in `spec_rot_pending_*`, converted to a one-frame demand `pending/dt`, angular velocity is rate-limited toward it (`spec_ease_rotation`), angle integrates `vel*dt`, then pending is zeroed (684-685) with no residual carried over.
Why wrong: For a brief flick the velocity never reaches demand and the unapplied angle is discarded. Example at default accel 90 (main.c:2574), dt=1/60: a large one-frame delta raises vel by only 90/60=1.5 rad/s, applying 0.025 rad that frame plus ~1.5^2/(2*67.5)=0.017 rad of glide — ~0.042 rad total regardless of how large the delta was; at 240 FPS the total is ~0.003 rad. Sustained mouse movement works (demand persists and vel catches up, with lag then glide), so sensitivity depends on flick duration and frame rate, contrary to the pooled-delta design in camera.c:287-294.
Trigger: Short, fast spectator mouse flick, especially at high refresh rate.
Effect: View turns far less than the mouse movement; inconsistent aim/look feel in spectator mode only.
Suggested fix: Conserve angle — carry residual `pending -= applied_angle` into the next frame (decaying it if glide is wanted), or ease velocity toward demand while integrating the residual demand directly.

### [F15] Death/killer entry does not reset land-dip (or bodyview mode in death_init) — Severity: Low; Category: stale state
Location: lines 108-138, 140-154; land-dip decay/apply at 340, 378-379.
Evidence: Both entry points clear view_offset/shake/bob-strength/crouch-offset/gunlag-smooth, but neither clears `cam_land_dip`; `cameracontroller_death_init` also does not reset `cameracontroller_bodyview_mode`, unlike `cameracontroller_spectate_killer` (line 147, mode=0). Land-dip decays only inside `cameracontroller_fps`.
Why wrong: A hard landing (dip up to the 0.3 cap, including the fall that kills) leaves dip frozen through death spectating; on respawn FPS applies it again (`camera_y -= cam_land_dip`) and only then decays it. Separately, a stale bodyview_mode=1 from earlier eye-spectating survives respawn (network.c:780 does not clear it) and a fall death, so when death-cam spectating later advances/cycles to a living teammate it uses eye view instead of the orbit view killer-spectate explicitly selects.
Trigger: Land hard then die/respawn quickly; or eye-spectate, respawn, die by fall, cycle to a teammate.
Effect: Unexplained camera drop on spawn; inconsistent death-spectate view mode.
Suggested fix: One `reset_feel_state()` for both entry points clearing `cam_land_dip` and setting `cameracontroller_bodyview_mode = 0` in death_init (see Suggestion 1).

## Suspected issues / needs runtime test

### [S1] `local_player_id` cannot index OOB, but can be the server slot — Severity: Low; Category: logic (downgraded from High memory-safety)
Location: lines 268-475. `local_player_id` is `unsigned char` (player.c:277, player.h:58) and `players` has PLAYERS_MAX=256 entries (player.h:34,199), so every value 0-255 is in bounds and negative/>=256 checks are dead; the original OOB claim is disproved. Remaining semantic risk: it is assigned from a packet field (`network.c:578 local_player_id = p->player_id;`) and to `PLAYERS_MAX-1`=255 (PLAYER_ID_SERVER) for demos (network.c:564, spectator mode). Whether a server-supplied 255 can reach FPS mode and make the client drive/render the server slot was not verified. Fix if desired: reject `player_id == PLAYER_ID_SERVER` for the local player at login, for semantics not memory safety.


### [S2] Crouch pressed mid-air, landing while held, then releasing may raise the eye +0.9 above normal — Severity: Medium; Category: gameplay/physics
Location: lines 236-258. Press while airborne sets `keys.crouch = 1` without the -0.9 eye drop (247-256); no later code in this file applies the drop on landing (the `pressed && !keys.crouch` edge is gone). Release on ground calls `player_uncrouch`, whose grounded path raises pos/eye by 0.9 in the adjust1 frame (player.c:2988-2989, `pos.z`/`eye.z` before adjust2 converts back). Player physics uses the held crouch bit for collision offset/accel (player.c:2738-2744, 2862-2863) but no eye-lowering code was found; the eye is then raised 0.9 above where it was — at least transiently above the head / into a ceiling check, until gravity/boxclip settles pos (permanence unproven) — with matching `crouch_cam_offset` error (offset added on uncrouch but never on the airborne press). Airborne press+release is consistent (player.c:2980-2984 returns 1 without moving). Test: jump, hold crouch, land, release; compare eye height / ability to fit under a 2-block gap before and after. Fix: track whether the drop was applied (separate flag) and apply it on landing, or only set `keys.crouch` when the transition actually happens.



### [S5] Death render lookAt can be degenerate (zero/vertical orientation) — Severity: Low; Category: rendering
Location: lines 224-230. No fallback if `players[local].orientation` is (0,0,0) (fresh spawn/death before first fps update) or parallel to up (0,1,0); other render paths in this file guard zero length (813-821, 966-974) and pitch poles are clamped to EPSILON=0.005 by `camera_overflow_adjust`, but orientation_smooth/local orientation are not guaranteed clamped. Effect depends on `matrix_lookAt` (not read): possible NaN view matrix for a frame. Test: die immediately on spawn. Fix: same length check + fallback as bodyview_render.

### [S6] Feel accumulators accept negative/NaN intensity and then stick — Severity: Low; Category: robustness
Location: lines 72-99. Only an upper clamp exists. A NaN intensity makes `cam_shake_value`/`cam_land_dip` NaN forever (decay preserves NaN, `> 1.25F` false, render gate false) until death/spectate reset; negative intensity silently cancels future shake. Current callers pass bounded positives (weapon.c:539-541, grenade.c:376, network.c:1340, player.c:2922 — note land dip caller can pass up to 0.34 > the 0.3 cap, fine). Test: none needed beyond code reading; fix is `if(!isfinite(intensity) || intensity <= 0) return;` in each adder, same for `crouch_cam_offset` accumulation.

### [S7] Frame-rate-dependent feel despite comments: gun-lag/bob alphas, shake aliasing, unbounded phases — Severity: Low; Category: feel
Location: lines 366-395, 499-508. Gun-lag uses `fminf(dt*18,1)` and bob strength `fminf(dt*8,1)` — linear approximations to exponential smoothing, so time constants vary with FPS (at 30 FPS alpha=0.6 vs true 1-exp(-0.6)=0.45) and saturate at low FPS; orientation smoothing (424) does it correctly with `powf`. Bob phase advances at 2.8-4.4 rad/s (0.45-0.70 Hz at target<=1.0), not the comment's 2.8-4.8 Hz — a missing 2pi if Hz was intended. Shake is `sin(game_time()*137…311)` = 22-49 Hz sampled per frame: above Nyquist at 60 FPS it aliases to jitter rather than the claimed "smooth wobble", and float `game_time()` loses phase precision after ~an hour (t*311 ≈ 1.1M, float epsilon ≈ 0.06 rad). `cam_bob_phase` and `camera_roll` are never wrapped, losing precision over long sessions. Test: record gun-lag step response at 30/60/240 FPS; shake spectrum at 60 vs 144. Fix: `1-expf(-k*dt)` alphas, wrap phase/roll to [0,2π), drive shake from a wrapped phase accumulator.

### [S8] Tool auto-fallback trusts `local_player_lasttool` validity; touch auto-reload spam — Severity: Low; Category: logic
Location: lines 268-302. If `local_player_lasttool` (unsigned char, set from held_item in hud/aimtrainer) ever holds the same empty tool, the cooldown block correctly falls to spade; but an out-of-enum value would be installed as `held_item` and passed to `player_on_held_item_change` unchecked. Separately, `#ifdef USE_TOUCH` fires a synthetic reload press+release every frame while `local_player_ammo==0`, including reserve=0/chat/dead states. Test: touch build with empty gun+reserve, watch reload handler invocations. Fix: validate lasttool against enum range; gate touch reload on reserve>0 and FPS-alive state.

### [S9] Free-aim ADS render path discards camera shake — Severity: Low; Category: feel consistency
Location: lines 499-514. Shake is added to rx/ry, then free-aim ADS overwrites rx/ry with crosshair angles, dropping gunfire and damage shake exactly while scoped (bob positional offset remains). May be intentional aim stability, but damage feedback disappearing while ADS contradicts the separate damage-feedback toggle. Test: ADS with free_aim, take damage, compare shake vs hip-fire. Fix: add shake after the ADS override if feedback is intended.

### [S10] Spectator rotation inertia coupled to movement acceleration; pending mouse deltas dropped on tiny frames; rotation eases during chat — Severity: Low; Category: feel/input
Location: lines 536-568, 672-685. Angular velocity is rate-limited by `spectator_acceleration` (a movement setting, 10-200) in rad/s²: default 90 (main.c:2574; 80 is only the in-file fallback) means sustained demand of 30 rad/s takes ~0.33s to spool up and then glides after the mouse stops, while brief flicks lose angle instead (F14); both change when users tune movement accel. `spec_ease_rotation` uses accel whenever demand≠0, including braking/reversing. Pending deltas are zeroed every frame even when `dt <= 0.0001` skipped integration (mouse motion lost on very high-refresh frames), and the ease runs while chat is open (roll_demand=0 but queued mouse rotation still applies). Also spectator velocity/roll are only reset via `cameracontroller_reset_spectator_velocity` callers in hud/network — death/killer-spectate don't reset them, so re-entering spectator can inherit stale roll/velocity if a path misses the reset. Test: flick-and-stop angle overshoot at accel 10 vs 200; enter spectator via each path and check roll. Fix: separate angular accel constant, accumulate pending across skipped frames, single reset helper called on every mode entry.

### [S11] Bodyview zoom traverse: cost, coordinate-frame mix, negative zoom — Severity: Low; Category: performance/logic
Location: lines 895-943. Up to 100 steps but at most ~101 `aabb_intersection_terrain` calls per frame (one probe terminates at k=0 depending on whether the start is inside terrain) to find backward clearance and forward escape; when the backward probe starts inside terrain, `tmp = -traverse_lengths[1]` gives negative zoom (camera pushed in front of the target). Traverse uses `target->pos + player_height2` (alive→+0, dead→+1) while the mode-1 override uses `physics.eye + player_height` (crouch-aware 1.05/1.1) — two different anchors, so zoom collision is tested around a different point than the eye. Float `k += 0.05F` loop bound is inexact but harmless. Test: spectate a player backed against a wall / inside a 1x2 tunnel; profile traverse cost. Fix: coarser step + binary refine, clamp zoom ≥ 0, test around the same anchor used for placement.

### [S12] Selection camera hardcodes a 512x512 map centre — Severity: Low; Category: portability (downgraded from confirmed F13)
Location: lines 997-1004. `camera_x = 256.0F; camera_y = 79.0F; camera_z = 256.0F;` while `map_size_x/y/z` are globals defaulting to 512/64/512 (map.c:50-52). No assignment to `map_size_*` was found anywhere in src, so on every currently reachable map the hardcoded centre is correct; this is only a latent bug if variable map sizes are ever wired up. Fix then: `camera_x = map_size_x * 0.5F; camera_z = map_size_z * 0.5F; camera_y = map_size_y + 15.0F;`

### [S13] Opposing spectator keys don't cancel; first-listed direction wins — Severity: Low; Category: input design (downgraded from confirmed F12)
Location: lines 626-660. `if(UP){…}else if(DOWN){…}`, same for LEFT/RIGHT and SPACE/CROUCH, so W+S flies forward instead of hovering. This matches FPS movement physics, which uses the identical else-if priority (player.c:2883-2896), so it may be intentional house style rather than a bug; confirm desired convention before changing. If cancellation is wanted: independent `if`s (input is normalized afterwards anyway).

### [S14] Death-cam vertical velocity is unbounded — latent tunneling if dt contract changes — Severity: Low; Category: physics (downgraded from confirmed F2)
Location: lines 161-188. `vy` gets no drag (172-174 drags only vx/vz) and no terminal velocity, and the floor branch never assigns `camera_y = ny` (see F1). Originally claimed tunneling at the 1/30 dt cap, but the sole caller caps each camera step at 1/60 (main.c:2986-2996): falling the 64-block map height reaches vy≈64, a 1.07-block step, which cannot skip a 1-block floor plus the 0.8-tall AABB (needs >1.8). So tunneling/stranding below the world is not reachable as currently called; it becomes reachable if the step cap rises toward the in-function 1/30 clamp (2.1-block steps) or fall height grows. Cheap hardening: cap |vy| (e.g. 24) or substep by displacement, and assign `camera_y = ny` in the floor branch.

## Gameplay / physics / feel risks

- Death cam is the weakest block: F1+F9+F11+F15 combine so the common death (fall damage, stationary start, ground contact) produces a jittering camera that may never hand over to spectating, and the designed knockback never happens; unbounded vy (S14) is latent only under the current 1/60 step cap. Non-fall/team/class killer deaths bypass it entirely via killer spectate, masking the problem in the most common case.
- Spectating integrity: F5 (wall tunneling at speed setting >~3.4) is the main leak-class item; F3 (stale enemy bypass) has only narrow slot-reuse/respawn windows, and F8 gives corpse targets.
- Feel systems are individually gated/clamped but interact loosely: bob effectively disabled (F4), shake aliased and dropped in free-aim ADS (S7, S9), gun-lag alpha frame-dependent (S7), crouch offset can desync from eye state (S2). None affect aim rays (render-only offsets are correctly kept out of `camera_x/y/z` gameplay values in fps_render — a good property worth preserving).
- Crouch/sprint/ADS interplay (313-319) is handled thoughtfully; the remaining risk is the airborne-crouch state desync (S2), which is movement/collision-relevant, not just visual.

## Suggestions (not bugs)

1. Extract one `reset_feel_state()` used by death_init/spectate_killer/respawn: currently land-dip, gunlag_y, spectator velocity/roll/pending, and bodyview_mode are reset inconsistently across entry points (132-137 vs 148-153; see F15). Low effort, removes a class of stale-state bugs (F3, S10).
2. Dedupe the three copies of the bodyview target-search loop (761-778, 876-893, hud.c) into one helper returning found/id; fixes would then land once (F7, F8). Low-medium effort.
3. Use `sinf/cosf` consistently (lines 428-446, 584-613, 827-858, 899-939 use double sin/cos in per-frame paths) and cache forward-vector computation shared by spectator update/render. Small hot-path win, negligible risk.
4. Replace binary literal `0b00100000` (420) with `0x20` plus a named crouch-bit constant — C23/GNU extension, portability nit for MSVC/older compilers.
5. Name the magic feel constants (shake cap 1.25, dip cap 0.3, bob rates, death gravity 32 vs player gravity) in one block; several comments already disagree with values (F4). Low effort.
6. `cameracontroller_selection(float dt)` ignores dt and `spectator_render`/`bodyview_render` recompute basis vectors already computed in update; pass/cache them. Minor.
7. Add a finite-check helper for accumulators (S6) — defensive, near-zero cost. (No dt clamp needed for the current caller: main already caps and positivity-gates the step; see Cross-file.)

## Cross-file checks

- player.c:627-636 `player_can_spectate` — no alive check, self included only when local team is not spectator (F8); its `local_player_id >= PLAYERS_MAX` check is dead because the id is `unsigned char` (S1). player.c:754-760 `player_height` vs `player_height2` (S11); player.c:2970-2998 `player_uncrouch`, 2738-2744/2862-2863 crouch physics (S2); player.c:2734-2736 velocity*32 integration (F6); player.c:2883-2896 opposing-key priority (S13).
- network.c:1139-1150 — connected/alive non-fall/team/class killer (team not checked) → `spectate_killer`, else `death_init(local_player_id,0,0,0)` (F3, F9); network.c:562-578 — demo local id = PLAYERS_MAX-1, normal = packet `p->player_id` (S1); network.c:780 respawn sets FPS/spectator mode without clearing killer-bypass/bodyview_mode (F3, F15).
- config.h:211, config.c:738, main.c:2657 — view_bob_intensity range 0-10, default 2.0 (F4); config.h:214/config.c:63,741-742 — camera_shake_intensity is percent 0-200, default 100, so its /100 at line 505 is correct. config.c:631-632 spectator speed/accel clamps 0.1-4 / 10-200, main.c:2574 accel default 90 (F5, F14, S10).
- main.c:2961,2986-2996 — sole `camera_update` caller: `step = fmin(dt, 1/60)`, loop only while `step > 0`, repeated as catch-up. This disproves the original S3 (negative/huge/NaN dt: NaN dt gives step=1/60 via fmin) and bounds F1/F5/S14 displacements. camera.c:303-325 pitch pole clamp, 337-345 dispatch, 44-48 camera_size/height 0.8, speed 32; camera.c:287-294 spectator mouse pooling (F14).
- sound.c:880, sound.h:43 — `camera_v*` consumed as OpenAL listener velocity, SOUND_SCALE 0.6 (F6).
- hud.c:4815-4819 toggle-ADS rmb, hud.c:869-870 items_show clears rmb each render — together these disprove the original S4 stuck-RMB claim. hud.c:4891-4919/4983-5005 bodyview cycling (manual cycle uses `player_can_spectate`, not the killer bypass; F3, F8); hud.c:1261/5414 mode toggle.
- matrix.c:115-118 — `matrix_lookAt` is a bare `glmc_lookat` wrapper with no degenerate-input guard (S5). common.h — `distance3D` is squared distance, so `sqrt(distance3D(...))` at line 966 is correct; `len3D` at 813 also correct. No bug.
- Callers of shake/land-dip adders (weapon.c, grenade.c, network.c, player.c:2922) — bounded positive inputs (S6, F15).
- map.c:50-52 — map sizes default 512/64/512 and are never assigned elsewhere in src (S12). player.h:32-58,199 — PLAYER_ID_SERVER 255, PLAYERS_MAX 256, `unsigned char local_player_id`, `players[PLAYERS_MAX]` (S1).

## Coverage statement

Read lines 1-1009 in full (entire file, single numbered dump); verification pass 1 re-read all 1009 lines and re-checked cross-file contracts by grep/slice only, no other file read in full. Could NOT verify: whether a server-supplied local id 255 can reach FPS mode (S1), `glmc_lookat` degenerate-input behaviour (S5), whether airborne-crouch eye error persists after physics settles (S2), touch-build reload behaviour (S8), and left/right strafe sign versus projection handedness (lines 638-648 use the same right-vector as bob at 494-495, internally consistent; visual correctness needs runtime test). No runtime testing was performed; severity of feel items (F14, S7, S9, S10) is judged from the math.

## Verification pass 1
- Source lines re-read: 1009; findings checked: 23 (12 confirmed + 11 suspected as originally written); corrections: 22 — (1) header verdict/counts, (2) coverage-table finding IDs (ranges already tiled 1-1009 contiguously, no range fixes), (3) F1 actual 1/60 step ceiling, (4) F2 downgraded/renumbered S14, (5) F3 severity Medium->Low + trigger/teammate-kill path, (6) F4 peak-offset calc 0.0014->0.0018, (7) F5 step displacement/speed threshold, (8) F6 velocity-unit scale/fix, (9) F8 self-target conditional on team, (10) F9 kill paths + unchecked-player claim, (11) F12 downgraded/renumbered S13, (12) F13 downgraded/renumbered S12, (13) S1 downgraded (unsigned char), (14) S2 uncrouch frame/settle caveat, (15) S3 removed, (16) S4 removed, (17) S7 bob rad/s vs Hz, (18) S10 default accel 90 + overshoot framing, (19) S11 traverse call count ~101, (20) gameplay/suggestions/cross-file/coverage-statement consistency, (21) F14 added, (22) F15 added.
- False positives removed/downgraded: 6 as originally stated — S3 and S4 removed (main-loop step cap/positivity gate; hud clears rmb under items_show and owns toggle-ADS), F2->S14 (tunneling unreachable at sole caller's 1/60 step), F12->S13 (matches FPS physics priority), F13->S12 (map_size_* never assigned in src), S1 memory-safety claim disproved and downgraded to Low semantic server-slot risk. Downgraded total: 5 (F2, F3, F12, F13, S1). Promoted: 0.
- Missed findings added: F14 (spectator rotation inertia loses brief-flick mouse angle), F15 (land-dip/bodyview-mode not reset on death/killer entry).
- Coverage fixes: none to line ranges (already contiguous 1-1009); finding IDs in table updated for downgrades/additions/removals.
- Remaining unverified: S1 server-slot reachability in FPS, S2 persistence after physics settles, S5 glmc_lookat degenerate behaviour, S8 touch build, strafe-sign visual correctness; no runtime testing.
