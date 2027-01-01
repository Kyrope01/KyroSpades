# Audit: src/teamplay.c
- Lines/bytes: 287 lines, 12246 bytes. Role: Teamplay v1 wire/state port of ZeroSpades (GPL-3.0-or-later, lines 1-4): parses server sub-packets (features/north vector, pings, player marks), sanitizes UTF-8 reason strings, ticks ping/mark lifetimes and ESP-overlay fade, sends local pings, and serializes initial state for demo recording. Overall risk verdict: **Low** — the parser itself is unusually careful (length checks, IEEE-bit NaN/Inf tests that survive `-ffast-math`, strict UTF-8 validation), and byte-sized IDs / `local_player_id` (unsigned char) cannot overflow the 256-entry ping/mark arrays or `players[PLAYERS_MAX]` (`PLAYERS_MAX` is 256, `player.h:29-34`, including the 255 server sentinel slot). Confirmed: 5 Low (F1-F5). Suspected: 7 Low (S1-S6). Remaining risk is spam, feature-gating and state edges that can leave stale or invisible-but-audible pings/marks; no Critical/High/Medium found.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-4 | License/provenance | GPL port attribution to ZeroSpades Teamplay/NetClient | OK; vendored-port, audited as integrated code |
| 5-15 | Includes | math/stdint/stdio/string + common/network/player/teamplay/chatlog/sound/demo headers | OK (bool/size_t via headers) |
| 16-27 | Globals | `teamplay_pings/marks[256]`, pending-mark queue + present flags, overlay held/alpha, features, north vector (0,-1), negotiated flag | OK; pending design see S2 |
| 28-48 | `le32/lefloat/floatbits/tp_nan/tp_inf/tp_finite/putfloat` | LE wire decode/encode; bit-level NaN/Inf/finite tests immune to fast-math | OK; float-size assumption see Suggestions |
| 49-87 | `teamplay_reason` | Strict UTF-8 validate (overlong/surrogate/>U+10FFFF rejected), drop NUL/CR/LF/C0/DEL, 64-byte cap without splitting codepoints, trim spaces/tabs | Mostly OK; F5, S5 |
| 88-95 | `teamplay_reset_map` | Clears pings/marks/overlay; deliberately preserves pending marks | S2 |
| 96-107 | `teamplay_reset_connection`, negotiated/feature accessors | Clears negotiated/pending/features/north, then map state; `can_ping/can_overlay` gate on negotiated+feature bit | S6 |
| 108-130 | `teamplay_mark_color` | Base mark colour; for alive same-team non-local player with ESP feature, blinks to team colour at 1 Hz via `game_time()` phase (guarded range) | OK (IDs bounded by the 256-entry arrays) |
| 131-143 | `teamplay_overlay_hold/opacity`, `player_spawned`, `player_left` | Hold flag; opacity gated by `can_overlay`; spawn clears clear-on-respawn marks; leave clears ping/mark/pending | S2 (spawn vs pending) |
| 144-151 | `teamplay_apply_pending` | Copies queued marks into live slots, clears present flags | S2 |
| 152-166 | `teamplay_tick` | Rejects non-finite/negative dt; overlay alpha Euler approach; ages pings, decrements finite ping/mark remaining, deactivates at ≤0 | F3, F4 |
| 167-173 | `surfaces/valid_duration/valid_position` | Surface mask/default; duration non-NaN ≥0 (Inf = endless); position finite, x/y∈[0,512], z∈[-64,64] | F1 |
| 174-191 | `teamplay_receive` gate + sub 0 | Requires data/len and (negotiated or demo); features = byte&7, ESP-off clears overlay; north vector normalized via double `hypot`, fallback (0,-1) | S1 |
| 192-217 | `teamplay_receive` sub 1 (ping) | len≥23; duration/position validation; dropped while map-loading, nonzero dropped while seeking; stores ping (id 255 = server slot), sanitizes reason at offset 23, chat line if not world-surface, beep | F1, F2, S3, S4 |
| 218-245 | `teamplay_receive` sub 2 (mark) + fallthrough | len≥12, id≠255; builds zeroed mark (removal if duration 0) or active mark with surfaces/flags/BGR/reason at offset 12; queues while map-loading else applies; unknown sub-ID returns false | F1, S1, S6 |
| 246-261 | `teamplay_send_ping` | Gates on can-ping/connected/logged-in/not-demo/valid pos/alive/non-spectator; 23-byte header (id 255, rest server-assigned) + cleaned reason ≤64; `network_send` | F2 |
| 262-287 | `teamplay_record_initial` | Records sub-0 packet (11 B incl. packet ID) then each active mark id<255 as sub-2 packet with remaining/endless duration, raw sent surfaces, flags, BGR, reason; pings intentionally not resurrected | OK; pending marks not recorded (S2) |

