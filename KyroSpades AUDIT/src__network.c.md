# Audit: src/network.c
- Lines/bytes: 2889 lines, 147149 bytes. Role: ENet/WebRTC-room client transport, AoS 0.75/0.76 packet dispatch and handlers, map transfer/decompression/cache, extension negotiation, outgoing input/position/orientation, connect/disconnect lifecycle. Overall risk: **Medium** — unusually well hardened against truncated/hostile packets (length, ID, float, map-size checks), no Critical/High found; remaining risk is a 1-byte OOB read, session-state/HUD desync, wrong-map trust, and unbounded packet-drain loops a hostile/buggy server can use to freeze or mislead the client.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-83 | License, includes, map caps | Headers; 64MiB compressed/128MiB decompressed ceilings | OK |
| 84-118 | Globals | Packet table, connection/map/stats state, ENet host/peer, custom reason | F22,S9 |
| 119-151 | `network_init_host`, `team_color_char`, `network_reason_disconnect` | Recreate host; disconnect strings | F5,S9 |
| 152-179 | `printJoinMsg` | Team join chat with fallbacks | OK |
| 180-226 | `read_PacketMapChunk` | Geometric bounded append to compressed map | S12 |
| 227-314 | `read_PacketChatMessage` | CP437/UTF-8 decode, popups, kick reason, chat | F5,S3 |
| 315-340 | `read_PacketDamageMarker` | 1/2/4-byte signed amount by length | OK |
| 341-416 | `read_PacketBlockAction` | Destroy/grenade/spade/build one column | F16,S11 |
| 417-464 | `read_PacketBlockLine` | Single/multi block line, capped 1200 buffer | F16 |
| 465-648 | `read_PacketStateData` | Variable CTF/TC validation, teams/fog, local/demo setup, zlib map load | F3,F13 |
| 649-659 | `read_PacketFogColor` | Fog RGB | OK |
| 660-712 | `read_PacketExistingPlayer` | Variable-name player join/reset | S2 |
| 713-797 | `read_PacketCreatePlayer` | Spawn, camera/login for local player | S2,S11 |
| 798-823 | `read_PacketPlayerLeft` | Corpse/teamplay cleanup, disconnect chat | F25 |
| 824-910 | `read_PacketMapStart` | Extension/map resets, buffer alloc, CRC cache, MapCached reply | F2,F4 |
| 911-1016 | WorldUpdate interval + `read_PacketWorldUpdate` | 0.75/0.76 layout choice, correction/orientation | S11 |
| 1017-1032 | `read_PacketPositionData` | Server correction for local player | OK |
| 1033-1060 | `read_PacketOrientationData` | Server-forced view direction | F8,F23 |
| 1061-1073 | `read_PacketSetColor` | Player block colour | OK |
| 1074-1087 | `read_PacketInputData` | Remote keys; local jump flag | S6 |
| 1088-1105 | `read_PacketWeaponInput` | Remote buttons + start timestamps | S6 |
| 1106-1117 | `read_PacketSetTool` | Held item change | S6 |
| 1118-1256 | `read_PacketKillAction` | Death/camera/score/stats/killfeed | F7,F25 |
| 1257-1263 | `read_PacketShortPlayerData` | Warn-only stub | OK |
| 1264-1328 | `read_PacketGrenade` | Grenade/acid/head/rocket spawn | F17 |
| 1329-1354 | `read_PacketSetHP` | Health, damage FX/shake, damage origin | F15 |
| 1355-1369 | `read_PacketRestock` | Reset local health/blocks/ammo | OK |
| 1370-1385 | `read_PacketChangeWeapon` | Remote weapon | OK |
| 1386-1404 | `read_PacketWeaponReload` | Local ammo / remote reload sound+reset | OK |
| 1405-1448 | `read_PacketMoveObject` | CTF base/intel, TC territory move | OK |
| 1449-1486 | `read_PacketIntelCapture` | Score, capture/win messages | F25 |
| 1487-1514 | `read_PacketIntelDrop` | Dropped intel position/message | F13,F25 |
| 1515-1539 | `read_PacketIntelPickup` | Held intel/message/sound | F25 |
| 1540-1573 | `read_PacketTerritoryCapture` | Territory team/win/coordinate label | OK |
| 1574-1588 | `read_PacketProgressBar` | TC capture progress | F14 |
| 1589-1596 | `read_PacketHandshakeInit` | Echo challenge payload ≤511 | OK |
| 1597-1746 | Version-info helpers, `read_PacketVersionGet` | Enhanced properties/locale or legacy VersionSend | OK |
| 1747-1773 | `read_PacketPlayerOutfit` | Outfit sub-packets forwarded | S8 |
| 1774-1802 | `read_PacketCrushKick` | Add boss knockback velocity | F21,S9 |
| 1803-1815 | `read_PacketClientKey` | Challenge response | OK |
| 1816-1822 | `read_PacketDaytimeWeather` | Forward to extension | S8 |
| 1823-1951 | `read_PacketExtInfo` | Negotiate extensions, build reply | S4 |
| 1952-1972 | `read_PacketPlayerProperties` | Ammo/score/local vitals | F1,F15 |
| 1973-1981 | `network_updateColor` | Send local block colour | S9 |
| 1982-2025 | Room state, `network_poll_event` | ENet or transport event translation | OK |
| 2026-2062 | `network_send_flags` | ≤511 body, room/ENet send, byte stats | S10 |
| 2063-2085 | `network_note_glowing_build` | Predict glowing block from outgoing build/line | S10 |
| 2086-2107 | `network_sync_build_state` | Flush keys/tool before builds | F22 |
| 2108-2123 | `network_send` | Reliable send + immediate build flush | S10 |
| 2124-2151 | `network_send_chat` | ASCII/CP437-vs-UTF8-prefix chat encoding | OK |
| 2152-2159 | `network_ping` | Room RTT or ENet RTT | OK |
| 2160-2171 | `network_free_map_transfer` | Free/reset map transfer | OK |
| 2172-2260 | `network_disconnect` | Extension/demo/transport teardown, ENet drain | F11,F22,F24 |
| 2261-2306 | `network_connect_sub` | ENet connect one protocol version, 1s listen | F10,F18 |
| 2307-2352 | `network_connect` | Reset, demo record, try 0.75 then 0.76 | F22 |
| 2353-2478 | Room connect/parse (KS_LOCAL_SERVER) | WebRTC room join, code/password split | F20 |
| 2479-2488 | Room stubs (no local server) | Return failure | OK |
| 2489-2530 | `network_identifier_split` | Parse `aos://ip[:port]` / numeric IP | F19 |
| 2531-2538 | `network_connect_string` | Split then connect | F19 |
| 2539-2635 | `network_service` | Dispatch all pending packets; server-disconnect teardown | F5,F6,F12,F24 |
| 2636-2754 | `network_update` | Stats, service, outgoing keys/buttons/tool/pos/orientation | F9,F22,S5 |
| 2755-2758 | `network_status` | Connected flag | OK |
| 2759-2808 | Edit-mode LE32, BlockBatch, `read_PacketEditMode` | Batched build/destroy | S8,S12 |
| 2809-2835 | Flashlight/VR/pie/smoke/teamplay forwards | Delegate extension packets | S8 |
| 2836-2889 | `network_init` | ENet init, host, packet-handler table | S9 |

