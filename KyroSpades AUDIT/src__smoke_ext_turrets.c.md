# Audit: src/smoke_ext_turrets.c
- Lines/bytes: 632 lines, 27062 bytes.
- Role: Client-side presentation of server-owned smoke-extension turrets: decodes wire aim, hides/paints the two pillar cells so they collide but are replaced visually by kv6 base/head/barrel models, animates head turn/spin, and spawns muzzle flash, tracers, fire/spin/shell sounds and ejecting casings per queued shot. It owns no damage or authoritative state; correctness depends on the wire list in `smoke_ext.c` and on map/chunk cell state.
- Overall risk verdict: **Medium.** 9 confirmed findings (F1 low documentation, F2-F4 medium, F5-F9 low) and 7 suspected (S2-S8). No direct memory unsafety was confirmed given the parser's id/level validation and map/chunk bounds guards, and the yaw decode agrees with the in-tree server pack (only the comments about its origin are wrong, F1). The real risks are pillar-cell ownership deleting a still-needed solid cell (F2/F4) and unvalidated wire coordinates/pitch (F3). Several visual state-lifecycle gaps are lower severity.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-14 | Header comment | Contract: server owns gun, wire list makes pillar solid/hidden, models optional | F1 (doc), F4 |
| 15-30 | Includes | math/stdio/stdlib/string + chunk/common/map/matrix/model/particle/smoke_ext/sound/tracer | OK |
| 31-56 | `turret_yaw/pitch/aim_rad/aim` | Pack decode to radians and client aim vector | F1, F3 |
| 57-86 | `turret_pos`, muzzle distance/seat | Wire cell to client feet; per-tier muzzle offsets | F3, S4 |
| 87-118 | Model statics, `turret_models_load`, `turret_head_height` | Load 6 kv6 once; head pivot height from base or 0.5 fallback | S2, S4 |
| 119-153 | Casing struct/constants, `turret_casing_scale` | 64-shell ring state, life/gravity/speed, tier scale | F8 |
| 154-203 | Anim struct/constants, sound statics, `turret_sounds_load` | Per-id pose/flash/spin; load 12 fire + tick + 2 shell wavs once | S2, S7 |
| 204-223 | `wrap_angle`, `move_toward`, `turret_by_id` | Angle wrap, pitch step, linear id lookup | F6, S6 |
| 224-263 | Hidden-cell state, generations, `smoke_ext_turrets_reset` | Unhide/clear pillars (paint only if same map), clear casings/anims | F2, F4, S3 |
| 264-319 | `turret_pillar_color`, `turret_hidden_sync` | Release unnamed ids, claim/move pillar cells, paint tier colour | F2, F4 |
| 320-351 | `smoke_ext_turrets_update` prologue | Generation reset, dt gate, sound load, hidden sync, 2s chunk refile beat | F3, S5, Suggestions |
| 352-416 | Anim update | Init/turn/pitch lerp, flash decay, L3 spin/roll/tick, prune unseen | F6, S3, S5, S7 |
| 417-463 | Casing physics | Age, gravity, axis-separated point collision/bounce, one shell-drop sound | F8, S4 |
| 464-532 | Shot drain | Flash/spin kick, muzzle flash particles, tracer, fire sound, casing eject | F3, F9, S8 |
| 533-556 | `turret_casings_render` | Tumbling scaled casing models | F5 (caller gate), S4 |
| 557-583 | `smoke_ext_turrets_render`, base | Early-out, model load, casings, per-turret visibility point, base seat | F5, F3 |
| 584-632 | Head/barrels render | Aim pose, L3 offset seats, barrel roll; matrix push/pop balanced | F7, S3, S4 |

