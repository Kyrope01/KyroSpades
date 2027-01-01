# Audit: src/td_server.c
- Lines/bytes: 11893 lines, 410458 bytes. Role: embedded loopback ENet tower-defense host for up to 4 seats: map/core serving, settings and score files, horde steering/specials, boss, store, sentries, grenades/acid, trails, packet handling for host and guests, and service-thread start/stop. It is the authoritative simulation/economy for the mode while trusting several client reports (position, Hit, block edits) by design.
- Overall risk verdict: **High**. The simulation code is generally bounds-conscious, but untrusted packet numbers can reach signed-overflow/float-to-int UB, and several client words (Hit, BlockAction/Line, ExistingPlayer, chat cheats, grenade relay) lack rate/reach/permission checks that make trivial cheating and desync possible for any connected seat. Several gameplay systems (healer following, guest reload/class-swap) silently do not work as described (including `/difficulty easy` itself, F35).
- Verification pass 1 counts: 41 confirmed (F1-F41), 9 suspected (S2-S5, S7-S11).

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-102 | Header/includes | Design summary, includes | OK |
| 103-350 | Constants/tuning tables | Finite checks, specials, guns/spades, front colours | F1 |
| 351-501 | Store catalogue/turret tuning | 38 items, difficulty scales, purse state | F26, S8 |
| 502-790 | Core state structs | Player/zombie/turret/seats/store/core/trail state, tier lookup | F15, S2 |
| 791-959 | Wire writers/chat | ENet send/relay helpers, system chat | F8, F40, F41 |
| 960-1181 | Settings parser | Python-lite core/spawn positions beside map | F25 |
| 1182-1450 | Score book | Load/save/note/foul best-wave file | F18 |
| 1451-1851 | Core zone/column/command | Zone test, build/erase/air column, `/core`, map-advance hook | F2, F10, F33 |
| 1852-1937 | Map+StateData send | Handshake, map chunks, CTF state pointing at core | F34 |
| 1938-2260 | Land index/spawn | Land bitset, random location, defender spawn, player spawn/HP | F12, F30 |
| 2261-2650 | Zombie lifecycle/input | Spawn/dress/kill, seat bite, host position/orientation | F1, F2, F13 |
| 2651-2980 | Heel prints/dig lead | Pack following prints, spade dig licences/flight | F23 |
| 2981-3242 | Teleport/bite | Pinned-pack teleport, tank hurt, zombie bite | F11 |
| 3243-3642 | Hunt/breaker | Hunt vote, spitter nearest, healer shadow, breaker, hunt tick | F9, F28 |
| 3643-4121 | `td_steer_zombie` | Pack/field steering, separation, stuck/dig/teleport clocks | F9, F22 |
| 4122-4260 | Hit/restock | Client Hit word damage, restock, guest HP | F3, F24 |
| 4261-4655 | Store | Core mend, apply host/guest, shelf, `/buy`, `/dosh` | F5, F24, F26 |
| 4656-4927 | Turret support | Aim packing, ground/chain BFS, pillar cells, price | F14, S5 |
| 4928-5229 | Turret place/state | Aim ray, sight/targets, place/upgrade/remove, state send | F14 |
| 5230-5399 | Ground watch/turret tick | Diagnostics, support check, scan/fire | F14 |
| 5400-5618 | Boss/acid data | Tuning constants, boss/acid/nade structs | S2 |
| 5619-5827 | Boss ground/smoke/acid book | Ground read, smoke, stroke, acid booking/hurt | F16, F23 |
| 5828-6086 | Acid explode/tick | Pool paint/melt/restore, beat damage | F16 |
| 6087-6344 | Arcs/healer | Boss/spitter arcs, healer beds/mend | F28 |
| 6345-6654 | Spitter/leaper | Spit warning/shot, coil/perch/pounce flights | F27, F28, F37 |
| 6655-6922 | Brute/head/blast LOS | `/brute`, head booking, voxel DDA, blast damage | F5, F15 |
| 6923-7230 | Boomer/head burst | Wick/blink, chained blast queue, turret bite, head explode | F29 |
| 7231-7581 | Boss body | Crush, spawn composition/HP, hurt/fury ledger, turret-vs-boss | F15 |
| 7582-7741 | Boss wire packs | Full/move/damage smoke subs | F15 |
| 7742-8098 | Grenade simulation | Clip, ball hit, bounce sim, rocket impact, explode/crater | F7 |
| 8099-8277 | Grenade booking | Client throw/RPG validation and fuse booking | F1, F7, F39 |
| 8278-8893 | Boss tick | Heat, phases, flee/fury, movement/ground/roll, sends | F15, F22 |
| 8894-9026 | Boss shot/command | Eye ray vs balls, host/guest shot, `/boss` | F5, F15 |
| 9027-9129 | Store state send | Smoke sub 6 purse/wave/core/owned/prices | F24 |
| 9130-9323 | Trails | Waypoint compression, path packets, route reading | F17 |
| 9324-9650 | Horde host tick | Clear wave, boss/special planning, phase chat/pay, due spawns | F21, F38 |
| 9651-9872 | World update/tick | 10 Hz update, 60 Hz steer/physics/teeth/subsystem order | F1, F22, F36 |
| 9873-9992 | Guest spawn | ExistingPlayer parse, seat rise, host told to newcomer | F6, F20 |
| 9993-10494 | Pie/teamplay/chat helpers | Pie rings/menu, ESP marks, `/pm`, pingmark, ping relay | F31, S4 |
| 10495-10899 | Guest packet handler | Guest chat commands, grenade/weapon/hit/tool/pos/ext/block | F3-F8, F19, F35, F40 |
| 10900-11349 | Host packet handler | Host chat/pos/input/hit/reload/join/team/block/grenade | F3-F8, F19, F35 |
| 11350-11503 | Service thread | Fixed-step catch-up, ENet connect/receive/disconnect | F20, F22 |
| 11504-11527 | Column loader | libvxl column bitmask for horde | OK (512x64 contract) |
| 11528-11635 | Release/stop | Free map, reset most state, join thread, destroy host | F20, F39 |
| 11636-11893 | Start | Load map/settings/core/horde, encode/compress, ENet host, thread | F20, F34, S3 |

