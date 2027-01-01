# Audit: src/weapon.c
- Lines/bytes: 550 lines, 19520 bytes. Role: local-player weapon state machine (fire/reload timing), per-weapon and per-store-tier tables (damage, delay, recoil, clip, reserve), hitscan shot resolution with packets/particles/tracers/sound/muzzle light, and reload/abort helpers. It is client-side and partly predictive: it sends hit/block/orientation packets and draws predicted feedback while the server remains authoritative for HP.
- Overall risk verdict: **Medium-High gameplay risk, low crash risk.** No memory allocation or raw buffer work, and tier-table indexing is guarded, but the top SMG tier's reserve provably overflows its unsigned-char storage, the tier watcher can grant a free refill, reload completion imposes an extra lockout that aborting avoids, and several timers/state transitions can stick or quantize badly. One unclamped `sqrt` can produce NaN recoil.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-19 | License header | GPL notice | OK |
| 20-38 | Includes | math + 15 project headers | OK; heavy coupling, see Suggestions |
| 39-51 | Globals, `weapon_muzzle_light` | Reload/last-shot timestamps, reload flag; flash light offset along orientation | OK except null/NaN trust, S1 |
| 52-123 | `weapon_update` | Tier-change watch, shotgun incremental reload, rifle/SMG timed reload, held-LMB firing gate | F1, F2, F3, F4, F7, S4 |
| 124-141 | `weapon_recoil_anim`, `weapon_block_damage` | Per-weapon constants, default 0 | OK |
| 142-195 | Tier damage table, `weapon_get_damage` | 3x4x4 tier damage; stock fallback; unknown hit type = torso | OK indexing; see Suggestions |
| 196-217 | Tier delay table, `weapon_delay` | Tier cadence, stock fallback, default 0 | F7, S1 (0 delay for invalid gun) |
| 218-235 | `weapon_sound`, `weapon_sound_reload` | Sound pointers, NULL default | OK (callee NULL-checks, cross-file) |
| 236-250 | `weapon_spread` | Triangular random offset per axis, ADS/crouch halving | S3 |
| 251-281 | Tier recoil table, `weapon_recoil` | Base horiz/vert recoil scaled by tier share | OK except null out-params trust, S1 |
| 282-323 | Tier clip/stock tables, `weapon_ammo`, `weapon_ammo_reserved` | Magazine/reserve per tier, stock fallback | **F1** (480 reserve) |
| 324-340 | `weapon_casing`, `weapon_set` | Casing model; refill ammo/reserve, clear reload | F1, S4 |
| 341-377 | `weapon_reload`, `weapon_reload_abort`, `weapon_reloading`, `weapon_can_reload` | Start reload + packet, shotgun-only abort, reloadable count | F3, F4, S1 |
| 378-497 | `weapon_shoot` pellet loop | Free-aim refresh, spread, `camera_hit`, input/orientation packets, player/block hit handling, tracer | F5, S1, S2, S5 |
| 498-550 | `weapon_shoot` tail | Trainer record, recoil waveform/modifiers, camera shake, shot sound, casing, muzzle light | F6, S6 |

## Confirmed bugs

