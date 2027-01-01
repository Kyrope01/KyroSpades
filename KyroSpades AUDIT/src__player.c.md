# Audit: src/player.c
- Lines/bytes: 2998 lines, 112847 bytes.
- Role: Central player state and rendering/physics glue: outfit-extension state, block placement/edit-mode actions, corpses, remote-player interpolation/correction, spectator/teamplay ESP, hitbox collision, normal/VR/FPV model rendering, and the legacy voxel movement/climb/fall-damage simulation. It owns `players[]`, `gamestate`, local-player stock/state globals, and corpses.
- Overall risk verdict: **Medium gameplay/visual risk, low memory-safety risk in-file.** Most IDs are safe because `PLAYERS_MAX` is 256, and several network-facing helpers explicitly reject non-finite/degenerate input. The main issues are state-consistency bugs (local correction eye height, outfit reapplication, stationary auto-climb, stale wade), hitbox/ESP math inconsistencies, render-loop side effects, and unvalidated float/dt paths whose safety depends on callers.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---:|---|---|---|
| 1-59 | License, includes | GPL header; includes, with duplicate `math.h`/`cameracontroller.h` | OK; Suggestion 6 |
| 60-85 | `player_team_is_zombie` | Trims/lower-cases team name, compares zombie/zombies | OK; name termination verified cross-file |
| 86-214 | Outfit extension, `player_model_team`, `player_model_light` | Per-player/team outfit+colour overrides, preview-safe team/light selection | F2 |
| 215-247 | FPV sway globals, `gamestate`, `player_is_obscured` | Shared viewmodel animation state; terrain occlusion ray | F9, S6 |
| 248-271 | `player_in_view`, `overlaps_with_player`, `player_block_in_range` | Frustum/range and build-overlap queries | OK given 256 slots; S5 |
| 272-328 | Globals, pending block, `build_context_valid` | Local stock/state, corpses array, build gating | S5 |
| 329-406 | `block_target_valid`, `send_block`, place/pending update | Adjacency/range checks, build packet, stock prediction, airborne pending click | OK mostly; Suggestion 5 |
| 407-456 | Edit-mode hit/action/update | Unlimited-distance build/destroy/spade actions | OK by stated design; Suggestion 5 |
| 457-580 | Fall defines, corpse save/clear/update/render | Persistent corpses, simple gravity/bounce, dead-model render | F6, F12 |
| 581-646 | `player_init/reset`, held-item change, spectate, swing helpers | Partial reset and animation phase helpers | S7, F11 |
| 647-752 | `player_tool_func`, `player_tool_translate_func` | Spade/gun/grenade animation offsets via static arrays | S6 |
| 753-806 | Heights, section height, intersection choose | Crouch/dead heights; nearest hit-section selection | F4 (consumer) |
| 807-949 | Render interpolation, `player_net_correct` | Prev-pos snapshot, render-time pos/eye swap, remote correction blending | S1, S3 |
| 950-1029 | `player_local_correct`, `player_set_orientation` | Local rubberband view offset; orientation normalisation | F1, S1 |
| 1030-1139 | `player_update` | Fixed-step movement dispatch; remote orientation smoothing, net-offset decay, corpse update | S1 |
| 1140-1378 | `player_render_all` | Culling, spade/gun side effects, remote render+collision, spectator/teamplay ESP, corpses | F8, F9, S2, S5 |
| 1379-1533 | `foot_function`, hitbox defs, ESP cuboid helpers, `hitbox_intersection` | Leg phase, body-part boxes, ray-vs-transformed-box distance | F5, S4 |
| 1534-1635 | `player_collision` | Head/torso/legs/arms hitboxes in model space | F4 |
| 1636-1760 | `player_draw_esp_body` | Depth-disabled ESP body with GL state save/restore | F5, F10 |
| 1761-1833 | `player_render_flashlight_tip` | Billboard lamp tip, colour/program/texture restore | OK; cross-checked ID guards |
| 1834-2117 | VR helpers/body lean/arms/tool frame | Tracked head/hands, torso lean, IK arms, tool-in-hand | S4 |
| 2118-2660 | `player_render` | Nameplate, dead body, VR/normal body, intel, FPV arms/tool, gun/casing outputs, flashlight tip | F10, F11, S5, S6, S9 |
| 2661-2728 | `player_clipbox`, reposition, coord-system adjusts | Protocol/world coordinate conversion and point-in-block test | S1 |
| 2729-2821 | `player_boxclipmove` | Axis-separated collision, step-up/climb, airborne/wade | F3, F7, F13, S1 |
| 2822-2968 | `player_move` | Dead-body motion; jump/accel/friction/gravity/fall damage/footsteps | F6, F7, S1, S8 |
| 2969-2998 | `player_uncrouch` | Feet/head clearance probes and 0.9 raise | OK in-file; S1 for NaN pos |

## Confirmed bugs