## Confirmed bugs
### [F1] Finite checks accept infinity — Severity: Critical; Category: untrusted input/UB
- Location: 119-129, used 2626, 2641, 10674-10701 guest position/orientation, 8115, 9786, 9805.
- Evidence: `return (bits & 0x7fffffffffffffffULL) <= 0x7ff0000000000000ULL;` and float `<= 0x7f800000u`.
- Why wrong: masked bits equal to the exponent-all-ones/mantissa-zero pattern are exactly ±Inf; `<=` admits them. NaN check is correct, finite is not.
- Trigger: Position/Orientation/Grenade packet containing Inf (or huge finite, see F2). Orientation length becomes Inf, passes, and orientation component becomes NaN (Inf/Inf) and the others 0; grenade velocity Inf gives NaN direction/landing; zombie/player Inf position is not killed by the post-step check at 9786/9805 because it also uses this predicate, then bite/steer `floorf(Inf)` conversions are UB.
- Effect: poisoned body state, possible crash/UB, invisible/untargetable player or walker, NaN packets relayed.
- Suggested fix: use `<` not `<=` in both finite predicates; add unit vectors for ±Inf/NaN/max-float.

### [F2] Untrusted coordinates reach signed overflow and float-to-int UB — Severity: Critical; Category: memory/UB
- Location: 1472-1484 (`td_core_zone_cell`), 10786-10801/11230-11244 packet coords, 10862/11302 line coords clamped only to ±1000000 by 1460-1466, 5259-5261 ground watch, position handlers 2621-2650/10674-10701.
- Evidence: `int dx = x - td_core_x; ... return dx*dx + dy*dy + dz*dz <= 25;`
- Why wrong: packet `x=INT_MAX` overflows subtraction; even line-clamped `x=1000000` squares to 10^12 in signed int. Finite position `1e30` passes F1-style checks and later `(int)floorf(pos)` in steer/bite/acid/boss code is UB.
- Trigger: one BlockAction/BlockLine with extreme coords, or PositionData `(1e30,0,0)`.
- Effect: UB/crash, wrong veto decisions under wrapping builds.
- Suggested fix: range-check coords to world bounds (or a small margin) before zone/watch math; use int64 for differences/squares; reject positions outside e.g. [-64,576]x[-64,576]x[-64,128].

### [F3] Hit word is an unauthenticated damage oracle — Severity: High; Category: gameplay exploit
- Location: 4134-4190.
- Evidence: gun branch checks only `tool == TD_TOOL_WEAPON`, then `dmg = gun->damage[value] + bonus; td_hurt_zombie(...)`. No cadence (`next_shot` unused here), ammo, range, LOS, orientation, or alive check for seat 0; spade branch likewise has no swing cadence.
- Why wrong: comment says client ray is truth, but server still must bound rate/plausibility; otherwise packet rate is fire rate.
- Trigger: spam Hit/spade packets naming any zombie id with head band (value 1), including while host dead/bench, from across the map/through walls.
- Effect: instant wave clear, bounty farming, boss-adjacent economy break (zombies only).
- Suggested fix: per-seat next-shot using gun delay, alive/spawned/pos-known checks, max range and coarse LOS/aim-cone check; decrement/validate magazine server-side or at least reload state.

### [F4] Block build/dig anywhere, infinite blocks, bedrock diggable, spoofed relay — Severity: High; Category: exploit/desync
- Location: guest 10775-10894, host 11222-11334.
- Evidence: handlers check core zone and `can_build`, then set/setair and `td_send_raw(data,len)`. No reach from body, tool check, rate limit, block-count decrement, action enum validation (non-build = destroy in world but relayed raw), or rewrite of `data[1]` player id. Host branch lacks even alive check (guest has alive only). `z=62` bedrock is setair-able.
- Trigger: BlockAction at any cell (e.g. under core-adjacent turret ground exception, map floor, zombie spawn), repeated; BlockLine across map.
- Effect: griefing/infinite fortification, sealing bypass via line sampling (steps capped 1023 at 10849-10854, so a >1023 span is sampled while clients receive original line packet and draw every cell: server/client/horde desync), avatar-id spoofing in relay.
- Suggested fix: validate action∈{0,1}, alive+tool+reach (≤~8-10) + rate, decrement blocks/refund digs per rules, forbid z≥62, rewrite id byte, reject/clip lines to true cell list actually applied and relay only applied cells.

### [F5] Cheat/world commands available to every seat without permission — Severity: High; Category: exploit
- Location: guest chat 10582-10626, host 11011-11055; commands at 4632 dosh, 6664 brute, 8994 boss, 1732 core, 10505 difficulty, clearwave inline.
- Evidence: any guest can `/dosh`, `/clearwave`, `/difficulty`, `/core`, `/brute`, `/boss`/`/bossclear`. Only dosh/clearwave/difficulty foul score; brute/boss/core do not.
- Trigger: guest repeatedly `/brute tank`, kills it for bounty (off-ledger, 6751), or moves core, clears wave after fouling once, spawns/clears bosses.
- Effect: economy/score/wave integrity loss in co-op; “host owns world” comment at 10588 is not enforced.
- Suggested fix: host-only (seat 0) for cheat/world commands, or explicit debug flag; foul score for brute/boss/core if retained for guests; cooldown/cap for brute.

### [F6] ExistingPlayer/ChangeTeam is a free heal+teleport respawn — Severity: High; Category: exploit/state
- Location: guest spawn 9883-9992, host join 11141-11163, change team 11203-11221.
- Evidence: spawn unconditionally sets alive, full HP, defender-spawn position, weapon/tool from packet. No check that seat was dead, joining, or respawn timer elapsed. Host team flip-flop 0→1→0 also respawns each time (only same-team is refused).
- Trigger: send ExistingPlayer at low HP / when cornered; or alternate ChangeTeam.
- Effect: invulnerability loop, escape, weapon swap without class-change death (guest), horde arming/store stake side effects re-run partially.
- Suggested fix: only accept join once per connection and respawn when dead with timer due; team change while alive should kill or be refused like class change.