## Confirmed bugs
### [F1] Reserved/undefined surface bits produce surfaces 0 or 4: invisible ping/mark that still beeps and chats — Severity: Low; Category: logic/malformed-input
- Location: lines 167, 204, 207-215, 229.
- Evidence: `static uint8_t surfaces(uint8_t sent) { return sent ? (sent & 7) : (TEAMPLAY_WORLD | TEAMPLAY_MAP); }`
- Why wrong: only bits 1 (WORLD) and 2 (MAP) are defined (`teamplay.h:18-19`), yet the mask is 7. A nonzero byte with no defined bit set (4, 8, 12, 16, …) yields surfaces 4 or 0 — neither the default nor any drawn surface. The ping is stored active, drawn nowhere (draw loops require WORLD/MAP bits), yet `!(p->surfaces & TEAMPLAY_WORLD)` is true so it still posts chat and beeps. A mark likewise occupies the slot invisibly and is re-recorded verbatim via `sent_surfaces`.
- Trigger: server (buggy/malicious/future protocol revision using bit 2+) sends ping surfaces=4 or 8 with a reason.
- In-game/runtime effect: disembodied beep + chat line with no marker to look at; invisible mark state.
- Suggested fix: `uint8_t s = sent & 3; return s ? s : (TEAMPLAY_WORLD|TEAMPLAY_MAP);` or reject the packet if `sent && !(sent&3)` (likewise narrow the features mask at line 180 to defined bits).

### [F2] No rate limiting on ping beep/chat (receive) or ping send — Severity: Low; Category: robustness/griefing
- Location: lines 207-215 (chat+`sound_create` per accepted packet), 247-260 (send).
- Evidence: every accepted sub-1 packet unconditionally reaches `chat_add(...)` (when not world-surface) and `if(!demo_mute_effects()) sound_create(SOUND_LOCAL, &sound_beep1, 0, 0, 0);` — even a refresh of the same id with identical position/reason.
- Why wrong: nothing in this file debounces per-id or globally; protection depends entirely on the server throttling forwarded client pings, which this file cannot assume.
- Trigger: a player (via a permissive server) or server spams pings at packet rate.
- In-game/runtime effect: beep spam and chat flooding; chat history pushed out.
- Suggested fix: static last-beep timestamp (e.g. ≥0.25 s global cooldown) and only chat when id/reason/position changed or on a similar cooldown; add a small client-side send cooldown in `teamplay_send_ping`.

### [F3] Overlay fade is frame-rate dependent (Euler step, saturates at low fps) — Severity: Low; Category: gameplay/feel
- Location: line 155. Evidence: `overlay_alpha += (target - overlay_alpha) * fminf(1.f, dt * 14.f);`
- Why wrong: factor `14*dt` vs true exponential `1-exp(-14dt)`: at 20 fps factor is 0.70 vs 0.503; at dt ≥ 1/14 s (~71 ms, a hitch or low-end machine) alpha snaps instantly to target. Same hold therefore fades noticeably faster at low frame rates. Alpha also never exactly reaches 1 (asymptotic; negligible).
- Trigger: hold overlay key at 20 fps vs 144 fps.
- In-game/runtime effect: inconsistent ESP overlay fade feel; pop-in after frame hitches.
- Suggested fix: `float k = 1.f - expf(-14.f * dt); overlay_alpha += (target - overlay_alpha) * k;` plus snap when `|target-alpha| < .001f` on both ends.