## Confirmed bugs
### [F1] Yaw-pack origin comments are wrong; client decode and in-tree server pack agree — Severity: Low; Category: documentation/contract
- Location: lines 33-38; also `smoke_ext.h:83` and `td_server.c:4660-4667`.
- Evidence: comments in all three places say `128 steps around the circle (0 = wire +Y, positive toward +X)`, and the client decode `pack * (TAU/128) - TAU*0.5f` with `x=sin(yaw)*cp, z=cos(yaw)*cp` indeed maps pack 0 to client -Z = wire -Y, not +Y. But the server pack is `deg=atan2(dx,dy); q=floor((deg+180)*128/360+0.5)&127` (`td_server.c:4663-4667`): wire +Y (deg 0) packs to 64, +X (deg 90) to 96, -X to 32, -Y (deg 180) to 0.
- Why wrong: only the documentation. Client pack 64 gives yaw 0, aim (0,+1) client (x,z) = wire +Y; pack 96 gives yaw +90deg, aim +X — exactly the server's targets. Decode and pack are mutual inverses; pitch is likewise consistent (server clamps pitch q to 0..127, `td_server.c:4669-4678`). Do NOT drop the `- TAU*0.5f` term: that would rotate every turret head/tracer/muzzle 180 degrees away from its target.
- Trigger/specific case: no in-tree runtime trigger. A maintainer or external server implementing the documented `0 = +Y` origin would be 180 degrees off from this client.
- In-game/runtime effect: none with the in-tree server; misleading contract for future/external implementations.
- Suggested fix: correct the three comments to `64 = wire +Y, 0 = wire -Y, 96 = +X, positive toward +X` (or change server pack and client decode together if a canonical 0=+Y origin is wanted).

### [F2] Pillar-cell ownership is per-turret-slot, not per-cell: overlapping cells get deleted while still needed — Severity: Medium; Category: logic/state ownership, collision
- Location: lines 276-318, esp. release 282-293 and per-cell claim 300-317.
- Evidence: release unconditionally `map_set(...,0xFFFFFFFFu)` (air) + unhide for a departed id; claim loop `if(hidden_live[t->id][j] && cells match) continue;` never re-asserts a cell another turret cleared. Within one turret, old cells are cleared and new claimed interleaved per `j`.
- Why wrong: no reference count / set difference. Two triggers: (a) Same id moves up one layer, z 10->9: old cells y={53,54}, new {54,55}; j=0 clears 53, claims 54; j=1 then clears its old 54 to air/unhidden and claims 55 — final pillar lower cell 54 is air. (Reverse move works, which makes it intermittent.) (b) Two ids share a cell (same column, z differing by 1, or identical position): when one leaves/moves, it airs/unhides the shared cell; the survivor's slot still matches, so it never repaints/re-hides.
- Trigger/specific case: wire list re-names an id one layer higher, or overlapping turrets then one is removed. Protocol-legal input; parser does not forbid it.
- In-game/runtime effect: visible hole where the pillar block should be hidden-but-solid, model floats over air, players/bullets pass through the pillar base until the turret moves again or is re-listed at a different cell.
- Suggested fix: two-phase sync — compute the full desired cell set first; release only cells not in the desired set; then claim all desired cells (or refcount cells). At minimum, in the claim loop check membership of old cell in the new pair before clearing it.

### [F3] Wire coordinates and pitch_pack are unvalidated in this file — Severity: Medium; Category: untrusted input/edge cases
- Location: lines 41-43, 63-67, 296-313, 342-350, 477-502, 563-567.
- Evidence: `*y = 63.0f - (float)t->z;`, cells `{t->x, 63-(int)t->z, t->y}` / `{t->x, 64-(int)t->z, t->y}`, pitch `pack*(160/127)-80` degrees with no clamp. Cross-file: `x,y` are `int16_t`, `z/yaw_pack/pitch_pack` are raw `uint8_t` (`smoke_ext.h:80-84`); parser validates only id!=0 and level 1..3 (`smoke_ext.c:206-220`).
- Why wrong: z=0 makes the upper pillar cell y=64 (out of a 64-high map) and feet at the map ceiling; z>63 puts feet/pillar below the map; x/y can be far outside the map (model, muzzle sound, tracer and particles still emitted there; `map_object_visible` at `map.c:119-121` only rejects x<=0 && z<=0). pitch_pack 128..255 yields 81..241 degrees: aim flips through vertical, head/muzzle/tracer point backward/up. `hidden_live` is still set for out-of-bounds cells, so the 2s beat calls `chunk_refile_cell` with those coordinates (guarded: `chunk_block_update` bounds-checks at `chunk.c:1601-1604`, so that is churn/no-op, not memory unsafety; but render passes large positive coords via `kv6_calclight` to `map_sunblock`, whose bounds were not verified, see S6). Mitigating: `map_set` (`map.c:897-899`) and `chunk_set_cell_hidden` (`chunk.c:445-447`) bounds-check, so pillar paint/hide itself is not a memory bug; id<256=SMOKE_MAX and level 1..3 make `anims[t->id]`, `named/seen[t->id]` and `fire_sounds[level-1]` safe.
- Trigger/specific case: buggy/malicious server sends z=200, x=30000, or pitch_pack=255 for one gun.
- In-game/runtime effect: floating/buried/invisible-but-shooting turret, shots shown from outside the world, possible chunk-refile churn on invalid cells; a turret claimed over pre-existing terrain also overwrites it and later airs it (see F4).
- Suggested fix: clamp/reject at parse or at use: require z in 1..63 (both pillar cells in-map), x/y inside map bounds, pitch_pack<=127, yaw_pack<=127 (yaw >127 is geometrically a duplicate direction; `wrap_angle` absorbs the full-turn representation difference, so this is canonicalisation, not a jump). Skip render/shot-show for rejected guns.