### [F7] Grenade/RPG validation gaps and pre-validation relay — Severity: High; Category: exploit/desync
- Location: 8105-8265, relay at 10632-10639/11335-11344.
- Evidence: packet relayed to others before `td_nade_book` validates pouch/ownership. Host branch does not check alive/spawned. Guest velocity is not speed-capped (host cap 8218-8225 has no guest equivalent). RPG branch decrements grenades before rejecting a near-zero direction (8135-8174). In-flight table overwrites oldest booking silently (8246-8258).
- Trigger: guest throws with velocity 100 (tunnels endpoint-only sim 7834-7903), dead host throws, fake grenade packets with empty pouch are seen by other clients but never burst server-side; 17th throw erases first burst.
- Effect: cross-map craters, visual/server desync, lost bursts.
- Suggested fix: validate first, relay only accepted throws with rewritten id; alive checks; cap guest velocity like host (needs guest velocity estimate or absolute cap); reject when in-flight full instead of overwriting.

### [F8] Relay/extension packets: spoofable ids, arbitrary lengths, resend spam — Severity: High; Category: DoS/desync
- Location: chat relay 10628/11058, weapon input 10640-10653, extinfo 10704-10766/10936-10980, send helpers 820-887.
- Evidence: raw client packets relayed without rewriting sender id/team or truncating to protocol length. Every ExtInfo packet re-sends store chat, all zombie CreatePlayers (up to 250), boss full, pie menu (~KBs), teamplay config; no once/rate limit. VersionSend similarly repeatable.
- Trigger: guest sends chat/weapon/block packets claiming id 0/254, or ExtInfo at packet rate.
- Effect: impersonation in other clients, reliable-channel flooding, server CPU/bandwidth amplification on loopback/co-op.
- Suggested fix: rebuild relay packets with seat id and exact lengths; only honour first ExtInfo/VersionSend per connection (or rate-limit), track claims already served.

### [F9] Healer following is immediately undone — Severity: Medium; Category: logic/feature dead
- Location: 3390-3410, 3819-3824, 2719-2733.
- Evidence: `td_follow_the_near` sets `p->ahead_id = shadow->id; return 1;` then caller calls `td_hand_pack_over(p)`, whose last line is `p->ahead_id = -1;`.
- Why wrong: intended “shed followers, keep shadow” instead sheds shadow too, every tick.
- Trigger: any healer with a walker within 24 blocks.
- Effect: healer walks field as leader (or alone-branch hands over again), never shadows; pack shape differs from design. Also shadow choice can pick its own follower: hand-over then rewires that follower to itself (`q->ahead_id == q->id`), a self-loop.
- Suggested fix: hand over followers first, then set ahead to shadow; exclude q whose ahead chain contains p (at least q->ahead_id==p->id) and exclude other healers/hunters if intended.

### [F10] `/core` failure still airs stale column and reports success; same-cell z ignored — Severity: Medium; Category: logic/desync
- Location: 1732-1811, 1667-1720, 1597-1636.
- Evidence: if `td_build_core_column` finds no top it returns with `td_core_valid=0` but `td_core_height=3` and stale `td_core_ground_z`; caller unconditionally calls `td_air_core_column()` which sends BuildBlock + horde edit for any solid cells at stale z-range in new column, moves horde core to -1, chats “The core stands at…”. Early return at 1792 compares only x,y, so `/core x y 61` at current x,y cannot change foot layer. `td_nearest_land` silently returns clamped input if no land in 509 rings.
- Trigger: `/core` onto water/void column with solid blocks at old core z-range; or re-issue with z.
- Effect: phantom builds/horde edits, core deleted but announced present, objective marker gone.
- Suggested fix: make build return success; only air/send/chat on success, restore/keep old core on failure; include foot_z in same-cell check.

### [F11] One zombie bites every guest in same tick — Severity: Medium; Category: gameplay
- Location: 3219-3237.
- Evidence: guest loop sets `bit=1` but does not `break`; host/core branches are single-target.
- Trigger: two guests within 3 blocks of same zombie.
- Effect: simultaneous 34 HP to all guests per 0.8 s from one walker; co-op difficulty spike vs host.
- Suggested fix: break after first guest bite (or explicitly document/intend AoE and balance).

### [F12] Defender spawn is a box including core, with stale/no-top height — Severity: Medium; Category: gameplay
- Location: 2051-2146.
- Evidence: “ring” is actually filled square `[core-r,core+r]` from r=50, so spawn can be adjacent to core; widening never excludes inner box. `libvxl_map_gettop` return ignored; `top` retains previous roll or {0,0}, giving `oz=top[1]-2.4` possibly -2.4 in void/water. `td_random_location` clamps x2/y2 to 511 but treats box as [x1,x2), so column/row 511 is normally never chosen.
- Trigger: core near water/void, pressed map, or random roll on no-top column that is zombie-clean.
- Effect: spawn in sky/water/inside core zone, fall damage/death loop, defence trivialised by core-adjacent spawn.
- Suggested fix: require gettop success and land/stand floor, enforce min/max distance annulus, retry/fallback to verified core-adjacent land.

### [F13] Pack tail/ahead id-reuse aliasing — Severity: Medium; Category: logic
- Location: 2420-2429, 2494-2528, 2610-2616, 2719-2733.
- Evidence: kill rewires followers but never clears/updates `td_pack_tail[corner]`; free memsets slot; ids are slot-derived. If tail dies, slot is reused by another corner/rover, then next spawn on old corner sees `td_zombie_by_id(tail)` alive and follows unrelated walker.
- Trigger: tail death + slot reuse + later spawn on original front (within same wave; tails reset only at wave start 9497).
- Effect: single-file chain jumps fronts, heel following across map, stuck/teleport cascades.
- Suggested fix: clear tail on kill/hand-over if it equals dying id; store slot generation or pointer+born stamp and validate corner/alive.