### [F4] Endless ping `age` grows unbounded and can become Inf — Severity: Low; Category: edge-case/numeric
- Location: lines 160-161. Evidence: `p->age += dt;` with no cap; dt is only checked finite/≥0 (line 153), so one tick with a huge dt (e.g. a crafted demo timestamp jump; demo tick dt is a timestamp difference, `demo.c:553,686,713`) or a very long session drives age to Inf / float-precision freeze (increments below ULP lost far earlier).
- Why wrong: age consumers are animation, not fade (`fade()` at `teamplay_draw.c:26-28` uses `remaining`): `sinf(age*…)` for rim blink (`teamplay_draw.c:61`) and map bob (`teamplay_draw.c:152`), and `(int)fmodf(fmaxf(0.f,p->age)*24.f, frames)` for sprite frame (`teamplay_draw.c:80`). At age=Inf these give NaN blink/bob offsets and a NaN-to-int cast (UB in C) on the sprite path; well before Inf, large age makes the pulse steppy/frozen.
- Trigger: endless-duration ping + huge seek/timestamp tick, or very long session.
- In-game/runtime effect: ping rim/bob may vanish or freeze and sprite frame selection is UB at Inf, instead of a steady marker.
- Suggested fix: wrap or cap age in tick, e.g. `p->age += dt; if(p->age > 3600.f) p->age = fmodf(p->age, 20.f);` (20 s is a whole number of blink/bob periods), or clamp dt's contribution to age.
### [F5] Reason sanitizer passes C1 controls and bidi/zero-width format characters — Severity: Low; Category: input sanitization vs stated intent
- Location: lines 50-51, 75. Evidence: comment says "Drop malformed UTF-8, embedded NUL and control characters", but the drop test is only `cp == 0 || cp == '\r' || cp == '\n' || cp < 32 || cp == 127`.
- Why wrong: U+0080–U+009F are Cc control characters (incl. U+009B CSI) and pass; so do bidi overrides/isolates (U+202A–202E, U+2066–2069), zero-width chars and U+FEFF, which reach `chat_add` and mark/ping labels.
- Trigger: ping/mark reason containing UTF-8 for U+202E etc.
- In-game/runtime effect: depends on renderer/font: possible text-order spoofing of the "name: reason" chat line or invisible padding; at minimum contradicts the documented sanitization. (Tab is dropped by `cp<32`, making the `\t` trims at 83/86 dead code — harmless.)
- Suggested fix: also drop `cp>=0x80 && cp<=0x9f`, `cp>=0x200b && cp<=0x200f`, `cp>=0x202a && cp<=0x202e`, `cp>=0x2066 && cp<=0x2069`, `cp==0xfeff`.

## Suspected issues / needs runtime test
### [S1] Feature bits don't gate receiving/displaying pings and marks — Severity: Low; Category: state/feature gating (suspected)
- Location: lines 174-175 (gate is negotiated/demo only), 180-184 (ESP-off clears only overlay held/alpha), 192-242 (sub-1/2 never check `TEAMPLAY_FEATURE_PING/ESP`).
- Evidence: draw loops gate only on `active` + surface bit (`teamplay_draw.c:137,173,221,231`); grep confirms no `teamplay_features`/`teamplay_can_*`/`negotiated` reference anywhere in `teamplay_draw.c`, and its entry gates are only scene/connected/demo/map-transfer (world, `teamplay_draw.c:129-130`) and extent/size (map, `teamplay_draw.c:216-218`). `teamplay_mark_color` (line 112) checks the ESP feature but not `negotiated`.
- Why wrong (if features are meant to gate display, not only sending/overlay): server negotiates extension with features=0, or later revokes ESP/PING via sub-0: existing marks/pings stay until expiry and new ones are still accepted, beeped and drawn; only overlay opacity and mark blinking respect the feature.
- Trigger/test: sub-0 features=0 then sub-1/sub-2; observe marker/beep. Also revoke ESP mid-mark.
- Suggested fix: in sub-1 require `teamplay_features & TEAMPLAY_FEATURE_PING` (except demo playback), in sub-2 require ESP likewise; on feature revocation clear corresponding active state.