## Confirmed bugs
### [F1] PlayerProperties reads player_id from a 1-byte packet — Severity: Medium; Category: OOB read / untrusted input; Location: 1952-1958
Evidence: `if(!data || len < 1) return; ... if(p->player_id >= PLAYERS_MAX) return;` and cross-file struct is `{uint8_t subID; uint8_t player_id; ...}`.
Why wrong: minimum checked is 1 but two bytes are read before the full-size check at 1958. Trigger: extension packet with exactly 1 payload byte. Effect: 1-byte heap over-read; ASan/valgrind abort, otherwise value is discarded by the later size check. Fix: `if(!data || len < 2) return;` (or `< (int)sizeof(*p)` if short forms are not intended).

### [F2] MapStart allocation failure leaves stale transfer state — Severity: Low; Category: error-path state; Location: 843-858
Evidence: frees old buffer, `compressed_chunk_data_size=1024*1024; compressed_chunk_data=malloc(...); if(!compressed_chunk_data){...; compressed_chunk_data_size=0; return;}` before `compressed_chunk_data_offset=0; network_logged_in=0; network_map_transfer=1;`.
Why wrong: on OOM, offset/logged-in/transfer keep previous values; if a prior transfer was active, later MapChunks append at the stale offset into a regrown buffer with an uninitialized gap. Trigger: malloc failure on (re)join/map change. Effect: corrupt map attempt, wrong loading/login state. Fix: on failure set offset/estimate=0, transfer/end=0, logged_in=0 (or call `network_free_map_transfer()` plus logged_in reset) before returning.