### [F1] Local correction snap branch adds eye height the smooth branch (and physics) do not — Severity: Medium; Category: gameplay/camera state
- Location: lines 954-988, esp. 963-965 vs 979-981.
- Evidence: snap path `p->physics.eye.y = ny + player_height(p);` but smooth path `p->physics.eye.y = ny;` and `view_offset.y = ry - ny;` where `ry` is derived from `prev_eye`. Elsewhere the invariant is `eye = pos`: `player_reposition` (2678-2680) sets `eye = pos`, remote correction sets `eye = pos`, and the camera adds height itself (`eye.y + player_height(p)`, plus `view_offset.y` in cameracontroller).
- Why wrong: Both branches receive the same `ny` (caller passes `63.0F - p->z`, same form as remote correction), so the snap branch — not the smooth branch — is the inconsistent one: it leaves the simulated eye exactly `player_height(p)` (1.05 crouched / 1.1 standing) too high, and `player_prev_snap` stores that wrong value in `prev_eye`. This is transient, not a permanent settling offset: the next `player_move`/`player_reposition` resets `eye = pos`, with render interpolation gliding `prev_eye` down in between.
- Trigger/specific case: Any >5-block, dead, or smoothing-off local correction (teleport/admin move), versus a small alive correction with `net_smooth_corrections` on.
- In-game/runtime effect: Camera/viewmodel sits ~1.1 blocks too high until the next fixed move tick, then glides down; build-range/overlap checks using `physics.eye` are shifted for that interval. Possible brief view clipping into a ceiling.
- Suggested fix: Remove `+ player_height(p)` from the snap branch so both branches end with `eye = pos` (the smooth branch and its `view_offset` computation are already correct). Add a test asserting snap and smooth paths end with identical `pos`/`eye`/`prev_eye`.