### [S2] Pending-mark lifecycle: stale across map loads, spawn doesn't clear pending, not recorded — Severity: Low; Category: state machine (suspected)
- Location: lines 89-95 (reset_map preserves pending), 133-136 (spawn clears only live mark), 137-143 (leave *does* clear pending — asymmetry), 144-151 (apply unconditionally overwrites live), 263-286 (record_initial ignores pending).
- Why wrong: (a) a mark queued during map load A survives a second `teamplay_reset_map` (aborted load/new map) and is applied into the wrong map; (b) a clear-on-respawn mark queued while loading, followed by that player's spawn before `apply_pending`, is resurrected; (c) starting a demo recording during loading loses queued marks; (d) apply overwrites a newer live mark if a live sub-2 arrived between load-end and apply; (e) pending `remaining` is never aged while queued (`teamplay_tick` decrements only live marks, lines 163-164), so a 2 s mark queued during a long load is applied at full duration afterwards.
- Trigger/test: sequence-level; needs caller ordering (apply callers: `main.c:3172`, `network.c:647`, `demo.c:707`). Test aborted-load and spawn-during-load scenarios.
- Suggested fix: generation counter for pending (invalidate on reset_map unless queued after it), clear pending in `player_spawned` when `pending_marks[id].clear_on_respawn`, include pending marks in `record_initial`.

### [S3] Pings arriving during map loading (incl. removals) are silently dropped; seek loses active pings — Severity: Low; Category: feature silently not working (suspected/design)
- Location: line 198 `if(map_loading || (seeking && duration != 0)) return true;` vs marks queued at 236-238.
- Why wrong: marks were explicitly made load-proof (lines 19-20) but a long/endless ping sent just before/during load vanishes; a removal during loading is also dropped, so if the ping predates loading and `reset_map` hasn't run yet, a stale ping survives into the new map until expiry. During demo seek, a ping active at the target time but started earlier is likewise absent (pings are events, cf. lines 272-273 — may be intended).
- Trigger/test: server sends endless ping during map transfer; check marker after load. Confirm intended semantics vs ZeroSpades.
- Suggested fix: queue latest ping per id like pending marks (at least endless/long ones and removals), or document the drop as protocol intent.

### [S4] Ping/mark attribution not validated against connection/team — Severity: Low; Category: trust/spoofing (suspected)
- Location: lines 194-215, 220-242 (no `connected`/team check on id; disconnected id still chats reason unattributed, line 209-212).
- Why wrong: client trusts server-assigned id completely; a server relaying player pings without rewriting id, or a malicious server, can attribute chat/markers to another player or an enemy (whether draw filters by team could not be confirmed from consulted lines). Reason text can also forge a prefix (`Admin: …`) since only the real name is prepended when connected.
- Trigger/test: sub-1 with id of a disconnected/enemy player, surfaces=MAP, reason set; check chat + marker. Also verify `players[id].name[17]` (`player.h:111`) is always NUL-terminated before `%s` at line 211 — use `%.16s` defensively.
- Suggested fix: ignore/attribute-to-server pings whose id isn't connected; decide and enforce team visibility in receive or draw.

### [S5] `teamplay_reason` scans unbounded input length — Severity: Low; Category: performance/DoS (suspected)
- Location: lines 52-79, called with `len-23`/`len-12` (206/234) and `strlen(reason)` (256).
- Why wrong: output caps at 64 bytes and breaks once full *of valid chars*, but a huge trailing payload of invalid/control bytes is scanned in full; packet length caps live outside this file and weren't verified. No NULL check on `out`/`s` either (all in-file callers are safe).
- Trigger/test: sub-1 packet with multi-MB invalid-UTF8 tail if the network layer permits it; measure frame hitch.
- Suggested fix: cap scan, e.g. `if(len > 512) len = 512;` (protocol reason is ≤64 bytes), and guard `!out || (!s && len)`.