### [F14] Turret placement/fire validation gaps — Severity: Medium; Category: gameplay/desync
- Location: 4964-5017 sight/targets, 5025-5145 place, 5310-5395 tick.
- Evidence: No entity-overlap check (pillar inside player/zombie), core-zone placement allowed except exact column. Fire path does not recheck range/LOS between 0.25 s scans; `aim` is slot index, so dead target slot reused by new zombie is shot without rescan. Sight sampling skips first 1.5 blocks and endpoint, 0.25 steps can corner-clip.
- Trigger: place pillar in own body, or target ducks behind wall/dies+respawns in slot.
- Effect: stuck bodies, shots through walls/at wrong walker.
- Suggested fix: joint can-build for both cells, AABB overlap check, store target id+generation, recheck range/LOS at fire or shorten scan for locked target.

### [F15] Boss ray/movement: unlimited range, centre-only collision — Severity: Medium; Category: gameplay/physics
- Location: 8906-8989 ray/shot, 8413-8451 seek→melee, 8731-8868 movement.
- Evidence: ray has no max range; wall walk capped at 4096*0.2=819 blocks and samples every 0.2. Damage always torso row. Seek becomes melee at any distance if a target exists, then straight-line speed 9.36; movement veto checks only centre column ground vs climb, radius 2.8 body clips through walls/corners; knockback same. Packing casts pos/yaw to long before clamping (7602-7612), UB if NaN/huge.
- Trigger: shoot boss across map; boss chases through building corners, embedded in wall visually.
- Effect: trivial boss sniping, boss jank/stuck/clipping, possible UB from poisoned pos.
- Suggested fix: cap ray range to weapon/map intent, DDA wall check to surface point, circle-vs-voxel collision or multi-sample footprint, finite/clamp before casts.

### [F16] Acid melt destroys replacement blocks; full queues leave permanent paint — Severity: Medium; Category: logic/desync
- Location: 5836-5966, 5974-6029.
- Evidence: melt due check is only solid+not core, not still acid-coloured (restore path does check colour). Duplicate pools book duplicate melts. If melts full, oldest booking is dropped but its block stays painted and beat no longer hurts (beat scans bookings). Restores full (>64) leaves bedrock painted forever.
- Trigger: player rebuilds cell before melt; many spitter/boss pools.
- Effect: player builds eaten by old acid, permanent green blocks, pool visual without damage.
- Suggested fix: dedupe bookings by cell, verify acid colour before melt, on queue full melt/restore oldest immediately instead of dropping.

### [F17] Trail reading leaves stale paths and truncates destination — Severity: Medium; Category: UI/desync
- Location: 9139-9323.
- Evidence: `seen[corner]=1` before anchor/trace success; if anchor fails or trace n<=0, `continue` leaves previously sent path on clients (empty-path cleanup only for unseen corners). Compression caps at 255 and then omits final cell if full; delta clamp ±127 would distort cumulative path if a trace jump ever exceeds it (adjacent-cell routes with 100-step stays normally keep deltas ≤100, so this part is latent). n=1 duplicates point.
- Trigger: route becomes sealed/unreadable mid-wave; long bendy route.
- Effect: clients follow ghost trail to core/old front.
- Suggested fix: clear path when seen front yields no route; reserve last slot for endpoint / split path; avoid delta clamp by inserting intermediate points.

### [F18] Score book: non-atomic, lossy, overflow/collision — Severity: Medium; Category: persistence
- Location: 1208-1450.
- Evidence: save truncates file then writes only in-memory ≤64 entries, ignoring fprintf/fclose errors; comments/extra lines promised to “live here” are dropped. Load `wave=strtol` then cast to int without range check. If book full and own map absent, record is kept in memory but never persisted. Long map names become shared “TheCourse”; backslash paths not stripped; truncated names collide.
- Trigger: crash/power loss during save, >64 maps, hand-edited huge wave, long filenames.
- Effect: lost/corrupted records, wrong map credited.
- Suggested fix: write temp+rename, check errors, clamp wave, preserve unknown lines or drop comment promise, hash long names.

### [F19] Guest features silently missing: reload restock, class swap, tool relay — Severity: Medium; Category: feature dead/co-op
- Location: guest handler 10640-10899 vs host 11120-11202; restock 4197-4236.
- Evidence: guest has no WeaponReload or ChangeWeapon case (host changeweapon guest branch 11185 is unreachable because seat==0 there); guest SetTool updates server only, not relayed, so others see stale tool; guest InputData has no case at all, so crouch/sprint keys are never relayed. Guest reload therefore never gets reserve/pouch restock answer host gets. Core mend is host-only (4282).
- Trigger: guest reloads, swaps weapon class, switches spade/block.
- Effect: guest ammo economy differs, class swap does nothing, wrong held-tool animation for others.
- Suggested fix: add guest reload reply per seat, guest changeweapon mirroring host, relay SetTool with rewritten id.

### [F20] Seat/start/stop state inheritance and incomplete reset — Severity: Medium; Category: state/security
- Location: connect/disconnect 11392-11496, stop 11558-11634, start 11832-11889.
- Evidence: first local peer to connect takes seat 0 (host) if free; guest connect resets only alive, disconnect guest does not reset name/colour/grenades/blocks/orientation, so next holder inherits pouch/blocks (spawn preserve logic 9944). Stop does not reset seat tool/primary/name, thrown nades are not reset at all (see F39), player/seat alive/name persist across stop; start does not reset purse/turrets/seat state itself, relying on prior stop.
- Trigger: host disconnects, another local process connects; guest leaves with 8 grenades, new guest joins same seat; start after failed start.
- Effect: host impersonation on loopback, inherited economy, stale state in new world.
- Suggested fix: reserve seat 0 for expected host handshake/token or first-connect latch; full per-seat reset on connect and disconnect; single `td_reset_world_state()` used by start and stop.

### [F21] Spawn consumption when no slot/boss capacity — Severity: Medium; Category: logic
- Location: 2379-2396, 9612-9648, 9371-9375, 9500-9530, 9407-9454.
- Evidence: `td_spawn_zombie` silently returns if 250 slots used, but due tread and special queue entry are consumed; horde ledger may wait for kills that never spawned. Boss wave count exceeds TD_BOSS_MAX at wave 100 (9) and pool=0 still announces bosses; spawn failures not counted. Special plan order can fill due queue with spitter/tank/healer at high wave, starving later kinds.
- Trigger: slot saturation, wave ≥100, no spawn pool.
- Effect: wave stalls until safety net, announced count ≠ spawned, composition skew.
- Suggested fix: spawn returns success; requeue due/special on failure; clamp/announce actual boss count; cap plan per kind.