### [F2] Team outfits are not reapplied to existing players; map reset zeroes outfit instead of resolving — Severity: Medium; Category: logic/state synchronisation
- Location: lines 99-180, esp. 134-142, 164-176.
- Evidence: `player_outfit_ext_set_teams` only writes `player_team_outfits[]` and sets `player_team_outfits_received = true;` — no loop over connected players, and its packet caller (`network.c:1766`) does not reapply either. `player_outfit_ext_reset_map` clears per-player overrides (team outfits persist for the connection, per its own comment) then sets every `players[i].outfit = 0;` instead of resolving against the persisting team outfits.
- Why wrong: The rendered outfit is the stored `players[i].outfit`, only refreshed by `apply_player` (create/spawn) or `set_player` for a connected player. A Team Outfits packet arriving after ExistingPlayer packets, or a map reset whose slots are not immediately recreated, leaves existing players in outfit 0 until respawn/recreate. (Verified not bugs: stale team outfits across servers and pre-init Set Outfit — connect/init paths call `player_outfit_ext_set_negotiated(false)`, which clears team outfits and initialises the override arrays before negotiation.)
- Trigger/specific case: Server sends Team Outfits after player creation; or map change with persistent player slots that are not promptly recreated.
- In-game/runtime effect: Wrong/zombie outfits persist until respawn; team identification by uniform becomes unreliable.
- Suggested fix: Centralise `player_outfit_ext_reapply_all()` (resolve each connected player's outfit) and call it at the end of `set_teams`; in `reset_map`, resolve instead of `= 0`.

### [F3] Stationary player auto-climbs a block to the +x/+y side — Severity: Medium; Category: physics/collision
- Location: lines 2748-2792.
- Evidence: `if(p->physics.velocity.x < 0) f = -0.45f; else f = 0.45f;` — zero velocity probes the +x side, and the climb branch then sets `climb = 1` without checking that the player is moving into that side. Same pattern for y at 2771-2788.
- Why wrong: Axis movement is attempted even when that axis' velocity is exactly 0 (`nx == p->pos.x`). If the +x neighbour blocks at foot level but is clear at climb-probe heights, the code “climbs” it: `nz--`, velocity halved, `lastclimb` set. Velocity components are routinely exactly 0 (initialised, zeroed by a previous collision at 2767/2769, or never given input on that axis while moving on the other).
- Trigger/specific case: Stand touching a 1-block step on the +x (or +y) side, not crouching/sprinting, looking level (`orientation.z < 0.5f` after coord adjust); move parallel to the step (including with only residual velocity on the probed axis, whose sign alone selects the probe side) or stand still.
- In-game/runtime effect: Player spontaneously steps up sideways/backwards onto ledges they are not pushing against; asymmetric (+ side only) movement jank and possible unintended ledge/roof access.
- Suggested fix: Skip an axis entirely when its velocity component is 0 (or `nx == pos.x`), and only attempt climb when the component is non-zero toward the probed side. Preserve the probe sign logic for non-zero velocity.

### [F4] Right-arm hitbox overwrites left-arm hit distance even when farther — Severity: Medium; Category: hit detection
- Location: lines 1622-1632; consumer lines 776-806.
- Evidence: Left arm sets `intersects->distance.arms = dist;`, then right arm unconditionally does the same on any hit: `intersects->arms = 1; intersects->distance.arms = dist;`.
- Why wrong: `player_intersection_choose` picks the minimum distance among sections, but the arms entry no longer holds the nearer arm. A far right-arm hit can mask a nearer left-arm hit and lose to torso/head, changing both chosen section and `player_intersection_dist` ordering against other players in `player_render_all`.
- Trigger/specific case: Ray passes through both arms at different depths (side-on player, sprint/spade arm pose), or near left arm + far right arm with torso between.
- In-game/runtime effect: Wrong hit section/damage type and wrong nearest-player selection for the crosshair intersection globals.
- Suggested fix: Only replace when `!intersects->arms || dist < intersects->distance.arms`. Apply the same pattern if other paired parts are added.

### [F5] ESP leg-swing projection is wrong when facing ±z (`fx ≈ 0`) — Severity: Low; Category: rendering/math inconsistency
- Location: lines 1653-1660, contrast 1553-1555 and 2238-2240.
- Evidence: ESP uses `float b = (fabsf(fx) > 0.0001F) ? (p->physics.velocity.z - fy * a) / fx : 0.0F;` while collision/render use the orthonormal projection `b = (-velocity.x * fy + velocity.z * fx) / 0.25F` with the comment “fx can be 0”.
- Why wrong: When facing purely along z, `fx=0, fy=±1`, the correct sideways component is ∓`velocity.x/0.25`, but ESP forces `b=0`. Near that heading the division by small `fx` also amplifies error instead of using the stable projection. If orientation x/z are both 0, `len` is forced to 1 leaving `fx=fy=0` and both components 0.
- Trigger/specific case: Spectator/teamplay ESP on a player facing north/south and strafing.
- In-game/runtime effect: ESP legs fail to swing sideways / swing about the wrong axis and no longer match the model or hitboxes they outline.
- Suggested fix: Copy the orthonormal `a`/`b` computation from `player_collision` verbatim (including the zero-orientation fallback `fx=1, fy=0`).

### [F6] Corpses freeze mid-air and dead bodies bounce in place inside terrain — Severity: Low; Category: physics/state machine
- Location: lines 508-545 and 2824-2840.
- Evidence: Corpse update returns/continues before gravity when speed² `< 0.001F`: `if(... < 0.001F) continue;` then `corpses[k].velocity.y -= dt;`. On terrain intersection both paths only damp/flip velocity (`velocity.y *= -0.36F`) and do not move or depenetrate.
- Why wrong: A corpse saved with near-zero velocity in mid-air never accumulates gravity, so it hangs forever. A body whose destination AABB intersects terrain (spawn overlap, wall slide, large step) stays at the same position flipping vertical velocity every update; gravity is re-added then flipped, producing jitter/stuck corpses rather than sliding or settling. Destination-only AABB testing also means fast bodies can tunnel (see S1).
- Trigger/specific case: Death at jump apex / after velocity zeroing with `disable_corpse_despawn` on; death inside a doorway/block edge.
- In-game/runtime effect: Floating or vibrating corpses, misleading body position.
- Suggested fix: Apply gravity before the settle test and only freeze when grounded (terrain below) or below a height; on collision, zero the into-surface component, attempt axis-separated movement, and depenetrate/sett­le instead of reflecting y for side hits.

### [F7] `physics.wade` is never cleared when leaving water — Severity: Medium; Category: physics state
- Location: lines 2806-2818; consumers 2853, 2903-2904, 2930, 2949-2950.
- Evidence: `wade` is only assigned inside the vertical-collision branch when `velocity.z >= 0`: `p->physics.wade = p->pos.z > 61;`. The no-collision branch sets `airborne` via the earlier `p->physics.airborne = 1;` but leaves `wade` untouched; ceiling hits (`velocity.z < 0`) also leave it.
- Why wrong: Once wading, jumping/falling/walking off into air keeps `wade == 1` until the next downward landing collision.
- Trigger/specific case: Wade, then jump or fall from a dock/cliff.
- In-game/runtime effect: Water friction (`fsynctics * 6 + 1`) applies in mid-air, jump/land/footstep sounds use water variants, movement feel changes after leaving water.
- Suggested fix: Clear `wade` whenever airborne/no vertical support, and recompute it from position each move rather than only on landing.

### [F8] Spade packets sent with uninitialised struct padding — Severity: Low; Category: memory/network hygiene
- Location: lines 1194-1200 and 1245-1251; contrast zero-initialised packets at 355 and 421.
- Evidence: `struct PacketBlockAction blk; blk.action_type = ...; ... network_send(PACKET_BLOCKACTION_ID, &blk, sizeof(blk));`
- Why wrong: Cross-file definition (`network.h:324-328`) is `unsigned char player_id; unsigned char action_type; int x, y, z;`, which has padding after the two bytes before the first `int` on normal ABIs. `sizeof(blk)` includes that padding, whose stack contents are uninitialised and transmitted.
- Trigger/specific case: Every local spade destroy (LMB) and spade-dig (RMB) action from `player_render_all`.
- In-game/runtime effect: Nondeterministic wire bytes, minor stack-data disclosure to the server, possible strict-server/demo checksum weirdness.
- Suggested fix: `struct PacketBlockAction blk = {0};` in both places (as `send_block` already does). Consider the same audit pattern elsewhere, but that is outside this file.

### [F9] Render culling also culls remote spade/gun simulation; shot effects are render-rate capped — Severity: Medium; Category: gameplay/feel, frame-rate dependence
- Location: lines 1164-1167, 1169-1327.
- Evidence: Off-frustum/out-of-range remote players `continue` before spade state reset (1169-1175), spade hitscan (1176-1261), and gun sound/tracer/casing/light (1278-1327). Gun effects fire at most once per render call when `game_time() - gun_shoot_timer > weapon_delay(...)`, then reset the timer to now.
- Why wrong: The comment frames this as skipping expensive rendering, but the skipped code is stateful simulation: `spade_used`/`spade_use_type`/`spade_use_timer` and `gun_shoot_timer` stop advancing offscreen, so re-entering view can immediately trigger a swing/shot effect; at low render FPS an SMG's tracer/sound rate is capped by frame rate rather than weapon delay, with no catch-up.
- Trigger/specific case: Remote player fires/swings behind the camera or beyond render distance, then turns into view; or 5 FPS client watching SMG fire.
- In-game/runtime effect: Missing/delayed audio-tracer cues (information loss), pop-in swing/shot on re-entry, inconsistent fire-effect rate.
- Suggested fix: Split state/timer advancement (and ideally sound) from drawing; cull only model/particle/light drawing, or advance timers by elapsed time with bounded catch-up for tracers/sounds.

### [F10] ESP/nameplate paths do not restore all GL state they change — Severity: Low; Category: GL state
- Location: lines 1662, 1745-1759; 2136-2156.
- Evidence: ESP sets `glx_set_line_width(1.0F)` and ends with `glColor3f(1.0F,1.0F,1.0F)` without saving prior width/colour. On `OPENGL_ES`, neither branch disables cull/fog/texture/lighting (the `#ifdef OPENGL_CORE` / `#elif !defined(OPENGL_ES)` structure), so filled ESP cuboids can be backface-culled/modulated there. Nameplate sets alpha test on then `glx_set_alpha_test(false, 0.0F)` regardless of prior state, and the team switch has no default, leaving previous colour for non-team values.
- Why wrong: Nearby code carefully saves/restores depth/fog/cull, showing the intended invariant; partial restore leaks into subsequent draws depending on backend and call order.
- Trigger/specific case: ESP pass followed by line drawing expecting another width/colour; ES build; nameplate for spectator/invalid team.
- In-game/runtime effect: Wrong line width/colour/tinting, ESP fill missing on ES, nameplate colour bleed.
- Suggested fix: Save/restore line width and current colour like `player_render_flashlight_tip` does; save alpha-test state; add a default nameplate colour; handle ES cull state consistently with the shader path.

### [F11] Recoil seed conversion is UB in long sessions; swing helpers mishandle negative/large phase — Severity: Low; Category: UB/portability
- Location: lines 2515-2516; 638-645.
- Evidence: `(unsigned int)(p->weapon_last_shot * 1000000.0F)` overflows `unsigned int` once `weapon_last_shot` exceeds ~4294.97 s (71.6 min) if game time is seconds since start; float-to-unsigned conversion out of range is UB. `player_swing_func`/`player_spade_func` use `x - (int)x`, which truncates toward zero, so negative phase yields negative fraction instead of wrapping to [0,1), and huge phase would overflow `int` (mostly gated by the `t` checks in current callers).
- Why wrong: Long sessions are normal; timers can be in the future after resets/clock changes, giving negative phase.
- Trigger/specific case: Play >72 minutes and fire in FPV; call swing helpers with negative elapsed.
- In-game/runtime effect: In practice usually wraps on x86, but UB can miscompile; animation phase snaps.
- Suggested fix: Seed from `fmodf(weapon_last_shot, 3600.0F)` or use `uint32_t` bit-cast of the float; implement phase wrap with `x - floorf(x)` and finite checks.

### [F12] Corpse lifecycle: “oldest” eviction, outfit colour loss, toggle resurrection — Severity: Low; Category: logic/visual
- Location: lines 464-501, 548-579.
- Evidence: Comment says “evict oldest (first active slot)” but no age is stored, so slot order (often the newest, after wrap) is evicted. Corpse stores `team` and `outfit` but not outfit-colour team, and renders `kv6_render(..., c->team)` unlike dead players' `player_model_team(p, id)`. Update/render early-return when `disable_corpse_despawn` is off without clearing `active`, so re-enabling resurrects stale corpses. Save also never deduplicates by `player_id`, so repeated saves stack duplicate corpses, and the render/update skip keyed only on `pid` can hide a corpse when its slot has been reused by a different, currently-dead player.
- Why wrong: Behaviour does not match comments or the live/dead rendering path.
- Trigger/specific case: >256 corpses; outfit colour override; toggling the setting off/on.
- In-game/runtime effect: Wrong corpse disappears, corpse uniform colour changes on respawn, ancient corpses reappear.
- Suggested fix: Store save time and evict minimum; store resolved model team; clear corpses when the feature is disabled (or on toggle).

### [F13] Failed climb still refreshes `lastclimb`, sinking the eye ~1 block — Severity: Low; Category: physics/camera state
- Location: lines 2794-2820, with `player_reposition` 2681-2687.
- Evidence: The climb branch sets `climb = 1` from the neighbour probe, then unconditionally `p->physics.velocity.x *= 0.5f; ... p->physics.lastclimb = game_time(); nz--;` before the vertical probe at 2808-2811 decides whether the rise actually happens. If that probe hits (ceiling over the player's own corners), `pos.z` is unchanged and `velocity.z = 0`, but `lastclimb` was already refreshed. `player_reposition` then adds `(f + 0.25F) / 0.25F` (~1.0 at `f = 0`) to protocol `eye.z`, i.e. lowers world `eye.y` by ~1 relative to `pos.y` — the smoothing offset that only makes sense when `pos` actually rose by 1.
- Why wrong: The eye-smoothing state is committed before the move it smooths is known to have succeeded, and the condition re-triggers every tick while the player remains next to the step under the ceiling (including stationary, per F3), so the offset never decays.
- Trigger/specific case: Stand/move against a 1-block step with a ceiling block over the player's own position at the vertical-probe height, not crouching/sprinting, looking level.
- In-game/runtime effect: Camera/eye sunk ~1 block (into the step/floor visually) for as long as the player stays there; build/overlap eye checks shifted.
- Suggested fix: Only set `lastclimb` (and halve velocity) after the vertical probe confirms the rise, or clear `lastclimb` when the vertical clip blocks a climb.

## Suspected issues / needs runtime test

### [S1] Unvalidated floats can poison physics or invoke UB casts — Severity: High (suspected); Category: robustness
- Location: `player_local_correct` 954-988 (no finite/range check, unlike `player_net_correct` 888-890); `player_update` 1052-1053, 1090-1129; `player_clipbox` 2662-2674; `player_boxclipmove`/`player_move` 2730-2968.
- Evidence: `player_clipbox` casts `(int)z` at 2669 before the `sz >= map_size_y` check, and `(int)x/(int)y` at 2674; NaN comparisons are all false, so NaN/huge coordinates reach float-to-int casts (UB). Negative/NaN `dt` would make `off_decay > 1`/NaN and poison `net_offset` (orientation blending itself is gated on `dt > 0`). Physics integrates in one destination-only step (`nx = f * velocity.x + pos.x`), so a large `fsynctics`/velocity tunnels through walls/floors. If existing `pos` is NaN, `player_net_correct` computes `d2 = NaN`, both `d2 < 25` and `d2 > 25` are false, and stores NaN `net_offset`. (Verified mitigations: `physics_tick_alpha` is clamped to [0,1] at `main.c:3053-3055`, and `player_update` callers use fixed-step `dt`, so alpha/dt poisoning needs a caller change.)
- Why suspected: The local-correction caller passes packet-derived floats directly (`network.c:1030`), but any validation earlier in that packet handler was not in the consulted snippet; the asymmetry with `player_net_correct`'s explicit rejection suggests the local path was simply missed.
- How to test: Fuzz local/remote correction with NaN/Inf/1e30 from a test server; ASan/UBSan float-cast checks in `player_clipbox`.
- Suggested fix: Mirror `player_net_correct` validation in `player_local_correct`; guard `player_clipbox` with `isfinite` and range checks before casts; substep `player_boxclipmove` so per-step motion < ~0.45 blocks.

### [S2] Local spade terrain damage prediction may diverge from server — Severity: Medium (suspected); Category: gameplay/network prediction
- Location: lines 1184-1206.
- Evidence: `if(k == local_player_id) map_damage(hit.x, hit.y, hit.z, 50);` runs even when the packet branch is not taken because `hit.y == 1` or `map_damage_action(...)` is false; the `else` then spawns particles. Hit `y == 0` is special-cased to NONE, but `y == 1` is damaged locally with no `ACTION_DESTROY` packet and no block-stock increment.
- Why suspected: `map_damage`/`map_damage_action` semantics (accumulate vs break) are outside this file; prediction may be intentional and reconciled by server echo.
- How to test: Spade the y=1 layer and partially damaged blocks on a server, compare local map/stock before/after echo and after reconnect.
- Suggested fix: Only predict damage for layers/actions that will be sent, or document/reconcile the prediction explicitly.

### [S3] Render interpolation swap is fragile if connectivity/settings change mid-render — Severity: Medium (suspected); Category: rendering state
- Location: lines 843-878.
- Evidence: Begin skips disconnected players; end also skips disconnected players (`if(!players[k].connected) continue;`), so a player disconnected/reset during the render pass keeps interpolated `pos`/`eye`. A player connected mid-pass was never saved but end would restore stale `interp_saved_*` for them if connected by then. Nested begin is guarded by `interp_active`, but there is no generation/epoch check.
- Why suspected: Single-threaded render with no disconnect processing mid-pass would make this unreachable.
- How to test: Force disconnect/reconnect or map transfer during world render (debug hook), check sim positions after frame.
- Suggested fix: Restore based on a saved “was interpolated” mask captured at begin, not current `connected`.

### [S4] VR pose vectors and model scales are trusted — Severity: Medium (suspected); Category: robustness/rendering
- Location: lines 1840-2117, esp. `vr_norm` 1855-1862 (leaves zero vector unchanged), `vr_render_os_part` 2005-2021 (`1.0F / model->scale`, dereferences `model` without null check), `vr_body_lean` 1948-1989, torso dereference at 2227 (`torso->zsiz`).
- Evidence: Head/hand forward/up/right from `vr_presence_ext_frame` are used to build frames without finite/orthonormal checks in this file; degenerate or NaN axes produce singular/NaN model matrices. Cross-check showed the frame getter guards ID/expiry, and no `isfinite` check exists anywhere in `vr_presence_ext.c`. `smoke_ext_outfits_part` returns `usual` on invalid part/null fallbacks, so torso null is unlikely, but an unloaded set part could have zero size/scale.
- Why suspected: The VR extension may sanitise poses on ingest.
- How to test: Inject zero/NaN/huge head/hand axes and offsets via a fake VR pose; render with missing outfit model files.
- Suggested fix: Validate finite + length in `vr_body_setup`/`vr_tool_frame`, fall back to non-VR body; guard `model && model->scale != 0`.

### [S5] API contracts assumed without checks: `hud_active`, `hit.player_id`, local-player ID — Severity: Low (suspected); Category: robustness
- Location: line 316 (`!hud_active->render_world`), lines 1211/1306 (`players[hit.player_id]`), lines 268-271 (`player_block_in_range` reads `players[local_player_id]` with no `PLAYER_ID_SERVER` check, unlike `overlaps_with_player` at 259).
- Evidence: No null/bounds check in-file. Cross-checks mitigate some: `PLAYERS_MAX` is 256 so byte IDs are in-bounds; `lighting_remote_flashlight_position` and the flashlight dark/beam helpers guard their IDs, so the preview-ID flashlight tip at 2659 is safe; `muzzleflash_render` guards `id` at `muzzleflash.c:685`. Remaining unknowns: whether `hud_active` can be null before HUD init when build input is polled, whether `camera_hit` always returns a valid `player_id`, and whether external `player_block_in_range` callers gate on `PLAYER_ID_SERVER` as the in-file callers do via `build_context_valid`.
- How to test: Early-boot build input before HUD selection; fuzz camera hit results; call `player_block_in_range` with `local_player_id == PLAYER_ID_SERVER`.
- Suggested fix: Cheap guards at these sites, or document the contracts in headers.

### [S6] Shared FPV animation state and unbounded grenade/tool offsets — Severity: Low (suspected); Category: feel
- Location: lines 216-223, 707-752, 2401-2534.
- Evidence: `os_sprint_smooth`, `os_raise_state`, `os_aim_smooth`, `os_last_time` are single globals updated for any `render_fpv` player, including a bodyview-spectated remote player (2246-2248), so spectating pollutes the local viewmodel state and `tactical_sprint_amount`/`weapon_raise_state` exposure is only gated at assignment, not state update. Grenade translate grows linearly while LMB held: `ret[1] = (game_time() - lmb_start) * 1.3F` with no clamp. `player_tool_translate_func` (715-716) and the FPV recoil at 2504 divide by `weapon_delay(p->weapon)` without the `delay > 0` guard used at 2104 (at 2504, `timeSinceShot == 0` with delay 0 gives a NaN kick/matrix); cross-check showed known weapons return 0.5/0.1/1.0, default not consulted.
- Why suspected: Bodyview may be rare and grenade cook time may cap hold duration elsewhere; invalid weapon values may be impossible.
- How to test: Spectate a sprinting/ADS player in bodyview, return to FPS and watch viewmodel; hold grenade LMB long in edit/safe context; set invalid weapon in debug.
- Suggested fix: Key FPV state by rendered player or only update for local FPS; clamp grenade offset; guard `weapon_delay > 0`.

### [S7] Partial reset leaves stale slot state — Severity: Low (suspected); Category: state
- Location: lines 582-613.
- Evidence: `player_reset` clears connected/alive/outfit/tool/velocity/input/net offset but not pos/eye/orientation/name/team/score/timers/`prev_pos`/`server_pos`; `player_init` additionally zeroes score and snaps prev, but does not reset pending block, interp state, outfit arrays, or FPV globals. (Verified not a bug: team names are always NUL-terminated by the writer at `network.c:526-534`, so `player_team_is_zombie`'s `strlen` is safe in current call paths.)
- Why suspected: Callers may fully populate slots after reset (create/spawn handlers do set team/name/pos), so stale fields may never be observed.
- How to test: Disconnect/reuse a slot and inspect stale name/team/pos before Create completes.
- Suggested fix: Memset-based reset preserving only documented fields.

### [S8] Forward acceleration scales with pitch, strafe does not — Severity: Low (suspected); Category: movement feel/legacy behaviour
- Location: lines 2875-2897.
- Evidence: Forward/back adds raw `orientation.x/y * f` (horizontal magnitude = cos(pitch) for a unit vector), while strafe adds normalised `sx/sy * f`. Diagonal limiting (`f *= SQRT`) assumes equal components.
- Why suspected: This may be faithful legacy AoS physics that servers expect; “fixing” it could desync prediction from server movement.
- How to test: Measure ground speed looking level vs 60° down, forward vs strafe, against server position updates.
- Suggested fix: Only change if server physics does the same; otherwise document as intentional.

### [S9] HUD preview ID (`PLAYERS_MAX`) passed to outfit-part lookup — Severity: Low (suspected); Category: robustness/memory
- Location: lines 2179-2180, 2212-2220, 2278-2279, 2293-2294, 2550-2551, 2582.
- Evidence: `player_render` is called by the HUD with `id == PLAYERS_MAX` for team-selector previews (the reason `player_model_team`/`player_model_light` explicitly guard `id >= PLAYERS_MAX`, per the comment at 189-192), yet the same `id` is passed unchecked to `smoke_ext_outfits_part(p->outfit, id, ...)` and `smoke_ext_outfits_tool(p->outfit, id)`. The part getter guards part index and null models (`smoke_ext_outfits.c:106-108`), but how its `outfit_set_for(outfit, player_id)` helper uses `player_id` was not verified; if it indexes a per-player array, the preview reads one past the end.
- Why suspected: The helper may only use `player_id` for a bounds-checked custom-skin lookup, as the flashlight/muzzleflash helpers do.
- How to test: Open team selection (HUD preview render) under ASan.
- Suggested fix: Guard `id` inside `smoke_ext_outfits_part`/`tool`, or pass a documented sentinel (e.g. -1) for previews.

## Gameplay / physics / feel risks
- Rubberband/camera height: F1, S1, S3. Correction blending itself is well-structured (teleport snap >5 blocks, velocity estimate capped, orientation smoothing is frame-rate exact), but eye invariant and unvalidated inputs undermine it.
- Movement/collision: F3 (stationary climb), F7 (stale wade), S1 (tunnelling on dt spikes), S8 (pitch-dependent forward speed). Axis-separated probing with 0.45 radius and corner samples will snag on block corners; climb is single-axis per tick (y-climb suppressed if x climbed, lines 2781/2791), so diagonal step-ups feel sticky.
- Hit registration feel: F4 (arm distance), F5 (ESP/hitbox visual mismatch), F9 (culled/frame-capped remote fire cues).
- Building: Pending airborne block (397-406) is cancelled if the player lands before clearing overlap or if context changes, so short clicks during jumps can still be lost; `send_block` edit guard uses exact `window_time()` equality (352), which couples edit build rate to timestamp granularity. Stock prediction decrement (368-371) depends on echo handlers not decrementing again, per the comment — not verifiable in this file.
- Corpses/death: F6, F12. Camera: F13 (failed climb sinks eye).
- Viewmodel: S6; sprint/raise/aim smoothing uses exponential factors and is broadly frame-rate independent, sway is clamped/filtered.

## Suggestions (not bugs)
1. **Extract shared body-part transform/projection helpers** used by `player_collision`, `player_draw_esp_body`, and `player_render` (leg a/b, foot phase, torso/leg offsets). Benefit: prevents F5-class drift. Risk/effort: medium refactor, needs visual regression checks.
2. **Cache per-frame values in render loops**: `foot_function(p)` is called repeatedly per player (collision/ESP/render), each sampling `game_time()`/`fmodf`; `player_tool_func` similarly. Benefit: hot-path savings with 256 players. Risk: low if cached per player per frame.
3. **Reduce hitbox matrix inversions**: `hitbox_intersection` inverts the model matrix for each of ~6 parts per remote player per frame. Benefit: CPU in full servers. Risk/effort: medium; precompute inverse per part transform or use analytic OBB ray test.
4. **Replace static return arrays** in `player_tool_func`/`player_tool_translate_func` with out-parameters or value structs. Benefit: removes clobber-if-held hazard and thread/reentrancy footgun. Risk: low, mechanical.
5. **Name the 63/map-height invariant**: coordinate conversion hardcodes 63 while other code uses `map_size_y` (currently 64 per cross-check). Benefit: prevents silent breakage if map height becomes variable; or assert `map_size_y == 64` at init. Risk: low.
6. **Remove duplicate includes and dead ESP locals** (`math.h`, `cameracontroller.h` twice; `esp_active`/`obscured` always 0 in `player_render`, `in_view` only used under dead branches). Benefit: clarity, avoids implying ESP is handled there. Risk: low.
7. **Add unit tests** for outfit state transitions, intersection choose, clipbox borders, and correction eye invariant. Benefit: locks F1/F2/F4 fixes. Risk: low-medium harness effort.

## Cross-file checks
- `player.h:32-34,202`: `PLAYER_ID_SERVER 255`, `PLAYERS_MAX 256`, `CORPSE_MAX 256` — byte player IDs and `players[local_player_id]` are in-bounds; preview ID is exactly `PLAYERS_MAX`.
- `network.h:242-245,324-328`: `PacketHit` has no padding; `PacketBlockAction` is byte, byte, int×3 (padding) — basis for F8.
- `network.c:987,1008,1030`: remote/local correction callers pass `p->x, 63.0F - p->z, p->y` — basis for F1; packet-float validation not in consulted snippet (S1).
- `network.c:693,745,815,836,1759,1766,1862,2194-2195,2320-2321,2442-2443`, `demo.c:650`: outfit apply/reset/set/negotiate call sites exist in packet/connection paths — basis for F2 ordering concern.
- `weapon.c:207-214`: `weapon_delay` returns 0.5/0.1/1.0 for rifle/SMG/shotgun (tier table aside); default branch not consulted — S6.
- `smoke_ext_outfits.c:106-113`: part getter returns `usual` fallback on invalid part/null models — mitigates torso-null concern in S4.
- `lighting.c:1052-1058`, `flashlight_ext.c:31-32,77-78`: flashlight position/dark/beam guard player ID — preview-ID flashlight tip is safe; `muzzleflash_render` guards `id` at `muzzleflash.c:685` (S5).
- `vr_presence_ext.c:117-124`: frame getter guards ID and 1 s expiry; vector sanitisation not in consulted lines (S4).
- `hud.c:976,982`: HUD previews call `player_render(&p_hud, PLAYERS_MAX)` — confirms preview path is real.
- `map.c:51`: `map_size_y = 64` currently, matching hardcoded 63 conversions.
- `common.h:133`: `distance2D` is squared distance, matching `player_in_view`/render-distance comparisons.
- `hud.c:108,551`, `hud.h:89`: `hud_active` is a global pointer assigned via HUD switching; initial non-null guarantee not established in consulted lines (S5).

- `cameracontroller.c:372-374` plus `camera.c:633`: camera is `eye.y + player_height(p) + view_offset.y` — basis for corrected F1 (snap branch is the wrong one, effect transient until next move).
- `main.c:3053-3055`: `physics_tick_alpha` clamped to [0,1]; `main.c:2970,2992`: `player_update` called with fixed-step dt — narrows S1.
- `network.c:526-534`: team names memcpy'd with explicit NUL termination — removes S7 team-name subclaim.
- `network.c:2194,2320,2442,2623,2838`: connect/init paths call `player_outfit_ext_set_negotiated(false)` (clears team outfits, initialises overrides) — removes F2 stale-renegotiation/pre-init subclaims; `network.c:1766` set-teams caller does not reapply — confirms remaining F2.
- `vr_presence_ext.c`: no `isfinite` anywhere in the file — strengthens S4.

## Coverage statement
- Read every line: 1-1600 and 1601-2998 (2998 total), in two sequential numbered chunks with no overlap.
- One batched cross-file grep call was used for the contracts listed above; no whole other file was read.
- Could not verify: caller-side validation of packet floats/dt/alpha, `map_damage` prediction semantics, `camera_hit` player-ID guarantees, `smoke_ext_outfits_part` preview-ID handling, VR pose sanitisation outside `vr_presence_ext.c`, `weapon_delay` default, server movement parity for S8, and any runtime/GL-backend behaviour. Those are labelled suspected rather than confirmed.
- No code was executed and no runtime test was performed; severity assumes a networked client where server/remote data is untrusted but local settings/dt are mostly sane.

## Verification pass 1
- Source lines re-read: 2998; findings checked: 20 (F1-F12, S1-S8); corrections: (1) F1 branch/effect corrected (snap branch wrong, transient) and severity High->Medium; (2) F2 narrowed, stale-renegotiation and pre-init subclaims removed as caller-mitigated; (3) F5/F6/F8 severity Medium->Low; (4) F3 residual-velocity trigger and F12 duplicate/pid-reuse evidence added; (5) F11 swing-overflow claim narrowed to gated; (6) S1 alpha/dt subclaims removed (clamped/fixed-step callers verified); (7) S5 muzzleflash and S7 team-name subclaims removed (guards/termination verified), S5 block-range contract added; (8) S6 recoil delay-0 NaN added, S4 no-isfinite note added; (9) header verdict Medium-high->Medium and coverage IDs updated.
- False positives removed/downgraded: none as whole findings; partial subclaims removed under corrections (2), (6), (7).
- Missed findings added: F13 (failed climb sinks eye), S9 (preview ID into outfit-part lookup).
- Coverage fixes: none needed for tiling (1-2998 contiguous, ranges match); verdict IDs updated for F13/S9 and S7 removal from lines 60-214 rows.
- Remaining unverified: caller-side validation of local-correction packet floats, `map_damage` prediction semantics, `camera_hit` player-ID guarantees, `smoke_ext_outfits_part` preview-ID handling, VR pose sanitisation outside `vr_presence_ext.c`, `weapon_delay` default, `hud_active` initial value, server movement parity for S8, GL-backend behaviour for F10.