### [S6] `set_negotiated(false)` leaves stale state live — Severity: Low; Category: state (suspected)
- Location: line 104 (setter touches nothing else).
- Evidence: the only caller is extension negotiation (`network.c:1845`, `teamplay_set_negotiated(supports_teamplay)`); other paths call `reset_connection` (`network.c:2183,2309,2431,2612`). Unknown sub-IDs are *not* a problem: both receive callers ignore the return value (`network.c:2831`, `demo.c:701`), so a future sub-ID 3 is silently dropped.
- Why wrong: if a second extension packet renegotiates teamplay off mid-session, disabling negotiation alone leaves features/pings/marks live and ticking/drawing (receive is blocked, display isn't; mark blinking checks only the feature bit, line 112).
- Trigger/test: send extension info without teamplay after marks/pings are active, without a reset; watch markers.
- Suggested fix: `teamplay_set_negotiated(false)` → clear features/overlay and map state (or call `teamplay_reset_connection()` there).

### [S7] Demo playback: overlay gated by `negotiated` despite demo receive bypass — Severity: Low; Category: state/feature gating (suspected)
- Location: lines 106-107, 132, 154 vs 175.
- Evidence: `teamplay_receive` accepts packets when `demo_is_playing()` even if not negotiated (line 175) and sub-0 sets `teamplay_features` (line 180), but `teamplay_can_overlay()` requires `negotiated && ESP` (line 107), so `teamplay_overlay_opacity()` stays 0 and tick's overlay target stays 0 (lines 132, 154). Demo start/seek calls `teamplay_reset_connection()` (`demo.c:512,645`), clearing `negotiated`, and no demo path calls `teamplay_set_negotiated` (only `network.c:1845`). Marks/pings still draw (no feature/negotiated gate in draw) and mark blinking checks only the feature (line 112) — inconsistent with the overlay.
- Why wrong: if the ESP overlay is meant to work in demo playback, it never can after a demo reset; if it is meant to be live-only, the receive bypass + feature-only blink are the odd ones out.
- Trigger/test: play a demo containing sub-0 with ESP feature and marks; hold the overlay key and check opacity vs mark visibility.
- Suggested fix: allow demo playback in `teamplay_can_overlay()` (`(negotiated || demo_is_playing()) && (features & ESP)`), or set negotiated during demo bootstrap; confirm intended demo semantics first.

## Gameplay / physics / feel risks
No physics/collision in this file. Feel risks are F3 (overlay fade frame-rate dependence), F2 (beep/chat spam), F4 (endless-ping animation ageing), S3 (pings lost across map load/seek), and the 1 Hz mark blink (lines 121-124) which is wall/demo-clock phase based, so all marks blink in sync — presumably intended. Demo-playback overlay gating is S7. Position bounds (x/y≤512, z∈[-64,64], line 171) accept markers exactly on/outside the voxel border; harmless for a marker. Send-side transform is the caller's (`pie_menu.c:316` passes `x, z, 63-y`).

## Suggestions (not bugs)
1. `_Static_assert(sizeof(float)==4)` — `floatbits` (line 40) hardcodes 4 while `lefloat/putfloat` use `sizeof`; exotic-float portability only. Effort trivial.
2. Clamp tick dt for overlay/expiry separately (e.g. overlay uses `fminf(dt,0.25f)`) so demo seeks don't snap fade while still expiring finite marks. Low effort, test seek feel.
3. Fuzz/ASan harness for `teamplay_receive` + `teamplay_reason` (truncated lengths 0-24, ids 0/254/255, NaN/±Inf/-0 durations, undefined surface/feature bits) — parser is small and pure enough; would have caught F1-class issues. Medium effort, high value.
4. Define or drop bit 4: feature and surface masks are 7 (lines 167/180) but only bits 1/2 are defined in `teamplay.h:16-19`; narrow masks to 3 or name bit 4. Trivial; prevents F1-style confusion.
5. `teamplay_record_initial`: use `strnlen(m->reason, sizeof m->reason)` (line 283) so a hypothetical unterminated extern-written reason can't overflow the 77-byte stack packet via `memcpy` (line 284). In-file invariant currently holds (reason always written by `teamplay_reason`/memset). Trivial.

## Cross-file checks
- `teamplay.h:14-22,24-48` — packet 112, feature/surface/flag constants (only bits 1/2 defined; masks of 7 admit undefined bit 4), `TEAMPLAY_PLAYERS 256`, struct/extern declarations (`reason[65]`). Why: bounds judgment for F1.
- `player.h:29-37,58,111,199` — protocol IDs 0-254, 255 = server sentinel with a storage slot, `PLAYERS_MAX (255+1)=256`, TEAM_1/2/SPECTATOR=255, `local_player_id` is `unsigned char`, `name[17]`, `players[PLAYERS_MAX]`. Why: disproves the original suspected `players[]` OOB (removed in Verification pass 1); S4 name question.
- `teamplay_draw.c:26-28,61,80,129-137,152,171-173,192-207,216-231` — `fade()` uses `remaining`, age drives `sinf` blink/bob and `fmodf` sprite frame; draw loops gate on active+surface (+connected for map marks); no feature/negotiated reference in the file. Why: F1/F4/S1/S7.
- `player.c:1340,1364-1369` — mark world-surface use and `teamplay_mark_color` call. Why: S1.
- `hud.c:2985-2997,5091` — pause-aware `tp_dt`, tick called when not demo-playing, overlay hold re-asserted per frame, `teamplay_can_overlay` consulted. Why: overlay/tick state judgment.
- `demo.c:247,334-338,512,553,560,645,686-713,754-760` — `game_time()` is window-time based, record_initial, reset_connection on demo start/seek, tick timestamp differences, receive return ignored, apply ordering. Why: S2/S3/F4/S6/S7.
- `network.c:647,688,746,809,838,1845,2183,2309,2431,2612,2831` — apply/spawn/leave/reset call sites, `set_negotiated` at extension negotiation, receive return ignored. Why: S2/S6.
- `main.c:3172`, `pie_menu.c:316` — apply_pending caller; send_ping caller with coordinate transform and chat fallback on false. Why: S2, send semantics.
- `common.h:177`, `network.h:47` — `chat_add` and `network_send` (void) signatures. Why: lines 212, 259.

## Coverage statement
Read all 287 lines (1-287) in one numbered pass; block table tiles 1-EOF contiguously. Cross-file evidence limited to the grep snippets listed above (no other file read in full). Could NOT verify: ZeroSpades reference semantics for feature gating/surfaces/chat-fallback/ping-drop/demo overlay (F1/S1/S3/S7 intent); team filtering in the `player.c` mark loop (S4); network/demo packet length caps (S5); `name[]` termination invariant (S4); internal rate caps in `chat_add`/`sound_create` (F2); caller ordering around aborted map loads (S2).

## Verification pass 1
- Source lines re-read: 287; findings checked: 12 (original F1-F5, S1-S7); corrections: (1) header verdict Moderate->Low with confirmed/suspected counts and coverage-row finding refs updated; (2) F1 expanded to undefined bit 4 (surfaces 4 or 0) with mask-3 fix; (3) F4 consumer evidence corrected — `fade()` uses `remaining`, age drives `sinf`/`fmodf` in teamplay_draw.c:61,80,152 incl. NaN-to-int cast at Inf, fix changed to wrap/cap; (4) ex-S2 evidence strengthened — no feature/negotiated gate anywhere in teamplay_draw.c; (5) ex-S3 gained pending-duration-not-aged point (tick lines 163-164); (6) ex-S7 narrowed to stale state on renegotiation; (7) suggestions fixed — north-magnitude item removed (normalized direction is scale-invariant), bit-4/fuzz items corrected, renumbered; (8) cross-file checks and coverage statement updated with verified PLAYERS_MAX/draw/demo/network facts; (9) suspected renumbered S2-S7 -> S1-S6 after S1 removal (new demo-overlay finding takes S7).
- False positives removed/downgraded: original S1 (`players[]` OOB) removed — `PLAYERS_MAX` is 256 with a sentinel slot for ID 255 (`player.h:29-34`) and `local_player_id` is unsigned char, so lines 115-117/209/249-250 are in bounds; ex-S7 unknown-sub-ID fatal-handling sub-claim removed — both receive callers ignore the return value (`network.c:2831`, `demo.c:701`).
- Missed findings added: S7 (demo-playback overlay gated by `negotiated` despite demo receive bypass, lines 106-107/132/154 vs 175).
- Coverage fixes: none to ranges — block table already tiled 1-287 contiguously with matching block names; only verdict-column finding IDs updated per corrections (1)/(9).
- Remaining unverified: ZeroSpades semantics for feature gating/surfaces/ping-drop/demo overlay; `player.c` team filtering; packet length caps; `name[]` termination; `chat_add`/`sound_create` internal rate caps; aborted-load caller ordering.