### [F22] Hot-path/network load: world update and scans — Severity: Low; Category: performance
- Location: 9659-9703, 3694-3720, 4989-5017, 4795-4840, 6281-6344, 11358-11390.
- Evidence: world update is 6097 bytes unreliable at 10 Hz to every seat (fragmentation, dead slots zeroed). Steer separation is 250x250 per tick = 3.75M pair checks/s. Turret scan worst ~32x250 sight rays up to ~192 samples 4x/s. Chain BFS up to 4096 cells per turret 4x/s. Healer sends smoke per walker in reach per healer per 0.5 s. Tick catch-up can run up to ~60 heavy ticks after ≤1 s stall before servicing ENet.
- Trigger: full horde + 32 turrets + healers/boss.
- Effect: frame hitches, packet loss/fragmentation, input latency spiral.
- Suggested fix: delta/interest world update or smaller MTU-safe chunks; spatial grid for separation/healer; stagger turret scans/chain checks; cap catch-up ticks and service network between.

### [F23] Zombie/breaker dig destroys bedrock and 9-wide flight — Severity: Medium; Category: gameplay
- Location: 2755-2767 spade cell, 2930-2955 dig flight, 3494-3536 breaker; contrast boss stroke bedrock guard 5707.
- Evidence: no z≥62 guard in zombie dig/breaker; flight lane j=-4..4 (9 wide) despite “three wide” comments. `td_spade_cell` itself has no bounds/bedrock guard (OOB callers are currently masked because `td_horde_solid` returns 0 off-map).
- Trigger: walker pinned at floor/bedrock face; breaker flight.
- Effect: holes in indestructible floor, huge tunnels, client/server edit spam for OOB cells.
- Suggested fix: shared dig-cell helper with bounds+bedrock+core checks before packet; align lane margin with design.

### [F24] Restock/store state desync — Severity: Medium; Category: economy/UI
- Location: 4197-4236, 4282-4312, 9032-9129, 11120-11140.
- Evidence: restock packets reset client pouch/blocks but server `td_player_grenades/blocks` (and guest equivalents) are not reset except core mend host path; reload reply therefore shows full pouch client-side while server may refuse throws, or vice versa after buys. Reload packet spam overwrites reply timer and each due reply restocks; spent computed from client byte. M134 stock 480 capped to 255 on wire. Grenade/block purchases increment server counts with no client packet, so HUD pouch/blocks desync until a restock. Store state casts core HP/wave/grenades to unsigned bytes/u16 without lower clamps (latent if horde/counts ever go negative).
- Trigger: reload after spending grenades/blocks; shotgun reload with fake clip byte.
- Effect: HUD vs authoritative pouch mismatch, free client-side refill confusion.
- Suggested fix: make restock a single function updating server counts + packet; validate reload state/rate; clamp all wire fields ≥0.

### [F25] Settings parser silently invents zeros — Severity: Low; Category: input
- Location: 969-1181.
- Evidence: `strtod` without endptr: “abc”→0, “12abc”→12, huge/NaN→0; core x negative causes whole core ignored including y clamp; keys truncated to 63 chars; spawn/core clamps hardcode 509/62.
- Trigger: typo in map .txt.
- Effect: core/spawn at 0→clamped 2,2 instead of fallback, hard to diagnose.
- Suggested fix: validate full token, log rejected settings, clamp using actual world dims.

### [F26] Economy counters wrap/overflow — Severity: Low; Category: economy
- Location: 4524-4654 buy/dosh, 9553-9563 wave bonus, 5155 refund.
- Evidence: consumable `owned[index]` is uchar and increments forever, wrapping 255→0. Repeated `/dosh 100000` can overflow purse int; wave bonus/refund similar in extreme runs.
- Trigger: buy ammo 256 times; dosh loop.
- Effect: store UI owned level resets, purse UB/negative.
- Suggested fix: saturate consumable level at 255, cap purse (e.g. 999999) with checked addition.

### [F27] Leaper flight targets/homing jank — Severity: Low; Category: physics/feel
- Location: 6433-6654.
- Evidence: perch `to[2]=(float)best_z` is ground solid z, not hip height (spawn uses z-2.4), so flight aims into floor and touchdown logic cancels. Pounce homes to current person pos every tick despite lead calculation, making dodge largely ineffective. Velocity = distance/(32*left) grows as left→0.02 if blocked, then touchdown zeroes velocity.
- Trigger: perch flight, pounce vs strafing player, blocked flight.
- Effect: leaper slams floor/wall, homing feel, pop/stop.
- Suggested fix: target hip height consistently, cap flight velocity, homing only partially or lock at coil end.

### [F28] Hunt/spitter ignore vertical separation — Severity: Low; Category: gameplay
- Location: 3298-3382, 3586-3642, 6354-6417.
- Evidence: vote/nearest/band use flat XY only; spitter stand band is min(30,30)=30 so it retreats whenever target <30 and breath clear, yet spit range also 30.
- Trigger: player on tower/cave directly above/below hunter.
- Effect: hunters fixate unreachable player, spitter backpedals into walls/pack, acid arcs into floors.
- Suggested fix: include dz or reachability in vote/nearest; separate hold band from max range with hysteresis.

### [F29] Boomer arm/core damage ignore z — Severity: Low; Category: gameplay
- Location: 6946-6985, 7135-7136.
- Evidence: arm check flat XY ≤10; core hurt if `near_core(bx,by,4)` with no z test.
- Trigger: boomer in cave/tower above core or player.
- Effect: wick lights/core takes 30 through floors.
- Suggested fix: add z window like `td_zombie_at_core` for core, 3D distance for arm.

### [F30] Land index edge exclusions — Severity: Low; Category: logic
- Location: 1976-2088.
- Evidence: exclusive upper bound + clamp to 511 excludes last row/column in normal boxes; `td_land_count/pick` themselves assume caller-clamped box (x1>511 would index beyond row words).
- Trigger: spawn box touching east/south edge.
- Effect: edge columns never chosen; latent OOB if new caller forgets clamp.
- Suggested fix: clamp inside count/pick to [0,512], decide inclusive semantics once.