### [F3] Failed/absent map decompression still enters team select — Severity: Medium; Category: ignored error / stuck state; Location: 591-643
Evidence: `network_map_transfer_end=1;` precedes decompression; failures only `log_error("The map the server sent could not be loaded")`, then `compressed_chunk_data_offset=0; skins_apply_all(0);` with camera/screen already set at 588-589. Same if offset==0 and not cached.
Why wrong: no retry/disconnect/fallback; client proceeds as if map loaded. Trigger: corrupt/truncated zlib, VXL load failure, OOM, or StateData with no map. Effect: play/team-select on previous or empty map, desync, possible physics/render weirdness. Fix: track load success (cached or decompressed); on failure show popup and disconnect/return to server list, or re-request by clearing cached and not setting transfer_end.

### [F4] Map cache trusted solely by server-supplied CRC32 filename — Severity: Low; Category: untrusted input / desync; Location: 866-903
Evidence: filename built from `p->crc32`; if file exists and `map_vxl_load` succeeds, `network_map_cached=1` and MapCached is sent; `p->map_size` is never compared and file contents are never CRC-checked.
Why wrong: server chooses the CRC, so it can name any map already in the victim's cache while the real map differs; CRC32 collisions/planted cache files have the same effect. Trigger: hostile/buggy server sends MapStart076 with another cached map's CRC. Effect: client skips transfer and plays on wrong geometry/collision vs everyone else (Low, not Medium: a hostile server could already send that map directly; the added harm is desync from other clients and trusting a planted/colliding cache file). Fix: verify cached file size against expected decompressed size if known and compute CRC32 of the cached VXL, comparing to `p->crc32` under a defined CRC convention; otherwise do not claim cached.

### [F5] Any server system chat becomes the future disconnect reason — Severity: Low; Category: state lifetime / UI; Location: 261-272, 137-150, 2582-2587
Evidence: `CHAT_SYSTEM` from `PLAYER_ID_SERVER` copies body to `network_custom_reason`; it is cleared only at connect-sub start (2270/2360), and `network_reason_disconnect` prefers it over every code.
Why wrong: an informational system message long before disconnect, or a kick reason from an earlier phase, is shown for a later shutdown/full/ban disconnect. Trigger: server sends system chat, later disconnects for another reason. Effect: misleading popup/log. Fix: timestamp/expire the reason, clear it on StateData/login, or only accept it in a short window before disconnect.

### [F6] Established-session disconnect code 3 never returns to server list — Severity: Medium; Category: UI state machine; Location: 2579-2587
Evidence: `if(event.data != 3 || *network_custom_reason){ hud_change(&hud_serverlist); chat_showpopup(...); }` then connected/logged-in are cleared.
Why wrong: code 3 suppression is meant for the 0.75→0.76 probe, but there is no probe/established distinction. Trigger: server disconnects with reason 3 after login/map load and no custom reason. Effect: frozen in-game/loading screen with no connection and no popup; user must guess Escape. Fix: suppress only while a connect attempt is in its probe window (explicit flag), otherwise always change HUD.

### [F7] Team/class change and fall suicide count as a kill in stats — Severity: Low; Category: logic; Location: 1163-1181
Evidence: kill-confirm sound excludes team/class change, but stats do `if(p->killer_id == local_player_id) player_stats_kills++;` unconditionally (killer==victim fall included), plus death increment.
Why wrong: changing team/weapon inflates kills and deaths; fall suicide counts both. Trigger: local team/class change or fall death. Effect: wrong session stats. Fix: require `killer != victim` and exclude `KILLTYPE_TEAMCHANGE/CLASSCHANGE` (decide explicitly whether team-change death counts as death).

### [F8] OrientationData pitch uses un-normalized Y — Severity: Low; Category: math/coordinate; Location: 1045-1057
Evidence: accepts vector length 0.5-2.0, then `clamped_y=oy` clamped to [-1,1], `camera_rot_y=acosf(clamped_y)`, while yaw `atan2f(ox,oz)` is scale-invariant.
Why wrong: pitch must use `oy/lenv`. Trigger: server sends scaled direction e.g. (0.9,1.2,0), len 1.5: code gives pitch 0, correct is acos(0.8)=0.644 rad. Effect: server-forced view snaps too far up/down. Fix: `clamped_y = oy / lenv` before clamping.

### [F9] Weapon release/press swallowed while sprinting — Severity: Medium; Category: gameplay/input; Location: 2674-2683
Evidence: buttons sent only if `packed != network_buttons_last && sprint == 0`; `network_buttons_last` updated only when sent.
Why wrong: press+release during sprint is never reported (arguably intended), but press before sprint then release during sprint leaves server believing fire is held until sprint ends. Trigger: hold LMB, sprint, release LMB. Effect: continued firing/ammo drain/sound server-side while sprinting; conversely a click fully inside sprint vanishes. Fix: always send transitions to released (both buttons up), or send on sprint start a forced release and update last.