### [F4] Hidden sync only acts on cell change: external pillar changes and tier colour are never healed — Severity: Medium; Category: logic/stuck state
- Location: lines 300-317; header rationale lines 6-10.
- Evidence: `if(hidden_live && same cell) continue;` — no re-check of actual map solidity, hidden flag, or `turret_pillar_color(t->level)`. Release/claim never saves the cell's original colour; release always writes air `0xFFFFFFFFu`.
- Why wrong: the header promises the wire list keeps the pillar solid/hidden "whatever becomes of the packets", but if a later block-action/dig packet airs the pillar cell (or the hidden flag is cleared elsewhere), sync sees its own bookkeeping match and does nothing; the 2s refile beat (342-351) only remeshes, it does not re-hide or repaint. Likewise a level change at the same cell keeps the old tier's pillar colour (dig crumbs/spade burst colour stale). And if claim overwrote a genuine terrain block, removal deletes it rather than restoring it.
- Trigger/specific case: turret stands, pillar cell is dug/block-actioned to air; or turret upgrades 1->3 in place.
- In-game/runtime effect: invisible collision loss / floating model for as long as the gun stands at that cell; wrong-colour debris after upgrade; terrain hole after removal where the pillar had overwritten real blocks.
- Suggested fix: on the refile beat (or every sync, if cheap enough via `map_get`/`chunk_cell_hidden`), re-assert hide+paint for live cells whose actual state differs, including colour; save/restore original colour only if the design intends claim-over-terrain to be reversible.

### [F5] Live casings vanish the moment the turret count hits zero — Severity: Low; Category: visual/state
- Location: lines 558-561 vs casing update 421-463.
- Evidence: `if(smoke_ext_turret_count() == 0) return; turret_models_load(); turret_casings_render();` while update comments "The shells fly on their own, gun or no gun".
- Why wrong: update keeps simulating casings after the last gun leaves, but render early-outs before drawing them (and before loading models, so if the last gun leaves before the first render after a shot, the casing model is never loaded either).
- Trigger/specific case: last turret destroyed/removed within 5s of firing.
- In-game/runtime effect: all airborne shells pop out of existence instead of falling and dropping.
- Suggested fix: render casings (and load models if any casing is live) before the count early-out, or gate on `count==0 && no live casings`.

### [F6] Head yaw accumulates unbounded while tracking; wrap_angle cost/precision degrade — Severity: Low; Category: numeric/long-session
- Location: lines 205-209, 371-379.
- Evidence: `delta = wrap_angle(target_yaw - a->yaw); a->yaw += step;` — `a->yaw` itself is never wrapped (only snapped to target when within one step); `wrap_angle` is a `while` loop adding/subtracting TAU.
- Why wrong: a gun continuously tracking a circling player in one direction grows yaw without bound (max 4 rad/s). `wrap_angle(target-a->yaw)` then loops once per accumulated revolution every physics step, and float ulp at large yaw eventually exceeds the per-step turn (ulp ~0.03 rad at 1 day of max-rate turning, ~0.25 rad at a week), causing jitter/stall. Pitch does not have this problem.
- Trigger/specific case: hours-long session with a turret rotating predominantly one way without ever catching up and snapping.
- In-game/runtime effect: gradually coarser head aim, rising per-step CPU in wrap loops; no crash.
- Suggested fix: `a->yaw = wrap_angle(a->yaw)` after stepping, and/or make wrap_angle O(1) with `fmodf`/remainder.