### [F1] M134 reserve of 480 wraps to 224 in unsigned-char storage — Severity: High; Category: overflow / silently broken feature; Location: lines 295-299, 313-316, 61-66, 334-339
Evidence: `static const int weapon_tier_stock[3][4] = { ... {72, 96, 128, 480}, ... };` assigned via `local_player_ammo_reserved = weapon_ammo_reserved(...)` (lines 65, 338), while the file itself states at lines 80-82: "local_player_ammo_reserved is an unsigned char". Cross-file: `PacketWeaponReload.reserved` is also `unsigned char` (network.h:229).
Why wrong: 480 mod 256 = 224. The clip (240) fits, the reserve does not, and the reload packet field cannot carry it either.
Trigger/specific case: Own SMG tier 4 (M134), then spawn / `weapon_set` / tier-change watch fires.
In-game/runtime effect: Player silently loses 256 reserve rounds (gets 224, less than tier 3's effective total progression suggests), HUD/reserve and any server echo of the reload packet disagree with the design table; repeated restocks keep re-wrapping.
Suggested fix: Widen `local_player_ammo`/`local_player_ammo_reserved` to `int` (or at least `uint16_t`) everywhere including saved-view struct, and either widen the reload packet field (protocol change, server must match) or clamp the sent value and stop trusting the echo for tier worlds. Add a compile-time assert that every clip/stock entry fits the storage type.

### [F2] Tier watcher grants a full refill when the store first arrives (tier -1 -> 0) or is lost — Severity: Medium; Category: logic / exploit; Location: lines 60-67
Evidence: `static int weapon_tier_last = -1; ... if(weapon_tier != weapon_tier_last) { ... local_player_ammo = weapon_ammo(...); local_player_ammo_reserved = weapon_ammo_reserved(...); weapon_reload_inprogress = 0; }` Cross-file: `smoke_ext_store_tier` returns -1 when no store heard, 0 when store heard but nothing owned (smoke_ext_store.c:284-288, smoke_ext_store.h:44-47).
Why wrong: The refill is keyed on *any* tier-value transition, not on spawn or purchase. -1 -> 0 (store sync arrives after the player already spawned and fired in a store world) refills magazine and reserve and cancels reload for free; likewise dropping to -1 on entering a non-store world refills, and any tier decrease refills. The comment intends first-spawn/mid-fight purchase, but nothing gates on either.
Trigger/specific case: Join store world, fire some rounds before store packet is received, then store sync lands with tier 0.
In-game/runtime effect: Free full restock, reload cancel; timing-dependent inconsistency between players.
Suggested fix: Track `(weapon, tier, store_received)` and only refill on tier *increase* for the current weapon or on explicit spawn/`weapon_set`; treat -1->0 as "adopt stock table without touching current ammo" (clamp ammo to clip instead).

### [F3] Completing a reload imposes an extra 0.5s fire lockout that aborting avoids — Severity: Medium; Category: gameplay/state machine; Location: lines 78-122, 361-368
Evidence: Every reload frame with gun held sets `item_disabled = window_time()` (107-110), including the completion frame; firing then requires `window_time() - item_disabled >= 0.5F` (113). But `weapon_reload_abort` sets `item_disabled = 0` (366).
Why wrong: Effective rifle/SMG reload is 2.5s + 0.5s = 3.0s, shotgun gets +0.5s after the final cock, yet aborting a shotgun reload (even one shell short) allows immediate fire. The penalty applies only to finishing, which is backwards, and disappears if the player switches tool during the final frame (107 gate), so it is also inconsistent.
Trigger/specific case: Hold LMB through a full rifle reload; first shot is 0.5s late. Compare: shotgun reload, click to abort, fire instantly.
In-game/runtime effect: Guns feel unresponsive after reload; incentivizes aborting the last shell.
Suggested fix: Don't refresh `item_disabled` once reload completes (set it to `window_time() - 0.5F` on completion, or only refresh while `weapon_reload_inprogress` remains 1 after the completion check), and make abort apply the same (or no) delay.

### [F4] Shotgun reload can stick in-progress forever if reserve hits 0 or magazine fills externally — Severity: Medium; Category: stuck state machine; Location: lines 79-99
Evidence: The only exits are inside `if(... && local_player_ammo_reserved > 0 && local_player_ammo < weapon_ammo(...))`; if either condition is false the flag is never cleared in this branch, and firing is in the `else` branch (112-122).
Why wrong: External writers exist (cross-file: network.c:1394-1396 sets local ammo/reserved from a `PacketWeaponReload` echo; restock/tier paths also write them). If the server echo sets ammo to full or reserve to 0 mid-reload, the client never finishes, never fires, and `weapon_reload` refuses to restart because `weapon_reload_inprogress` is set (345). Recovery requires the HUD abort click path (hud.c:4973-4974) or `weapon_set`/tier change.
Trigger/specific case: Shotgun reload in progress; server reload echo arrives with `ammo == clip` (or reserve 0).
In-game/runtime effect: Gun appears jammed until player clicks to abort/switches.
Suggested fix: Add a completion check outside the increment condition: `else if(local_player_ammo >= weapon_ammo(...) || local_player_ammo_reserved == 0) weapon_reload_inprogress = 0;` (with cock sound only if a shell was loaded).

### [F5] Shotgun sends 8 identical orientation packets per shot, bypassing orientation throttling — Severity: Low; Category: network/performance; Location: lines 398, 409-423
Evidence: The `PacketOrientationData` send (419-423) is inside the pellet loop (`i < 8` for shotgun); orientation does not change between pellets. Cross-file: network.c:2724-2728 throttles orientation sends by angle change, which this path ignores entirely (also for rifle/SMG, every shot).
Why wrong: 7 of 8 packets are byte-identical duplicates; SMG fire also emits up to ~16 orientation packets/sec regardless of aim change.
Trigger/specific case: Every shotgun shot; sustained SMG fire.
In-game/runtime effect: Wasted bandwidth, possible server rate-limit/ordering noise vs the throttled sender; no gameplay benefit.
Suggested fix: Hoist the weapon-input and orientation sends above the pellet loop (send once per `weapon_shoot`), or route through the same throttle state (`network_orient_last`/`network_orient_update`).

### [F6] Unclamped `sqrt(1 - y^4)` produces NaN horizontal recoil when |orientation.y| > 1 — Severity: Medium; Category: NaN propagation; Location: lines 527-533
Evidence: `horiz_recoil *= sqrt(1.0F - orientation.y^4);` then `camera_freeaim_recoil(horiz_recoil, vert_recoil);` with no clamp. Comment acknowledges the (+/-)1.0 endpoint.
Why wrong: A normalized direction should have |y| <= 1, but float rounding when aiming near-vertical, free-aim refresh (390-394), or any unnormalized orientation write can give |y| = 1.0000001, making the argument negative and `sqrt` return NaN. If `camera_freeaim_recoil` doesn't sanitize, NaN enters aim angles and can permanently poison orientation/crosshair.
Trigger/specific case: Fire while aiming straight up/down with slightly over-unit orientation.y.
In-game/runtime effect: Potentially stuck/NaN aim until respawn; at minimum a lost recoil frame.
Suggested fix: `double s = 1.0 - y*y*y*y; horiz_recoil *= sqrt(s > 0.0 ? s : 0.0);` and ideally reject non-finite orientation at shot time.

### [F7] Fire and reload timers discard elapsed remainder (frame-rate-dependent rates) — Severity: Low; Category: dt/frame dependence; Location: lines 83-98, 101-105, 114-119
Evidence: On fire, `weapon_last_shot = window_time()` (119) rather than advancing by `delay`; shotgun reload resets `weapon_reload_start = window_time()` per shell (92) and loads at most one shell per update; rifle/SMG completion is checked once per frame.
Why wrong: Effective rate quantizes to frame intervals: SMG delay 0.1s at 60fps fires every 6-7 frames (jitter makes it ~0.116s, ~14% slow); tier-4 SMG 0.0611s similarly; a 2s frame hitch during shotgun reload still loads exactly one shell and throws away the elapsed 1.5s. Low-fps players get materially lower DPS and slower reloads.
Trigger/specific case: 30fps or hitching client holding LMB with SMG; alt-tab/hitch mid-shotgun-reload.
In-game/runtime effect: DPS/reload feel varies with frame rate; competitive disadvantage on slow machines.
Suggested fix: Advance timestamps by the interval (`weapon_last_shot += delay`, clamped to not fall more than one interval behind) and loop the shotgun shell load while elapsed >= 0.5 and shells remain (with sound once).

## Suspected issues / needs runtime test

### [S1] No validation of local player, alive state, or weapon id in this file — Severity: Medium (suspected); Category: trust boundary; Location: throughout (53-122, 334-377, 379-550)
Evidence: `players[local_player_id]` is indexed unchecked everywhere; no `alive`/`connected`/health check before firing or reloading; invalid `weapon` values fall through defaults giving delay 0 (215), spread 0 (238-243), damage 0 (193) yet `weapon_shoot` still raycasts and sends `PacketHit`/`PacketBlockAction` (454-457, 476-484). Cross-file mitigations: main.c:1301-1302 only calls `weapon_update` in FPS camera mode; network.c:1382 assigns `players[p->player_id].weapon = p->weapon` (reachability of an invalid value for the local player unverified); `sound_create` NULL-checks (sound.c:636) so NULL weapon sounds are safe; `camera_hit` sets `player_id` from its own loop (camera.c:456-460) and `player_id` is `unsigned char` (camera.h:53), so hit indexing is probably safe if PLAYERS_MAX <= 256.
Why suspected: Death/spectator gating may fully cover alive state, and weapon ids may be validated on receipt elsewhere.
How to test: Die while holding LMB / during reload and check for shot/reload packets; force `weapon = 7` locally and observe fire rate/packets; check `local_player_id` before join completes.

### [S2] Block-destroy packet hardcodes height 63 while edit path checks `map_size_y` — Severity: Low (suspected); Category: coordinate/portability; Location: lines 464-484
Evidence: Edit path requires `hit.y < map_size_y` (465) but encodes `blk.z = 63 - hit.y` (471, 483); normal path has no `hit.y` upper bound before `map_damage`/`map_get` (476-488), only `hit.y > 1` for the packet and `hit.y == 0` suppression (425). Cross-file: `map_size_y` is a variable initialized to 64 (map.c:51) and the same `63 - y` idiom is used in player.c:358,424,1199,1250.
Why suspected: If map height is truly always 64 this is correct and consistent; if any mode resizes it, destroy packets target the wrong layer (negative z for y > 63).
How to test: Load/create a map with height != 64 (if supported), shoot blocks in edit and normal mode, verify destroyed layer. Fix would be `(map_size_y - 1) - hit.y` everywhere.

### [S3] Spread magnitude is up to 2x the named constant and direction is not renormalized — Severity: Low (suspected); Category: gameplay feel; Location: lines 237-250
Evidence: Cross-file: `ms_rand()` returns 0..32767 (main.c:104-106; bloodmarks.c:78). So `(ms_rand() - ms_rand()) / 16383.0F` ranges over about [-2, 2] (triangular, std ~0.82), and that offset is added independently to all three axes including Y, without normalizing `o` before `camera_hit`/`tracer_add`.
Why suspected: This may be the inherited reference formula (see pastebin comment 382-384) with constants tuned for it; but if `spread` was meant as max deviation, actual max is double, and ray length varies per pellet which may affect range/distance checks inside `camera_hit`.
How to test: Sample pellet directions at a wall for rifle/SMG/shotgun, compare angular spread vs 0.006/0.012/0.024 rad expectations; check whether `camera_hit` normalizes.

### [S4] Tier watch is a single scalar; weapon changes and timers are not reconciled — Severity: Low (suspected); Category: state consistency; Location: lines 60-67, 334-340
Evidence: Only the current weapon's tier number is remembered, not which weapon it belonged to; `weapon_set` does not reset `weapon_last_shot` or `weapon_tier_last`. Cross-file: HUD weapon switching calls `weapon_set(false)` (hud.c:4594-4596, 5547-5549), which refills, masking the scalar issue on that path; network weapon assignment (network.c:1382) does not call `weapon_set`.
Why suspected: A server-driven weapon change to a class with the same tier number would keep the old magazine size/ammo; switching rifle->shotgun also inherits `weapon_last_shot`, potentially delaying the first shotgun shot by up to the 1.0s shotgun delay from the last rifle shot.
How to test: Server-forced weapon change at equal tier; fire rifle, immediately switch to shotgun, time first available shot.

### [S5] Predicted feedback and packets fire before server confirmation, including in aim trainer — Severity: Low (suspected); Category: prediction/network; Location: lines 409-457, 461-489
Evidence: Hit sound, blood particles, damage numbers, and blood spatter are spawned on local raycast (429-452) before any server verdict; orientation/weapon-input packets are sent inside the loop even when `aimtrainer_active()` (only the hit/block consequences branch on it, 444-448, 462-463).
Why suspected: Prediction is likely intentional for feel and `network_send` may no-op offline/in trainer; but on laggy/authoritative servers this gives false hit confirmation, and if the trainer can run while connected, stray orientation/input packets could leak.
How to test: High-latency server, shoot a strafing player, compare hitmarker vs server HP; enter trainer while connected and capture packets.

### [S6] Float `window_time` precision and `(long)(time*1000)` overflow on long sessions — Severity: Low (suspected); Category: portability/time; Location: lines 39, 83, 101, 113-119, 504-509
Evidence: Timestamps are `float` seconds; cross-file `window_time` returns float (window.h:172, window.c:457-458). After ~4.5h float ulp is ~2ms, after ~18h ~8ms, quantizing the 0.0611s SMG delay and reload checks. `(long)(window_time() * 1000)` overflows 32-bit `long` (Windows) after ~24.8 days of uptime, which is UB on conversion.
Why suspected: Sessions that long are rare; effect is gradual rate jitter, not a crash in practice.
How to test: Mock/offset window time to large values and measure SMG cadence; fix by using double timestamps.

## Gameplay / physics / feel risks
- F1: top-tier SMG reserve silently 224 instead of 480.
- F2: free refill on store sync arrival; F3: +0.5s post-reload lockout vs instant abort-fire.
- F4: shotgun reload jam on external ammo writes; F7: frame-quantized DPS/reload, one shell per frame maximum.
- S3: spread up to 2x nominal, applied to vertical axis too, unnormalized rays.
- S4: first-shot delay inherited across weapon switches; S5: predicted hit feedback may lie under latency.
- Recoil waveform itself (504-525) checks out: the triangle construction is continuous at the 512/1024ms seams, movement/airborne doubling and crouch halving are applied consistently; only the NaN edge (F6) is a defect. Shot origin (eye + player_height) is consistent between ray, tracer, and muzzle light (47-50, 405-407, 494-496).

## Suggestions (not bugs)
1. Cache `&players[local_player_id]`, current weapon, and tier once per `weapon_update`/`weapon_shoot`: currently `smoke_ext_store_tier` is called via the watch, `weapon_delay`, `weapon_can_reload`->`weapon_ammo`, and repeatedly in the shotgun branch (85, 91), plus `window_time()` many times per frame. Benefit: fewer chances for mid-frame inconsistency, minor hot-path savings. Risk/effort: low.
2. Make tier tables index by an explicit weapon->row mapping (or static-assert WEAPON_RIFLE==0, WEAPON_SMG==1, WEAPON_SHOTGUN==2): correctness currently depends on enum order matching row order, guarded only by `gun >= 0 && gun <= 2` (163, 209, 264, 303, 315). Benefit: enum reorder can't silently swap gun stats. Effort: trivial.
3. Return 0 for unknown `hit_type` in `weapon_get_damage` instead of torso damage (168, 177, 184, 191), or assert: a future hit type would silently show torso numbers. Effort: trivial.
4. Remove dead computation: shotgun `t = 0.5F * bullets` (74) is never used by the shotgun branch; `min(local_player_ammo_reserved, mag_size)` in `weapon_can_reload` (376) is redundant given `mag_size - local_player_ammo`. Benefit: less confusion about intended reload time. Effort: trivial.
5. In `weapon_reload`, bail if held item is not TOOL_GUN / weapon invalid, mirroring the HUD caller (hud.c:5408-5410), so the function is safe for any future caller; same for null checks in `weapon_spread`/`weapon_recoil`/`weapon_muzzle_light`. Effort: low.
6. Use one timestamp snapshot per update and `double` for `weapon_reload_start`/`weapon_last_shot` (see S6); also reset `weapon_last_shot` in `weapon_set`. Effort: low.

## Cross-file checks
- smoke_ext_store.c:284-288, smoke_ext_store.h:44-47 — tier return contract (-1 none heard, 0 none owned): grounds F2.
- network.h:226-230 — `PacketWeaponReload` ammo/reserved are `unsigned char`: grounds F1 packet truncation.
- network.c:1392-1396 — server echo writes local ammo/reserved: grounds F4 external-write path. network.c:1382 — weapon assignment from packet: S1/S4.
- network.c:2724-2728 — throttled orientation sender and identical axis mapping (`y=orientation.z, z=-orientation.y`): confirms weapon.c mapping is correct, grounds F5.
- main.c:104-106, bloodmarks.c:78 — `ms_rand` range 0..32767: grounds S3. main.c:1301-1302 — `weapon_update` gated on FPS camera: S1 mitigation.
- sound.c:636, 739-741 — `sound_create` NULL-checks the wav: NULL weapon sounds are safe.
- camera.h:49-53, camera.c:456-460, 381-384 — hit struct, `player_id` unsigned char set from internal loop: S1.
- map.c:51 — `map_size_y = 64` variable; player.c:358,424,1199,1250 — same `63 - y` idiom: S2.
- hud.c:4594-4596, 4973-4974, 5408-5410, 5547-5549 — weapon switch calls `weapon_set(false)`, abort click path, reload key gating: F4 recovery, S1/S4.
- window.c:457-458, window.h:172 — `window_time` is float seconds: S6.
- common.h:125,128 — `min`/`max` macros double-evaluate args; all call sites here pass side-effect-free expressions, so no bug.

## Coverage statement
Read all 550 lines (1-550) in one numbered pass; block table tiles 1 to EOF with no gaps. Cross-file consultation was limited to the grep snippets listed above; no other file was read in full. Not verified: declaration type of `local_player_ammo` (only `local_player_ammo_reserved` being unsigned char is stated in-file at line 81 and corroborated by the packet struct), WEAPON_* enum values/order, PLAYERS_MAX value, whether `camera_hit` normalizes rays or bounds block coords, whether `camera_freeaim_recoil` sanitizes NaN, whether `network_send` no-ops when disconnected/in trainer, and server-side handling of reload/hit packets. Findings depending on those are labelled suspected with test steps.