### [F10] Connect ignores address-parse failure; port truncates — Severity: Medium; Category: uninitialized/ignored error; Location: 2261-2268
Evidence: `ENetAddress address; ... enet_address_set_host(&address, ip); address.port = port; peer = enet_host_connect(...)` with no return check, no ip/port validation, address otherwise uninitialized.
Why wrong: invalid host can leave `address.host` unset/garbage depending on ENet; port 70000/-1 truncates into `enet_uint16` while `network_current_port`/client-key keep the original. Trigger: bad hostname/IP or out-of-range port from config/UI/direct caller. Effect: connect to wrong/garbage endpoint or misleading identity key. Fix: zero-init address, check `enet_address_set_host` return, validate `ip && 0<port<=65535`, fail with popup.

### [F11] Disconnect drain loop is unbounded — Severity: Medium; Category: DoS / freeze; Location: 2242-2252
Evidence: `while(client && peer && enet_host_service(client,&event,3000)>0)` destroys RECEIVE packets and only exits on DISCONNECT/timeout.
Why wrong: a server that keeps sending keeps the loop (and UI thread) alive indefinitely; CONNECT/other events also loop. Trigger: hostile/buggy server floods during user disconnect. Effect: indefinite freeze on disconnect. Fix: overall deadline (e.g. 3s total) and max packet count; break to peer_reset/host_destroy.

### [F12] network_service processes unbounded packets and logs each — Severity: Medium; Category: DoS / hot path; Location: 2547-2577
Evidence: `while(network_poll_event(&event))` with `log_debug("Packet id %i")` per packet and `log_error` per unknown id; handlers include map append, block edits, chat popups, decompression via StateData.
Why wrong: no per-frame packet/byte/time budget. Trigger: server floods small packets (or unknown IDs) faster than handlers/log IO drain. Effect: frame never returns, input/render starve, log disk fill. Fix: cap packets/bytes per service call (carry over next frame), rate-limit unknown-ID logging, drop log_debug in hot path or sample it.

### [F13] Intel/base/territory floats from StateData and IntelDrop are unvalidated — Severity: Low; Category: untrusted float; Location: 543-551, 1487-1513
Evidence: StateData CTF/TC gamemode bytes are memcpy'd wholesale; IntelDrop stores `p->x/y/z` directly, unlike MoveObject/CreatePlayer which call `net_coord_f32`.
Why wrong: NaN/Inf/huge intel or territory positions enter rendering/distance code. TerritoryCapture (1546-1552) likewise applies the territory team and plays the sound before validating tx/ty, then returns before the capture/win message. Trigger: hostile server StateData/IntelDrop with NaN. Effect: disappearing intel, NaN HUD/minimap values, possible downstream NaN spread. Fix: validate all gamemode float triples after copy (reject packet or zero the object) and validate IntelDrop like MoveObject.

### [F14] ProgressBar NaN becomes full progress; capturing team unchecked — Severity: Low; Category: untrusted float; Location: 1580-1586
Evidence: `progress = max(min(p->progress,1.0F),0.0F)` with macros `min(a,b)=((a)<(b)?(a):(b))`, `max(a,b)=((a)>(b)?(a):(b))`; `team_capturing` (uint8) stored raw. (`rate` is a signed `char` in network.h:483, so it cannot be NaN; that part of the original claim is withdrawn.)
Why wrong: NaN fails both comparisons and yields 1.0. Trigger: ProgressBar progress=NaN. Effect: capture bar shows complete with an arbitrary capturing team. Fix: reject non-finite progress; clamp/validate team to TEAM_1/TEAM_2/spectator.

### [F15] HP/properties values exceed caps; SetHP applies before coordinate validation — Severity: Low; Category: validation/atomicity; Location: 1334-1352, 1958-1969
Evidence: `local_player_health=p->hp` (uint8, up to 255) and damage FX happen before `net_coord_f32` rejection; PlayerProperties copies health/blocks/grenades/ammo uint8s unchecked (`score` uint32 into `unsigned int players[].score`, player.h:131, is range-safe and withdrawn from this finding).
Why wrong: health/blocks/grenades/ammo (unsigned-char locals, player.h:59-62; int player ammo) can exceed game caps (100/50/3/magazine), and a bad-coordinate SetHP still damages. Trigger: hostile/buggy server values. Effect: HUD shows >100 health / excess inventory, inconsistent damage origin. Fix: validate coordinates first; clamp vitals to caps.

### [F16] Block stats count unplaced blocks; build overwrites solid blocks — Severity: Low; Category: logic/stats; Location: 393-412, 433-459
Evidence: ACTION_BUILD increments stats and `map_set` without `map_isair` (air only gates sound); BlockLine multi adds `player_stats_blocks_placed += blen` before checking each cell's y/air, single-line also overwrites.
Why wrong: recolouring/overwriting and line cells that were solid/out-of-height count as placed. Trigger: server echoes build on solid cell or line through terrain. Effect: inflated stats, unexpected recolour. Fix: count only cells actually changed from air; decide whether overwrite is intended and gate it.