### [F7] Level-3 barrels are coupled to the head model loading — Severity: Low; Category: asset-failure handling
- Location: lines 592-629.
- Evidence: barrels render is nested inside `if(head->voxel_count > 0 && a->live)`.
- Why wrong: if `TurretHeadMG3.kv6` is missing/corrupt but `TurretMG3Barrels.kv6` loaded, barrels (and their spin, the tier's main tell) are skipped, contradicting the per-model "missing file leaves the gun that much less visible" design (lines 10-12). Same nesting also hides barrels whenever anim is not yet live (see S3).
- Trigger/specific case: partial asset pack.
- In-game/runtime effect: headless, barrelless L3 (base only) despite barrels being available.
- Suggested fix: hoist barrel rendering out of the head-model check, computing aim/seat independently.

### [F8] Casing collision is destination-point only: tunneling and corner clipping — Severity: Low; Category: physics
- Location: lines 434-462.
- Evidence: per axis, `if(mv != 0 && !map_isair(c->x+mvx, c->y, c->z)) { mv=0; v=-v*0.6; }` using the other axes' old coordinates; no radius, no substep, no surface snap, no friction/rest state.
- Why wrong: only the destination cell is tested, so a step longer than a cell tunnels through a 1-block floor/wall; diagonal motion can clip corners because axes are tested against stale coordinates; the point shell visually sinks into walls by its model radius; resting shells micro-bounce/slide with restitution 0.6 and no friction. Eject speed is ~11 blocks/s horizontally (level-3 throw magnitude sqrt(1.25)*10), safe at small fixed steps, but gravity 32/s^2 gives vy>60 after a ~56-block fall, i.e. >1 block/step at the verified 1/60s physics step.
- Trigger/specific case: casing ejected from a high turret/cliff falls most of the map height, or lands exactly on a corner.
- In-game/runtime effect: shell passes through floor and falls out of the world for its remaining life, or jitters/slides instead of settling; shell-drop sound may trigger on wall/ceiling contact, once only.
- Suggested fix: substep casing motion so no substep exceeds ~0.5 block (or raycast the segment), test axes with updated coordinates, add small radius/friction and a rest threshold.

### [F9] Unknown-id shots are dropped despite the 'waits' comment; shot show uses drain-time state — Severity: Low; Category: logic/state
- Location: lines 417-420, 465-502; queue in `smoke_ext.c:48-51,233-238,502-509`.
- Evidence: comment `A shot for a gun the state never named waits for the five-second refresh`, but `while(smoke_ext_shot_pop(&id)) { t=turret_by_id(id); if(!t) continue; ... }` pops and discards it at the next physics tick; the queue stores only the id, so aim/level/position are read from the turret as listed at drain time. The queue is bounded: `SHOT_QUEUE_MAX 16`, push drops when full, so the drain is at most 16 shows per update (not unbounded).
- Why wrong: a shot arriving before the first list, or before a refresh that re-names the gun, is lost rather than held; a shot queued before a list replacement is shown with the replacement gun's aim/level/position, contradicting `the show goes where the damage went` (417-419).
- Trigger/specific case: TurretShot for an id not in the current list, list arriving afterwards; or shot + list-refresh in one batch with changed aim.
- In-game/runtime effect: missing muzzle/tracer/sound/casing show, or a show at the wrong seat/direction; damage itself is server-side.
- Suggested fix: hold unknown-id shots with a short expiry (or snapshot aim/level/pos in the queue entry), or correct the comment to state the explicit drop. The per-step burst is already capped by the 16-entry queue.

## Suspected issues / needs runtime test

### [S2] Model/sound load-once flags are set before loading and never retry — Severity: Low; Category: resource lifecycle — suspected
- Location: 99-110, 188-203, 334, 481. Evidence: `turret_models_tried=true; kv6_reload(...)...`, `sounds_loaded=true; sound_load(...)...`. Cross-file: `sound_load` early-returns when sound is disabled (`sound.c:981-984`).
- Why suspected: if first update runs while sound is disabled/not yet initialised, all turret sounds stay empty for the session even after enabling sound; likewise models missing at first turret (or a later resource-pack switch) never reload. Also shots fired before the first render use `turret_head_height` fallback 0.5 (base not yet loaded), so first muzzle/casing seat can be offset from later ones.
- Test: make sound unavailable at the first update, initialise it later, trigger turret fire; remove/restore a kv6 mid-session. Fix: only set loaded flags on success, or reload on sound-enable/pack-change hooks; load models in update before shot drain.

### [S3] Render/update ordering and id-reuse pose carry-over — Severity: Low; Category: state lifecycle/feel — suspected
- Location: 244-263, 353-368, 558-596. Evidence: render has no generation check and draws base regardless of `a->live`, head only if live; anim inits only when `!a->live`; spin/roll/tick/flash persist across level/position changes for a still-listed id. `smoke_ext_turrets_reset` also does not update `turret_connection_generation`, so an external reset is repeated by the next update (no external caller was found in the greps).
- Why suspected: a frame rendered after reconnect/map/list change but before the next physics update can show new bases with no heads, old casings, or a reused id's old head pose; a teleported/upgraded gun lerps its head from the old aim and keeps old barrel spin (spin only decays while level==3, 389-411).
- Test: instrument frame order on join/reconnect; teleport/upgrade a gun in place. Fix: generation-check in render or snap anim on position/level discontinuity.

### [S4] Seat geometry may put casings inside the pillar and L3 parts off the aim frame — Severity: Low; Category: visual/physics — suspected
- Location: 63-67, 114-118, 481-487, 516-530, 600-624, 551/579/609.
- Evidence: casing seat is column centre `(px, hy, pz)` where pillar cells span client y `py..py+2`; if `turret_head_height()` (base zsiz*scale-0.1) is <2, the seat is inside the solid pillar and F8's zero-the-move bounce traps it flipping velocity in place for 5s. L3 head seat uses yaw-only forward `(sin,cos)*0.25` and world +0.75 up (comment claims aim frame), barrels +0.18/+0.05, muzzle seat_up is world-up; at pitch near +-80deg these seats diverge from the pitched model. `kv6_calclight((int)px,(int)py,(int)pz)` samples light inside the pillar cell, and `(int)` truncates toward zero for negative casing coordinates.
- Test: print actual base zsiz/scale/head_height; screenshot L3 at extreme pitch; watch casing spawn. Fix: offset casing seat outside the column/along aim frame, sample light above the pillar, use floorf for cell coords.

### [S5] dt is only checked `<=0`: NaN/huge dt poisons state — Severity: Low; Category: numeric/defensive — suspected
- Location: 332, 342-411, 425-462. Evidence: `if(dt <= 0.0f) return;` passes NaN; spin tick re-arms with a single `a->tick += TAU/(spin*2)` (406) and roll wraps once (393-394).
- Why suspected: caller passes fixed `PHYSICS_STEP_TIME` = 1/60 (`main.c:2961,2975`), so normal play never sees this; but NaN dt would make refile_beat/casing age/spin/roll NaN permanently (casing never expires, `(int)NaN` in calclight is UB), and a huge dt leaves tick negative so the spin click fires every step while catching up. 
- Test: unit-call update with NaN/1.0 dt. Fix: `if(!(dt>0) || dt>0.25f) dt=clamp/return;` and loop/clamp tick re-arm.

### [S6] Unchecked `smoke_ext_turret_get` NULL and two unverified callee bounds — Severity: Low; Category: defensive/concurrency — suspected
- Location: 218-220, 278-279, 295, 357-358, 564-565, 439-453, 551/579/609/625.
- Evidence: every `smoke_ext_turret_get(k)` result is dereferenced without a NULL check, though the API returns NULL out of range (`smoke_ext.c:477-484`); count/get are re-evaluated per loop iteration. Verified guarded: `map_set` (`map.c:897-899`), `chunk_set_cell_hidden` (`chunk.c:445-447`), `chunk_refile_cell` via `chunk_block_update` (`chunk.c:1601-1604`). Not verified: `map_isair_nolock` bounds (casing probes pass float coords implicitly truncated to int, possibly outside the map) and `map_sunblock` bounds (`kv6_calclight`, `model.c:384-388`, only rejects negative coords, so F3's large positive coords reach it).
- Why suspected: safe if list mutation and update/render are strictly same-thread and count/get stay consistent; a concurrent packet replace between count and get would crash. Async chunk meshing may also briefly see unhide-before-air / hide-before-paint intermediates (249-254, 286-313).
- Test: confirm threading model for packet parse vs physics/render; read `map_isair_nolock`/`map_sunblock` guards. Fix: cache count, NULL-check get, validate coords per F3.

### [S7] `flash` timer and `locked` flag have no visual consumer — Severity: Low; Category: dead feature — suspected
- Location: 82 (header field), 160, 364, 383-386, 469; render 558-632 never reads `a->flash` or `t->locked`.
- Why suspected: muzzle flash is shown via particles, so `flash` may be vestigial; but a parsed `locked` ("gun is on a walker") with no indicator in this file may be a silently missing tell. A whole-src grep found no client `->locked` consumer (only the parser assignment at `smoke_ext.c:217`; `td_server.c` hits are the server's own struct).
- Test: check design/XRSpades reference for lock indicator and flash model. Fix: draw them or remove the dead state.

### [S8] Tracer starts ~12 blocks ahead of the muzzle — Severity: Low; Category: visual — suspected
- Location: 499 `tracer_add(1, mx,my,mz, fx*48, fy*48, fz*48)`; cross-file `tracer.c:87-91` sets origin `x + dx/4`.
- Why suspected: that offset (12 blocks along aim) is presumably the player-tracer convention to skip the shooter's view; for a turret it leaves a visible gap and can start the tracer past a close target/wall.
- Test: watch turret fire at a wall 5 blocks away. Fix: turret-specific tracer entry/offset if the gap is not intended.

## Gameplay / physics / feel risks
- Aim feedback points the right way with the in-tree server (F1 is documentation only). F2/F4 affect real collision of the pillar, not just visuals; F3 admits invalid-coordinate guns; F9 can drop/misplace the shot show. F8/S4 govern whether casings read as physical. Head turn is linear 4 rad/s with exact snap (371-381), pitch likewise; diagonal turns are ~1.41x faster in magnitude, and pose updates at the fixed 1/60 physics rate with no turret render interpolation in this file (a render-interpolation setting exists, `main.c:3053-3055`, but no previous turret pose is kept), so judder is possible when render rate differs. Spin kick/decay/tick numbers are internally consistent; tick sound is seated at the feet (`turret_pos`, 402-405), not the head. No dt-dependence beyond the fixed-step assumption except S5; casing bounce restitution is frame-step dependent in effect (F8).

## Suggestions (not bugs)
1. Cache `smoke_ext_turret_count()` per loop and/or add an id-iteration API: count/get each scan 256 slots (`smoke_ext.c:470-484`), so hidden-sync+anim+render loops are O(N^2) (~390k slot checks/step at 255 turrets, plus per-shot `turret_by_id`). Benefit: hot-path headroom; risk: low, mechanical.
2. Stagger or stop the 2s refile beat once a chunk is confirmed meshed, and dedupe cells per chunk: currently up to ~510 cells x 7 `chunk_block_update` calls every 2s forever (the work queue dedupes by chunk at `chunk.c:1605-1609`, so this is call/queue churn more than 3570 remeshes). Benefit: fewer remesh spikes; risk: reintroduces the lost-rebuild bug it heals if stopped too eagerly.
3. Add a deinit/reload path for the 6 kv6 models and 15 wav buffers (currently load-once, never freed): enables pack switching (S2) and clean shutdown; risk: must match kv6/sound ownership rules, unverified here.
4. Replace magic seat/muzzle numbers with named per-tier table and use `floorf` for calclight cells: benefit: S4-type seat bugs become auditable; risk: transcription errors, mitigate with screenshots.
5. Add casing friction/rest and a small spawn offset along the ejection side vector: benefit: shells settle believably even before F8 substepping; risk: diverges from XRSpades reference feel.

## Cross-file checks
- `smoke_ext.h:24` SMOKE_MAX=256; `:76-85` turret fields (id 1..255, level 1..3, x/y int16, z/yaw/pitch uint8; yaw comment wrong per F1) — judged F1/F3 and array-index safety.
- `td_server.c:4663-4678` server yaw/pitch pack: yaw 64=+Y/96=+X/0=-Y, pitch clamped 0..127 — F1 (decode agrees, comments do not), F3 (external servers need not clamp/mask).
- `smoke_ext.c:197-224` parse_turrets validates id/level only, stores raw x/y/z/packs, duplicates by id overwrite in `fresh[id]` — F3, F2 trigger legality.
- `smoke_ext.c:48-51,233-238` shot queue max 16, push drops when full; `:65-88` generation counter and reset clearing the queue; `:470-484` count/get scan + NULL return; `:502-509` shot pop — F9/S6, performance suggestion.
- `main.c:2961,2975` update called with fixed PHYSICS_STEP_TIME=1/60; `main.c:515` render in world pass — S3/S5/F8.
- `map.c:50-52` map 512x64x512; `:119-121` map_object_visible is only `!(x<=0 && z<=0)`; `:843-845` map_isair forwards to locked/nolock variant (nolock bounds not seen); `:897-908` map_set bounds-checks, 0xFFFFFFFF=air; `:1073-1075` map_generation — F3/F4/S6.
- `chunk.c:435-443` chunk_cell_hidden exists and bounds-checks; `:445-461` chunk_set_cell_hidden bounds-checks and refiles; `:467-475` chunk_refile_cell fans out to 7 `chunk_block_update` calls, guarded at `:1601-1604` — F3/F4/S6, suggestion 2.
- `model.c:384-388` kv6_calclight only rejects negative coords before `map_sunblock` (bounds not seen) — F3/S6. `sound.c:739-741` sound_create; `:981-984` sound_load early-return if disabled — S2. `tracer.c:87-91` origin offset dx/4 — S8. `particle.c:733` flash particle entry — shot show. Whole-src grep: no client `->locked` consumer — S7.

## Coverage statement
- Read every line of `src/smoke_ext_turrets.c`, lines 1-632 (632 lines, 27062 bytes), in one numbered pass; block table above tiles 1-632 contiguously. Batched cross-file greps consulted the snippets listed above; no other file was read whole.
- Could NOT verify: kv6 asset dimensions/pivots and `kv6_reload/kv6_render` semantics, `map_isair_nolock`/`map_sunblock` bounds, packet-parse threading, whether an external server follows the documented (wrong) yaw origin or the in-tree implementation, and whether `locked` is intended to have a tell. No runtime test was performed; suspected items state how to test.

## Verification pass 1
- Source lines re-read: 632; findings checked: 16 (F1-F8, S1-S8); corrections: (1) F1 rewritten — false-positive High yaw bug downgraded to Low documentation, decode+server pack proven inverse, dangerous fix removed; (2) verdict Medium-High -> Medium with counts 9 confirmed/7 suspected and coverage-row ID refs updated; (3) S1 promoted to F9, shot-queue bound 16 verified and unbounded-drain claim removed; (4) F3 chunk-refile guard verified, yaw>127 phrase corrected, kv6_calclight/map_sunblock note added; (5) S6 callee guards updated (chunk verified, map_isair_nolock/map_sunblock remain unverified); (6) S5/F8 fixed 1/60 physics step verified; (7) S7 no-client-locked-consumer verified, S2 test wording and F5 model-load parenthetical clarified; (8) gameplay/cross-file/coverage sections made consistent (server pack truth now verified) and suggestion 2 chunk-queue dedupe noted.
- False positives removed/downgraded: F1 (High logic -> Low documentation).
- Missed findings added: None (F9 is the promoted S1, not a new finding).
- Coverage fixes: None needed; table already tiled 1-632 contiguously (only finding-ID refs in two rows updated under corrections 2-3).
- Remaining unverified: kv6 asset dimensions/pivots, map_isair_nolock/map_sunblock bounds, packet-parse threading, external-server yaw-origin choice, locked-tell design intent; no runtime test.