### [F31] Command parsing prefix/trailing junk — Severity: Low; Category: UX/logic
- Location: chat dispatch 10582-10626/11011-11055, turret 5173-5191, difficulty 10505-10537, brute 6664-6676.
- Evidence: `/doshxyz`, `/corexyz`, `/brutexyz`, `/pmxyz` enter commands; `/turret 1junk` and `/turret 12` place level 1; `/difficulty easy` fails entirely (see F35); `/brute tank extra` fails.
- Trigger: typos/pie-menu variants.
- Effect: surprising command execution or silent failure.
- Suggested fix: tokenise first word exactly, trim both ends, reject trailing junk consistently.

### [F32] Chat/name truncation and control bytes — Severity: Low; Category: UI/security
- Location: 927-958 chat, 9883-9910/11147-11160 names, 10245-10263 chat text.
- Evidence: system chat truncates at 200 bytes possibly splitting UTF-8; names copied raw including control/non-printable bytes, embedded NUL truncates later strlen; chat text stops at 127 chars for commands but relay sends original full packet.
- Trigger: long UTF-8 system message (labels), crafted name.
- Effect: mojibake, impersonation/control sequences in clients/logs.
- Suggested fix: truncate on UTF-8 boundary, sanitise names to printable set, cap relay length.

### [F33] Latent core-column/killer contracts — Severity: Low; Category: latent logic
- Location: 1489-1495, 2494-2511.
- Evidence: column test `z > top_z && z < ground_z` excludes top block itself; currently masked because every caller also checks core zone. Kill bounty else-branch pays host for any killer_id >3 (zombie/turret/254) if a future caller passes one.
- Trigger: future caller using column test alone; new killer id.
- Effect: top core block diggable; bounty mis-credited.
- Suggested fix: `z >= top_z`, explicit killer seat range check.

### [F34] Map transfer has no backpressure — Severity: Low; Category: network
- Location: 1862-1937, connect 11392-11444.
- Evidence: entire zlib map queued as reliable 1024-byte chunks immediately on connect, repeatable by reconnecting; send failures ignored.
- Trigger: large map, connect/disconnect loop on loopback.
- Effect: ENet queue memory, head-of-line delay for gameplay packets.
- Suggested fix: pace chunks by peer ack/queue length, rate-limit reconnect map sends.

### [F35] `/difficulty easy|normal|hard` never parses — Severity: Medium; Category: feature dead
- Location: 10505-10537, dispatch 10612-10614/11043-11044.
- Evidence: `word = line + 11` is `" easy"` for the documented command ("/difficulty" is 11 chars); only trailing spaces are trimmed, then `strcmp(buf,"easy")`.
- Why wrong: every documented form fails with "reads nothing"; only the undocumented prefix-glued `/difficultyeasy` works. Score is not fouled because the failure returns first.
- Trigger: host or guest says `/difficulty easy`.
- Effect: difficulty levers unreachable in normal play; F5's guest-difficulty exploit requires the glued spelling.
- Suggested fix: skip leading blanks after the command word (like dosh/core/brute), then exact-match.

### [F36] Zombie crouch/sprint/sneak never replicated; leaper coil squat invisible — Severity: Medium; Category: desync/feel
- Location: 9747-9758 world tick input bits; coil crouch 6538, hunt sprint in steer, host input bits 11077-11085.
- Evidence: zombie InputData word is only mf|mb|ml|mr|jump (1|2|4|8|16); crouch (32), sneak (64), sprint (128) bits the host parser reads are never sent for walkers.
- Why wrong: design says coil is "plainer in its squat" (6511-6514) and clients animate walk by input bits (9745-9746), but no client is told.
- Trigger: leaper coils before pounce; hunter sprints.
- Effect: pounce telegraph missing, walk-cycle speed/pose mismatch vs physics.
- Suggested fix: include crouch/sneak/sprint bits in the zombie net_input word.

### [F37] Spitter spits instantly on spawn / target entry, no warning plume — Severity: Medium; Category: gameplay
- Location: spawn 2418-2419 (next_spit left 0 by memset 2397), tick 6345-6417.
- Evidence: warning plume only when `now < z->next_spit`; shot fires whenever target in band and breath clear, with no check that a warning was shown. No-target/out-of-band/breath-shut returns leave `next_spit` in the past.
- Why wrong: the 2.5 s clock is meant to give a warned breath; idle time banks an instant, unwarned spit.
- Trigger: spitter spawns with a person 3-30 blocks away, or person steps into band after it idled.
- Effect: unavoidable first acid bolt, contrary to telegraph design.
- Suggested fix: set `next_spit = born + TD_SPIT_EVERY` at spawn and re-arm/warn before any shot whose warning was not shown.

### [F38] Boomer rounds are not boomers alone: planned specials take the treads first — Severity: Medium; Category: logic
- Location: plan call 9536, due-spawn priority 9625-9645, boomer wave 6931-6934/9468-9469.
- Evidence: `td_plan_specials()` runs on boomer waves too, and due loop spawns queued specials before the `td_boomer_wave` branch.
- Why wrong: comments promise each tread of the round walks a boomer (9465-9467, 9640-9641); on wave 6+ several spitters/tanks precede any boomer.
- Trigger: wave 6, 11, 16, ...
- Effect: boomer round composition/scale wrong, specials also consume the thinned tread count.
- Suggested fix: skip special planning (or clear due queue) on boomer waves.

### [F39] Thrown grenades/RPGs persist across stop/start and seat reuse — Severity: Medium; Category: state
- Location: booking 8179-8264, tick 8270-8277, stop 11558-11634, start 11844-11889, acid reset 5757-5766.
- Evidence: neither stop nor start memsets `td_thrown_nades`; `td_acid_reset` resets only head/acid spits, melts, restores. `td_world_time` resets to 0 at start while bookings keep absolute `at`.
- Why wrong: a throw booked late in one world explodes in the next world when its clock reaches the same elapsed time, credited/hurting whoever then holds `g->seat`.
- Trigger: throw a long-fuse grenade/RPG, stop/start a world (map advance/restart), wait.
- Effect: phantom crater/damage in a fresh world, wrong seat credited.
- Suggested fix: memset thrown nades in the shared world reset (stop and start); also clear a seat's bookings on disconnect.