### [F17] Acid grenades keep negative fuse; zero-velocity rocket hovers — Severity: Low; Category: gameplay edge; Location: 1297-1326
Evidence: rocket conversion only `if(p->fuse_length < 0 && !grenade.acid)`; inside, velocity rescaled only `if(vlen > 0.0001F)` but `rocket=1` and fuse reset regardless.
Why wrong: boss/zombie acid with negative fuse reaches `grenade_add` with negative fuse; rocket with ~zero velocity gets range/speed fuse at zero speed. Trigger: such Grenade packets. Effect: acid bursts on the first grenade update (`grenade.c:339`: elapsed > negative fuse); zero-velocity rocket hovers until its fuse ends. Fix: clamp fuse to >=0 for non-rockets; reject/zero-fuse rockets with tiny velocity.

### [F18] Connect-sub busy-waits 1s — Severity: Low; Category: performance; Location: 2274-2304
Evidence: success path spins `while(window_time()-start<1.0F)` calling `network_service`/`network_update` (incl. `chunk_queue_blocks`) with no sleep/yield. (Original packet-leak claim withdrawn: a non-CONNECT first event here is a DISCONNECT, which carries no packet; ENet queues CONNECT before RECEIVE for the sole peer.)
Why wrong: full CPU core for 1s per successful version attempt. Trigger: every connect. Effect: fan/CPU spike, UI unresponsive during loop. Fix: sleep/yield 1-5ms per iteration or service with timeout.

### [F19] Identifier split accepts malformed dotted hosts; outputs partially written on failure — Severity: Low; Category: parsing; Location: 2489-2528
Evidence: any string containing `.` is copied as IP (`....`, `1.2.3.4.5`, `a.b`); `*port_out` is set before IP validation; numeric branch accepts leading space/`+` via strtoul.
Why wrong: malformed server-list entries pass to resolver/connect (see F10) and callers ignoring return see a changed port. Trigger: `aos://a.b`, `aos://1.2.3.4.5:32887`. Effect: confusing DNS/connect attempts. Fix: validate dotted-quad octets (or explicitly allow hostname syntax), write outputs only on success.

### [F20] Room parse dereferences output pointers unchecked; password silently truncates — Severity: Low; Category: API contract; Location: 2463-2476
Evidence: only `text` is null-checked; `snprintf(code_out,9+1,...)` assumes ≥10-byte buffer, `snprintf(password_out,password_size,...)` assumes valid buffer; truncation result ignored.
Why wrong: NULL/small outputs crash or silently turn a long password into a wrong-password failure. Trigger: caller passes NULL or short password buffer. Effect: crash or misleading wrong-password prompt. Fix: validate `code_out && password_out && password_size>0`; return failure if password would truncate.

### [F21] CrushKick velocity accumulates without cap — Severity: Low; Category: physics; Location: 1790-1800
Evidence: each component bounded to ±1000 per packet, but `velocity.x += kick[0]; velocity.z += kick[1];` with no rate limit or total cap.
Why wrong: repeated packets stack unbounded horizontal velocity. Trigger: server/boss script spams CrushKick. Effect: tunneling through walls/out of map, physics NaN only after enormous counts but gameplay breakage immediately. Fix: cap resulting horizontal speed and/or minimum interval between kicks.

### [F22] Last-sent input/tool/position/orientation not reset across sessions — Severity: Medium; Category: stale state; Location: 97-103, 2172-2352, 2665-2739
Evidence: `network_keys_last/buttons_last/tool_last/pos_last/orient_last` are only updated on send (2092-2104, 2666-2723; `weapon.c:409-416` also updates buttons_last); pass-1 grep of all of src/ shows no module resets them on disconnect/connect/MapStart/respawn. Promoted from F22.
Why wrong: holding W and/or LMB through a server disconnect and rejoin leaves packed keys/buttons equal to the stale lasts, so no InputData/WeaponInput is sent until the player releases/re-presses; server sees no movement/fire input (position reports still go out). Same-facing respawn can likewise suppress the first OrientationData. Trigger: hold W/fire, get disconnected, rejoin without releasing. Effect: stuck/no-fire input desync. Fix: reset all lasts (tool=255, keys/buttons=0, pos/orient invalid, pos/orient timers=0) on disconnect, connect, MapStart and respawn.

### [F23] OrientationData straight up/down snaps yaw to 0 — Severity: Low; Category: math/coordinate; Location: 1045-1058
Evidence: `camera_rot_x = atan2f(ox, oz)` unconditionally after the length check; a vertical direction (ox=oz=0, oy=±lenv, which passes net_axis/length checks) gives atan2f(0,0)=0.
Why wrong: yaw is undefined for a vertical view direction and should be preserved, not reset. Trigger: server sends OrientationData looking straight up/down. Effect: view pitch goes vertical and yaw snaps to 0. Fix: only update `camera_rot_x` when `ox*ox+oz*oz` is non-negligible.

### [F24] network_map_cached not cleared across sessions — Severity: Low; Category: stale state; Location: 91, 595, 859-903, 2172-2352, 2579-2631
Evidence: `network_map_cached` is only assigned in read_PacketMapStart (859, 890); disconnect, server-disconnect, network_connect and network_connect_room never clear it, yet read_PacketStateData (595) skips decompression whenever it is set.
Why wrong: after a cached-map session, a following session whose server sends StateData without a preceding MapStart (buggy/hostile server, or MapStart allocation failure per F2) silently keeps the previous map instead of loading the sent chunks. Trigger: cached map, disconnect, rejoin such a server. Effect: wrong-map desync (see F3/F4). Fix: clear `network_map_cached` in network_disconnect, the server-disconnect handler, and at connect/connect_room start.

### [F25] Kill/intel/player-left handlers are not idempotent or connection-checked — Severity: Low; Category: state machine; Location: 798-822, 1124-1254, 1449-1538
Evidence: promoted from F25 — duplicate KillAction re-increments score/stats and re-saves corpse (no alive/connected check); IntelCapture +10/sound even for spectator/custom team with empty message, winning score reset skipped if message empty; IntelPickup unconditionally `chat_add`s the possibly-empty string (1535; `chat_add` in main.c:244-260 pushes an empty segment, so a blank line appears) plus sound for spectator; PlayerLeft prints for unknown/duplicate and for local id without clearing logged-in/camera.
Why wrong: replayed/duplicate or out-of-state packets corrupt score/stats/feed. Trigger: duplicate packets via demo/server script or buggy server. Effect: inflated score/stats, blank chat lines, misleading disconnect message. Fix: require connected (and alive where relevant), ignore already-dead victim, gate sounds/messages on valid team.

## Suspected issues / needs runtime test
### [S2] ExistingPlayer marks possibly-dead/spectator players alive at reset position; team unchecked — Severity: Medium (suspected); Category: protocol semantics; Location: 674, 680-710; also CreatePlayer team 732-794
Evidence: weapon/held validated, team stored raw; `alive=1` with no position (player_reset default) until WorldUpdate. Test: join server where an existing player is dead/spectating; see ghost at origin/wrong team colour. Fix: validate team in {TEAM_1,TEAM_2,TEAM_SPECTATOR}; only set alive for non-spectators if protocol guarantees, else defer alive until position/alive evidence.

### [S3] Chat/name colour-control injection — Severity: Low (suspected); Category: UI spoofing; Location: 238-312, 152-178
Evidence: CP437 bytes <0x80 pass through (per charset.h), including `\1`-`\6` colour codes and controls; body/name interpolated into chat strings. Test: player sends chat/name containing colour codes/newlines; check fake system-message appearance. Fix: strip/escape control bytes in names and chat bodies except server system types.

### [S4] Malformed ExtInfo leaves prior negotiation and sends no reply — Severity: Low (suspected); Category: negotiation state; Location: 1823-1826, 1841-1948
Evidence: if `len-1 < length*2`, function silently returns; duplicate entries with one v0 and one v≥1 negotiate on. Test: send valid ExtInfo then truncated ExtInfo mid-session; check extensions stay enabled and server waits for reply. Fix: on malformed ExtInfo, reset negotiated flags to false (or explicitly keep-and-reply) and log once.

### [S5] Orientation send can stall on acos(dot>1) — Severity: Low (suspected); Category: math; Location: 2717-2721
Evidence: cross-file `angle3D` is `acos(dot)` unclamped, comment says vectors should be normalized. If local orientation magnitude drifts >1, dot>1 gives NaN, `NaN > threshold` is false, and `network_orient_last` never updates. Test: instrument orientation length; force 1.0001 scale. Fix: clamp dot to [-1,1] in angle3D or compare dot against cos(threshold) directly.

### [S6] Remote button timestamps reset every packet; server can force local jump/tool — Severity: Low (suspected); Category: input state; Location: 1080-1085, 1094-1103, 1112-1115
Evidence: `lmb_start/weapon_last_shot=window_time()` whenever primary is set, not on rising edge; InputData sets local `physics.jump`; SetTool changes local held_item without updating `local_player_lasttool`. Test: remote holds fire with repeated WeaponInput (charge/auto timing), server sends Input/SetTool for local id. Fix: timestamp only on 0→1; ignore local-id Input/SetTool or sync lasttool.