### [F40] Outfit/smoke packets broadcast to seats that never claimed the extension — Severity: Low; Category: protocol/desync
- Location: dress 2302-2317, smoke broadcasts e.g. boss smoke/full/move, trails 9210, turret state, core 1509; contrast per-seat gating for store state, marks, pie, teamplay.
- Evidence: if the host claimed outfits, `td_dress_zombie` `td_send_raw`s to every seat including non-claiming guests; smoke-sub packets likewise go raw to all seats regardless of `td_seat_ext_smoke`.
- Why wrong: extension negotiation is per-seat everywhere else; unclaimed extension packets are at best ignored, at worst a client protocol error/disconnect.
- Trigger: guest joins without smoke/outfit extensions while host claimed them.
- Effect: unknown-packet handling in that client, possible disconnect/desync.
- Suggested fix: send outfit/smoke words only to seats whose claim flags are set (host flag for seat 0).

### [F41] ENet packet leak on send failure — Severity: Medium; Category: memory (promoted from S1)
- Location: send helpers 820-887.
- Evidence: every `enet_peer_send(...)` return is ignored. Cross-file network.c:2053-2055 destroys the packet when `enet_peer_send < 0`, proving ownership is not taken on failure.
- Why wrong: failed sends (disconnecting peer, full queue) leak the ENetPacket and its buffer, repeatedly under ExtInfo/world-update load (F8/F22).
- Trigger: peer disconnects or reliable queue fills during broadcasts.
- Effect: unbounded memory growth in a long session.
- Suggested fix: `if(enet_peer_send(...) < 0) enet_packet_destroy(packet);` in all five helpers.


## Suspected issues / needs runtime test
### [S2] ID namespace collisions — Severity: Medium; Category: suspected desync
- Location: zombie ids 4-253 (135-137), turret ids 4-255 (444,5101-5115), boss ids 1-8 (7342-7358), painter 254, acid beds 245-254, heal beds 215-244. Why suspected: smoke subs may namespace turret/boss/smoke separately, but turret shot/state and ESP marks use bare ids that also name zombies/seats. Test: turret id equals live zombie id, boss id equals seat, observe client rendering/marks. Fix: allocate disjoint ranges or confirm protocol namespacing in client.
### [S3] Non-512x512x64 maps — Severity: Medium; Category: suspected portability
- Location: start 11662-11678 accepts side/depth from libvxl_size; constants everywhere assume 512/64 (509,511,62,63). Cross-file horde defines TD_H_W 512/TD_H_D 64, so contract may guarantee it. Test: feed smaller/larger valid VXL if libvxl allows. Fix: reject non-512/64 explicitly at start with log.
### [S4] Pie menu buffer overflow if rings grow — Severity: Low; Category: latent memory
- Location: 10114-10150. Evidence: `td_pie_string` truncates, but loop then does `buf[pos++]=...` without pos check. Current rings fit 8192. Test: add ring/labels until >8192 under ASan. Fix: bounds-check every write or static-assert encoded size.
### [S5] Turret chain budget/hash assumptions — Severity: Low; Category: suspected logic
- Location: 4745-4840. Evidence: key packs x<<15|y<<6|z (valid only 512/64), BFS >4096 returns held (hash-full return is unreachable: budget 4096 < hash 8192), formerly-claimed hash-full returns “new”. Test: turret on huge floating platform >4096 connected cells, dig support. Effect: floating turret kept. Fix: treat budget-exceeded by sampling/fallback or raise budget with work slicing.
### [S7] Heel sequence wrap / ahead-print logic — Severity: Low; Category: suspected logic
- Location: 2268-2273, 2659-2715. Evidence: global uint32 stamp comparisons assume no wrap during a zombie life; nearer_later logic is subtle. Test: seed stamp near UINT32_MAX in debug build, pack following. Fix: per-zombie sequence or signed difference compare.
### [S8] Store speed/RPG/damage semantics vs client — Severity: Low; Category: needs runtime test
- Location: 4357-4410, 4418-4481. Evidence: speed card has no server effect, gun-damage card adds only +1 per card despite “heavy/heaviest”, RPG skin arg 4 has no tier. May be client-side by design. Test: buy speed/damage/RPG in client, measure move speed, damage numbers, rocket availability. Fix: align server/client tables or document.
### [S9] Physics eye/hip conventions — Severity: Low; Category: needs runtime test
- Location: spawn z-2.4, bite dz from hip, boss shot eye=pos for guests vs body.eye host, acid fz=pos+2.25. Test: guest vs host boss shots at same visual aim, bite range on stairs. Fix: unify eye offset for guests.
### [S10] Score/settings file races and permissions — Severity: Low; Category: suspected persistence
- Location: 1009-1181,1248-1362. Evidence: no locking; two processes/worlds sharing towerdefense_dir can interleave save. Test: two hosts same dir, simultaneous record. Fix: lock file or single-writer assumption documented.

### [S11] Relayed client ping flags zeroed — Severity: Low; Category: suspected UI
- Location: 10440-10494 vs pingmark 10418. Evidence: relay rebuilds ping with flags byte 0, while /pingmark sets 1|2 (world+minimap); layout inferred from this file only (reason at data+24). Test: client ping button vs pie ping, see if relayed ping draws. Fix if confirmed: set 1|2 or preserve client's flags byte.

## Gameplay / physics / feel risks
- Client-truth movement plus F3/F4/F6 means defence is honour-system even on loopback co-op; guests are trusted peers in practice.
- Pack following (F9/F13), defender spawn (F12), leaper homing (F27), boss centre collision (F15), and turret stale LOS (F14) are the main feel/jank risks: healer mispositioning, chain jumps, spawn deaths, unavoidable pounce, boss clipping, shots through walls.
- Fixed 1/60 tick is consistent, but catch-up bursts (F22) can turn a hitch into input latency; world-update interpolation must absorb 6097-byte unreliable packets at 10 Hz.
- Bite AoE on guests (F11), flat-distance hunters (F28), and boomer through-floor core damage (F29) create unfair-feeling damage.