### [S8] Outfit applied without negotiation; edit-mode/daytime gated even in demos — Severity: Low (suspected); Category: extension gating; Location: 1747-1772, 1818-1821, 2800-2834
Evidence: narrowed in pass 1 — flashlight/VR/pie/smoke/teamplay/daytime receivers gate on `negotiated` in the callee (VR/teamplay also allow demo playback), and PlayerProperties is always advertised (1907-1910). Remaining: `player_outfit_ext_set_player` (player.c:150) has no negotiation check, while edit-mode (2801) and daytime return if not negotiated — a demo recorded after the handshake may lack ExtInfo, so its edit batches/daytime are dropped. Test: play such a demo; send unnegotiated outfit packets. Fix: consistent policy: require negotiation live, allow in demo playback.

### [S9] Re-init assumes invariants; server-slot local id acted on — Severity: Low (suspected); Category: lifecycle; Location: 119-126, 1783, 1973-1979, 2090-2091, 2665, 2836-2841
Evidence: `enet_initialize()` return ignored; `network_init_host` destroys host/peer but not connected/logged-in/room, so a re-init while connected leaves session flags set with peer=NULL. (Original OOB claim withdrawn: `local_player_id` is `unsigned char` and `players[PLAYERS_MAX=256]`, player.h:32-34,58, so indexing is always in bounds; the residual issue is acting on the 255 server slot, e.g. `network_updateColor` before login.) Test: call network_init twice while connected. Fix: check enet_initialize, clear session flags in init_host.

### [S10] Oversize sends silently dropped; glowing prediction before send success — Severity: Low (suspected); Category: ignored error; Location: 2027-2061, 2108-2122
Evidence: body >511 refused with only log_warn; `network_note_glowing_build` runs before peer/transport success, room stats increment even if `transport_send` fails (return ignored). Test: caller sends 512-byte packet; build while peer disconnecting. Fix: return status from network_send, note glowing only after successful queue, check transport_send result.

### [S11] Far-outside coordinates accepted — Severity: Low (suspected); Category: coordinate assumptions; Location: 348-397, 423-462, 751, 985-1010, 2781-2784
Evidence: narrowed in pass 1 — map dimensions are fixed (`map.c:50-51` 512x64, never reassigned in src/), so `63-z` is consistent, not a bug. Remaining: `net_coord_f32` allows ±65536, far outside a 512x512x64 map; far spawns/corrections may break physics/render culling. Test: CreatePlayer at (60000,60000,60000). Fix: clamp coords to map bounds plus margin.

### [S12] MapChunk/batch trust caller lengths; batch unbounded — Severity: Low (suspected); Category: untrusted input/perf; Location: 180-225, 2765-2798
Evidence: MapChunk does not null-check `data` when len>0 (dispatcher guarantees non-null, so this is fuzz-contract only; the original 32-bit `required` wrap claim is withdrawn — len is a non-negative int and offset is capped at 64MiB, so the sum cannot wrap size_t). BlockBatch iterates `(len-3)/12` blocks with no cap. Test: demo/fuzz harness with null lengths; 10MB batch packet timing. Fix: `if(!data) return;` cap batch blocks per packet.

## Gameplay / physics / feel risks
- Input feel: F9 (sprint weapon release), F22 (stale last-sent state after reconnect), S5 (orientation stall), S6 (remote fire timestamps/local jump).
- Movement/physics: F21 (kick stacking/tunneling), S11 (height/coordinate assumptions), F17 (hovering rocket/acid fuse).
- Session flow: F3/F4 (wrong/no map), F6 (stuck screen), F11/F12 (freeze under flood), S2 (ghost existing players), F25 (duplicate-packet score/blank chat).
- No dt/frame-rate dependence found in this file itself; position reporting is time-gated (~0.85-1.0s, 2701-2716) and orientation at 120Hz with 0.5° threshold, both intentional-looking. Position threshold is squared distance >0.01 (0.1 block), so a final <0.1-block move may never be reported — minor server/client offset.

## Suggestions (not bugs)
1. Add a fuzz/demo-replay harness feeding truncated/random packets to every `packets[]` handler under ASan/UBSan; benefit: catches F1-class reads; effort: medium, low risk.
2. Centralize packet validation helpers (`require_len`, `valid_player`, `valid_team`, finite-vec3) and use them in intel/state/progress handlers; benefit: consistency; effort: medium.
3. Replace per-packet `log_debug` and repeated `log_warn` with rate-limited counters; benefit: hot-path/log-flood reduction; effort: low.
4. Assert packet-ID uniqueness in `network_init` (debug build table of names); benefit: extension ID collisions fail loudly instead of overwriting handlers; effort: low.
5. Reset all session-scoped globals in one `network_reset_session()` used by disconnect/connect/server-disconnect (chat, cached flag, lasts, WU interval, custom reason policy); benefit: prevents F22/F5-class leaks; effort: medium, test reconnect flows.
6. Truncate outgoing chat on UTF-8 codepoint boundary (2135-2148 can split a sequence at capacity); benefit: no invalid UTF-8 to server; effort: low.
7. Seed/jitter position interval with a local RNG instead of global `rand()` (2709); benefit: no perturbing other systems' randomness; effort: low.
8. Document/validate `network_room_parse` buffer contract in network.h and return distinct truncation error; benefit: F20; effort: low.

## Cross-file checks
- `network.h` packet structs/IDs (lines 123-522): field types/sizes for ChatMessage message[255], Existing/Create name[17], StateData team names[10] vs `player.h:40-44` team name[11], MapStart075/076 sizes, KillAction/ProgressBar/MoveObject/Territory types, ExtInfo entries[256], PlayerProperties layout (F1), PACKET_EXT_BASE/extension IDs.
- `player.h:32-33`: PLAYER_ID_SERVER=255, PLAYER_COUNT_MAX=255; `grenade.h:28-29`: boss thrower IDs 254/255 (implies reserved slots pass `<PLAYERS_MAX`); kill types 0-6 in `network.h:259-265` all covered by KillAction switch.
- `netfloat.h:35-53`: finite/coord (±65536)/axis (±2) semantics for F8/S11.
- `map.c:1012-1020`: `map_cube_line` capped 64, `map_cube_line_full` capped 1200 — matches buffers at 445 and 2078, so no overflow there.
- `common.h:125-138`: min/max macros (F14), distance3D is squared distance, angle3D is unclamped acos (S5).
- `edit_mode.c:25-27`: edit_mode_player bounds-checks ID; `player.c:150-154`: outfit setter indexes by uint8 ID; `client_key.c:221-224`: response builder checks size/negotiation; `charset.h:47-53` + `charset.c:111-123`: printable-ASCII and CP437 conversion contract (S3); `file.c:191-195`: file_load_sized basics; `damagenumbers.c:184-187`: damage-marker victim bounds; `demo.c:363-364`: demo dispatch into same packet table.
- Verified in pass 1: `player.h:32-34` PLAYERS_MAX=256 (255 server slot), `local_player_id`/health/blocks/grenades unsigned char, `players[].score` unsigned int, ProgressBar `rate` is `char`, map size fixed 512x512x64, no src/ module resets the F22 last-sent globals, flashlight/VR/pie/smoke/teamplay/daytime receivers gate on negotiation in the callee, `chat_add` pushes empty segments, `grenade.c:339` burst test. Not verified: transport_* contracts (headers outside src/).

## Coverage statement
Read all lines 1-2889 in two sequential chunks (1-1600, 1601-2889) plus the cross-file snippets listed above. Not verified: runtime behaviour, ENet/transport library internals, delegated extension handlers' own validation, demo packet length guarantees, and callers outside this file. Findings depending on those are labelled Suspected rather than Confirmed.

## Verification pass 1
- Source lines re-read: 2889; findings checked: 33 (F1-F21, S1-S12); corrections: 14 — (1) F4 downgraded Medium→Low, (2) F13 expanded with TerritoryCapture partial-apply, (3) F14 rate-is-char correction, (4) F15 score/health type corrections, (5) F17 burst effect proven, (6) F18 packet-leak claim removed, (7) S8 narrowed to outfit/edit/daytime, (8) S9 local-id OOB claim removed, (9) S11 fixed-height claim removed, (10) S12 size_t-wrap claim removed, (11) S1 promoted to F22, (12) S7 promoted to F25, (13) missed F23 added, (14) missed F24 added; false positives removed/downgraded: 5 partial claims (F18 leak, S8 gated extensions, S9 OOB, S11 height, S12 wrap) plus F14/F15 sub-claims; missed findings added: F23 (vertical OrientationData yaw snap), F24 (network_map_cached stale across sessions); coverage fixes: none to ranges (table already tiles 1-2889 contiguously), ID references updated for F22/F23/F24/F25; remaining unverified: ENet enet_address_set_host failure semantics (F10), transport_* contracts, cache CRC convention (F4), protocol intent behind remaining Suspected items (S2-S6, S8-S12), runtime behaviour.