## Suggestions (not bugs)
1. Split file by subsystem (wire, store, turrets, boss, packets) or at least extract packet validation helpers; benefit: reviewability, risk: merge churn.
2. Add a per-seat rate-limit/token bucket for chat commands, ExtInfo, Hit, BlockAction, grenades; benefit: DoS/exploit bound, effort low.
3. Add authoritative inventory struct per seat (ammo/grenades/blocks/tool/weapon) used by host and guests uniformly; benefit: removes host/guest divergence (F19/F24).
4. Add generation counters to zombie/turret/boss slots and use id+generation in aim/pack/queue references; benefit: kills aliasing class (F13/F14).
5. Table-driven chat command dispatch with exact token, seat permission, foul-score flag; benefit: fixes prefix bugs and permission audit.
6. Spatial hash for zombies (cell 4) for separation/healer/bite/turret target prefilter; benefit: hot-path headroom.
7. Protocol fuzz harness for packet handlers (truncated, extreme floats/ints, spoof ids) under ASan/UBSan; benefit: catches F1/F2 class.
8. Deterministic RNG seed option + replay log of commands/spawns; benefit: reproduce wave/pack bugs.
9. Central `td_send_*` checked-send wrapper with metrics for dropped reliable packets; benefit: silent desync becomes observable.
10. Document trust model explicitly (loopback trusted guests vs authoritative) at top of file; benefit: future contributors know which checks are load-bearing.

## Cross-file checks
- network.h:246-250 HITTYPE_TORSO/HEAD/ARMS/LEGS=0..3, SPADE=4 — confirms damage[value] index in td_hit_word is in range for non-spade values.
- td_horde.h:38-57 TD_H_W=512, TD_H_D=64, TD_H_SITES=10, TD_H_WALK_CLIMB=2, TD_H_STAND_HEAD=3, TD_H_MAX_ZOMBIES=250 — confirms hardcoded 512/64 assumptions are horde contract, and special-due size.
- td_horde.c:207-211 td_horde_solid returns 0 for OOB x/y/z (via td_horde_column) — masks F23 OOB subclaim; 1067-1115 can-build/can-build-line flood with the column(s) blocked, so a turret's two same-column cells are already jointly vetoed (F14 corrected); near_core 641-648 is Chebyshev square, no z (F29).
- td_physics.h:92,99,121 and td_physics.c:234,313 — since_climb/fall_damage/step signature only; physics internals not audited.
- network.h packet IDs (handshake/map/position/worldupdate/input/weaponinput/reload/sethp/hit/kill/restock/grenade/existing/create/blockaction) — note PACKET_SETHP_ID and PACKET_HIT_ID both 5 (direction-dependent), not treated as bug.
- network.c:2053-2055 destroys packet on `enet_peer_send < 0` — proves F41 (promoted S1) ownership semantics.
- config.h:43 towerdefense_dir[256], config.c:328/611 — score path source; hud.c uses same dir with existence check, td_server.c does not check existence before fopen (save fails logged only).
- file.h:36/file.c:191 file_load_sized signature — ownership assumed malloc/free as used.
- Arithmetic checked in cross-file script: Inf masked bits equal finite threshold; world update 6097 bytes; boss HP 4 heads =125000 capped 65535; steer pairs 3.75M/s; core top block example ground60/h3 blocks 59/58/57 with top_z57 excluded by column test.

## Coverage statement
- Read every line 1-11893 in eight sequential chunks (1-1600, 1601-3200, 3201-4800, 4801-6400, 6401-8000, 8001-9600, 9601-11200, 11201-11893), plus one batched cross-file symbol grep as listed above. No other files were read whole.
- Could not verify: td_horde/td_physics/libvxl/ENet internal bounds and ownership semantics, client-side interpretation of smoke/turret/boss id namespaces, actual packet layouts beyond this file's construction, threading callers of td_server_start/stop (e.g. stop-from-server-thread deadlock), and runtime behaviour of physics collision/eye offsets. Those are flagged suspected where relevant rather than claimed.

## Verification pass 1
- Source lines re-read: 11893; findings checked: 44 (F1-F34, S1-S10); corrections: 16 — (1) F1 guest-handler line numbers and Inf-orientation effect; (2) F3 removed pos_known subclaim, added spade cadence; (3) F7 removed fuse-0, added RPG grenade decrement before direction check; (4) F9 follower self-loop; (5) F14 removed joint-seal claim (can-build floods column-blocked); (6) F17 delta-clamp downgraded to latent; (7) F19 added guest InputData dropped; (8) F20 thrown-nade reset claim corrected; (9) F22 severity Medium->Low; (10) F23 OOB subclaim removed (horde_solid OOB=0); (11) F24 added buy-packet desync, softened negative-cast claim; (12) F31 difficulty claim moved to F35; (13) S1 promoted to F41; (14) S5 hash-full unreachable; (15) S6 removed (ring logic verified correct at 64 entries); (16) header counts, coverage IDs, cross-file notes updated.
- False positives removed/downgraded: 5 subclaims/findings — F3 pos_known, F7 fuse-0, F14 joint seal, F23 OOB packet, S6 boss hurt-ring.
- Missed findings added: F35 difficulty command dead, F36 zombie crouch/sprint not replicated, F37 spitter instant unwarned spit, F38 boomer-wave specials, F39 thrown nades persist across worlds, F40 outfit/smoke broadcast to non-claiming seats. (F41 is promoted S1, not counted as missed.)
- Coverage fixes: none to ranges (table already tiles 1-11893 contiguously); added F35-F41 IDs to relevant rows.
- Remaining unverified: td_horde/td_physics/libvxl internals beyond the grepped definitions, client interpretation of smoke/turret/boss id namespaces (S2) and ping flags (S11), ENet failure frequency in practice, threading callers of td_server_start/stop (stop-from-server-thread deadlock), runtime physics eye offsets (S9).
