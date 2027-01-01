# Audit: src/rpc.c

- Lines/bytes: 283 lines, 10,508 bytes.
- Role: Discord Rich Presence glue. It stores server name/URL, player/slot counts and join time in a static `rpc_state`, serializes a Discord activity JSON object with parson (only under `USE_RPC`), and pumps/throttles sends through `discord_ipc_*` from `rpc_update()`, honoring the `settings.discord_rpc` toggle live. Without `USE_RPC`, setters/init still run and `rpc_update()` is empty.
- Overall risk verdict: **Low overall, one Medium hot-loop bug.** No memory-corruption path was found in normal use: JSON ownership/error paths are unusually careful. The main defect is that a failed activity build/send retries every frame instead of at the 15s interval, contradicting the in-file comment. Remaining issues are API robustness (NULL/truncation/invalid UTF-8), dead state causing identical resends, unclamped party counts, a player count that includes the server sentinel slot, and lifecycle state not reset on deinit/re-init (restart sequences not reachable via the single current init/deinit call sites found; a redundant stop on shutdown is).

## Block-by-block coverage

| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-19 | License header | GPL notice for KyroSpades | OK |
| 20-44 | Includes, `DISCORD_APP_ID`, `RPC_UPDATE_INTERVAL` defaults | Pulls common/log/player/config/parson/rpc headers; `discord_ipc.h` only under `USE_RPC`; app-id defaults to `""`, interval to 15s | OK; S6 (version macro origin unverified) |
| 45-61 | `RPC_ACTIVITY_CAP`, `static struct rpc rpc_state` | 1024-byte pending buffer; needs_update/players/slots, 64-byte name+URL, start/last-sent times, running/was_ready flags | F3, F4 |
| 62-94 | `rpc_attach_object`, `rpc_attach_array` (`USE_RPC` only) | Allocates a JSON value, attaches to parent, frees it and clears `*ok` on attach failure | OK (stale `*on_fail` comment, see Suggestions); checked NULL-parent safety via parson |
| 95-162 | `rpc_build_activity` (`USE_RPC` only) | Builds assets/state/details/party-size/timestamps/instance JSON, serializes into caller buffer, frees tree + serialized string; leaves output empty on any failure | F1, F3, F5, S2, S6 |
| 163-177 | `rpc_init` | Resets state fields; clears running/was_ready only under `USE_RPC`; does not stop IPC | F6 |
| 178-183 | `rpc_deinit` | Unconditionally `discord_ipc_stop()` under `USE_RPC`; resets no state | F6 |
| 184-200 | `rpc_setv` | Stores server name/URL (change-detected, `strncpy` to 63), marks dirty; no NULL/default handling | F2, F3, F4 |
| 201-219 | `rpc_seti` | Stores players/slots (change-detected); sets `start_time` only on slots 0→positive | F5, S1 |
| 220-244 | `rpc_update` gating | Disabled setting → stop IPC once, clear was_ready, return; empty app-id → warn once, return | OK in normal flow; F6 interaction |
| 245-269 | `rpc_update` start/process/count/ready-edge | Starts IPC once, pumps it, recounts `players[k].connected` over `PLAYERS_MAX`, forces resend on ready rising edge | F7, S3, S5 |
| 270-283 | `rpc_update` throttled send, `#endif`, EOF | If ready+dirty and ≥ interval since `last_sent`, builds and sends; clears dirty/stamps time only on success | F1, F4, S4 |

## Confirmed bugs

### [F1] Failed build/send retries every frame, not every 15 seconds — Severity: Medium; Category: logic / hot-path performance / ignored-error handling; Location: lines 158-160 vs 271-280
Evidence:
```c
/* On any allocation failure the output stays empty; the caller simply
   retries at the next update interval ... */           // 158-160
if(now - rpc_state.last_sent >= RPC_UPDATE_INTERVAL) {
        rpc_build_activity(rpc_state.pending, sizeof(rpc_state.pending));
        if(*rpc_state.pending && discord_ipc_set_activity(rpc_state.pending) == 0) {
                rpc_state.last_sent = now;
                rpc_state.needs_update = 0;
        }
}
```
Why wrong: `last_sent` and `needs_update` are only updated on success, so the `now - last_sent >= 15` gate, once passed, stays passed. Every subsequent `rpc_update()` (per frame, per `discord_ipc.h` contract) re-runs the full parson build (many allocations + serialize, lines 104-156) and re-attempts `discord_ipc_set_activity`. The comment's claim is false in both failure modes; also line 102 `out[0]='\0'` destroys the "previous payload still pending" the comment promises (harmless only because payload is rebuilt from state).
Trigger/specific case: persistent failure — e.g. an invalid-UTF-8 server name, which parson definitively rejects so the build returns empty every frame (F3), `discord_ipc_set_activity` returning -1 because its local validation rejects the payload (see F5/S2 for payloads it might reject), a full/blocked IPC queue while `ready` stays true, OOM in parson, or serialized length ≥1024 (line 150 silently leaves output empty).
In-game/runtime effect: at 60–uncapped FPS, continuous JSON allocation churn and IPC send attempts for as long as the condition lasts; possible log/pipe spam inside the IPC layer (not verified). Presence itself also never updates, with no diagnostic.
Suggested fix: stamp an attempt time regardless of outcome, e.g. set `rpc_state.last_sent = now;` before/regardless of the send result (keep `needs_update=1` on failure so it retries after the interval), or add a separate `last_attempt` used for the gate. Log the failure once.

### [F2] `rpc_setv` dereferences `x` without a NULL check — Severity: Low; Category: crash / API robustness; Location: lines 185-198
Evidence: `if(strcmp(rpc_state.server_name, x) != 0) { strncpy(rpc_state.server_name, x, ...` (188-189), same for URL (194-195). No `!x` guard, no `default:` case.
Why wrong: passing NULL (a natural "clear" sentinel — the adjacent caller code uses `window_title(NULL)` on disconnect, hud.c:6540) segfaults in `strcmp`. Cross-file check shows the only current caller guards `if(name && address)` (hud.c:6825), so this is not reachable in the current tree; it is a latent API trap, and there is currently no way to clear name/URL via this API at all.
Trigger: any future/other caller `rpc_setv(RPC_VALUE_SERVERNAME, NULL)`, e.g. on disconnect.
Effect: crash. Suggested fix: `if(!x) x = "";` at entry (also gives clearing semantics), make the parameter `const char*` in rpc.h:33, and add a `default:` that logs/ignores mismatched enum values (e.g. `RPC_VALUE_PLAYERS` passed to `rpc_setv` is silently ignored today, lines 186-199; same in `rpc_seti`).

### [F3] 63-byte truncation can split UTF-8 and never compares equal again — Severity: Low; Category: edge case / untrusted input; Location: lines 54-55, 188-196, 125
Evidence: `char server_name[64];` + `strncpy(rpc_state.server_name, x, sizeof(rpc_state.server_name) - 1);`, later emitted verbatim as JSON `"details"` (125).
Why wrong: (a) A server name longer than 63 bytes (server-list data is untrusted) is truncated mid-codepoint if byte 63 falls inside a multibyte UTF-8 sequence, producing invalid UTF-8; the same applies to a name of any length that already contains invalid UTF-8. This does not reach Discord: parson's string-init path validates UTF-8 and returns NULL on invalid input (`parson.c:1639-1641`), so `json_object_set_string` at line 125 fails, `ok` clears, the build leaves `pending` empty, and F1's per-frame retry engages for as long as that server is joined — presence never sends at all. (b) `strcmp(stored_truncated, x_full)` is never 0 for such names, so every repeat `rpc_setv` with the same long name re-marks `needs_update` (minor: current caller sets it once per join). Note termination itself is safe only by invariant: `strncpy` writes at most indices 0-62 and index 63 is never written after static zero-init — `rpc_init` only writes `*rpc_state.server_name = 0` (170-171), so this relies on no other writer ever touching byte 63.
Trigger: join a server whose name is ≥64 bytes, or has a multibyte character straddling byte 63.
Effect: presence never sends for that server, plus the F1 per-frame rebuild loop; redundant resends for merely-long names.
Suggested fix: drop/replace invalid UTF-8 sequences on store, truncate on a UTF-8 boundary with explicit `rpc_state.server_name[sizeof-1] = '\0'`, and compare against the truncated form (or store a hash/length of the full input) for change detection.

### [F4] `server_url` is dead state; payload-irrelevant changes send identical activity and reset the throttle — Severity: Low; Category: logic / wasted work; Location: lines 54, 193-198, 271-279
Evidence: `server_url` is written and compared (194-195) but read nowhere else in the file; `rpc_build_activity` never emits it. Yet a URL-only change sets `needs_update = 1`.
Why wrong: the resulting send is byte-identical to the previous activity and stamps `last_sent = now`, so a real change moments later is delayed up to the full 15s. Same class: name/players changes while `slots == 0` (waiting) dirty the state although neither field appears in the waiting payload (121-141), and player-count changes while waiting are generated internally every frame check (254-259). The join caller always sets name, then URL, then slots in one sequence (hud.c:6826-6830), so in practice these coalesce into one send; the waste/delay needs a URL-only or waiting-state change.
Trigger: URL changes alone; or connected-player count changes in the menu (e.g. stale `connected` flags clearing after disconnect).
Effect: identical presence re-sent; genuine update delayed ≤15s. No privacy leak — the URL is never transmitted.
Suggested fix: either use the URL (e.g. a join button) or stop marking dirty for it; more generally, only set `needs_update` for fields present in the current payload, or hash the built payload and skip sending if unchanged (without stamping `last_sent`).

### [F5] Party size is clamped below but not above: `players` can exceed `slots`, `slots` is unbounded — Severity: Low; Category: logic / input validation; Location: lines 131-133, 210-216
Evidence: `json_array_append_number(size, (double)max(rpc_state.players, 1))` then `(double)rpc_state.slots`, with no `min(players, slots)` and no range check in `rpc_seti`.
Why wrong: the emitted party can read e.g. `[33, 32]` or `[1, 100000]`. Reachable inputs: the caller passes server-list slots with only a `slots > 0 ? slots : 32` check (hud.c:6830), so a stale/wrong list entry, a server allowing more than the 32 fallback, spectators, or the internal count including the server sentinel slot (F7) can all produce players > slots. Negative players/slots via the API are likewise accepted (negative slots silently means "waiting", line 119/121).
Trigger: join a server whose real occupancy exceeds the advertised/fallback slot count.
Effect: Discord displays an impossible "33 of 32", or rejects the activity (validation limits unverified), which then feeds F1.
Suggested fix: clamp in `rpc_seti`/`rpc_build_activity`: `slots = clamp(x, 0, PLAYER_COUNT_MAX)` (255, player.h:33; or a sane cap) and emit `min(max(players,1), slots)`.

### [F6] Lifecycle state is not reset by `rpc_deinit`, and `rpc_init` does not stop a running client — Severity: Low; Category: state machine / resource lifecycle; Location: lines 164-183, 225-250
Evidence: `rpc_deinit` only calls `discord_ipc_stop()` (181) and leaves `running`/`was_ready`/`needs_update`/`pending` untouched; `rpc_init` sets `running = 0` (174) without stopping IPC first.
Why wrong: (a) After `rpc_deinit`, a later `rpc_update` sees `running == 1` and never restarts the client, but still calls `discord_ipc_process()`/`discord_ipc_set_activity()` on a stopped client (252, 276) — presence silently dead. A second `rpc_deinit` double-stops, and this redundant-stop case is reachable today without any restart: `rpc_deinit` stops unconditionally even when `running == 0` — RPC never enabled, no app id, or disabled mid-run (already stopped at line 227) followed by quit. Idempotence/safety of `discord_ipc_stop` when not running is not stated in discord_ipc.h:59-61. (b) `rpc_init` while running orphans the live client: `running` is cleared so the disabled-setting path (226) will no longer stop it, leaving the pipe/old activity up despite RPC being toggled off; the next enabled update re-calls `discord_ipc_start`, which the header says is a safe no-op while running (discord_ipc.h:39-40), mitigating that half. Cross-file check found exactly one `rpc_init` (main.c:1978) and one `rpc_deinit` (main.c:2329) call site, so the deinit-to-update and re-init sequences are not known to occur today (the redundant stop above is); execution order relative to `rpc_update` (main.c:3198) was not verified.
Trigger: disable RPC (or never enable it) and quit, for the redundant stop; shutdown/restart ordering changes, double deinit, or re-init (e.g. settings/profile reload) for the rest.
Effect: stuck or dead presence; possible double-close inside IPC (unverified).
Suggested fix: in `rpc_deinit`, clear `running`/`was_ready`/`needs_update` after stopping (and only stop if `running`); in `rpc_init`, `discord_ipc_stop()` first if `running`.


### [F7] Player count includes the server sentinel slot — Severity: Low; Category: logic / contract violation; Location: lines 254-259
Evidence: `for(int k = 0; k < PLAYERS_MAX; k++) if(players[k].connected) online++;` (255-258), but `player.h:30-34` defines `PLAYER_ID_SERVER 255` as a pseudo-player sentinel with "never count it as a real player", `PLAYER_COUNT_MAX` as 255 and `PLAYERS_MAX` as 256. Every hud.c connected-counter loops `PLAYER_COUNT_MAX` instead (hud.c:3270, 3395, 3797). Promoted from the second half of S5.
Why wrong: the loop bound violates the documented contract and is inconsistent with all other counters. Reachability caveat (hence Low/latent, like F2/F6): network.c guards `player_id < PLAYER_COUNT_MAX` before marking a player connected (network.c:680, 732 contexts), so the sentinel's `connected` flag may never be set today; any present/future path that sets it (demo or local-id-sentinel handling) inflates the party count by one, compounding F5.
Trigger: `players[PLAYER_ID_SERVER].connected` nonzero while presence is on.
Effect: party count one too high (e.g. "33 of 32" with F5). Suggested fix: loop `k < PLAYER_COUNT_MAX`.

## Suspected issues / needs runtime test

### [S1] Elapsed timer only resets on slots 0→positive — Severity: Low (suspected); Location: lines 212-214
`start_time` is set only `if(rpc_state.slots == 0 && x > 0)`, and only when the slots value actually changes (211); a server-name change (187-191) never resets it. Normal flow is fine: disconnect sets slots 0 (hud.c:6541) and the no-server join branch sets 0 (hud.c:6832). But a direct server switch/reconnect that goes positive→positive (especially 32→32, where `rpc_seti` early-outs entirely) keeps the previous server's elapsed time, as would positive→negative→positive via the API. Test: join server A, wait, join server B without returning to the menu (if the UI allows it) and check the Discord timer; also failed-reconnect paths. Fix if confirmed: reset `start_time` on server-name/URL change or on any join call.

### [S2] Empty `details` and `instance:true` with no party id/secrets may be rejected or misleading — Severity: Low (suspected); Location: lines 121-144
With `slots > 0` and an empty (or 1-character) server name (caller checks non-NULL, not non-empty, hud.c:6825), the activity sends `"details":""`. Discord field minimums could not be verified in-tree; if its local validation rejects empty details, F1's per-frame retry engages. Separately, `"instance":true` is hardcoded while the `party` object has no `id` and there are no join secrets, which may imply a joinable session that cannot actually be joined. Test: join via an empty/1-char-named server-list entry with RPC on; observe Discord client and whether `discord_ipc_set_activity` returns -1; check whether a Join button appears. Fix: omit `details` when empty; set `instance` false or add a party id.

### [S3] Ready-edge resend bypasses the rate limit with no floor — Severity: Low (suspected); Location: lines 261-273
Every `was_ready` 0→1 transition sets `last_sent = 0`, so a flapping IPC connection (Discord restarting, pipe errors) sends immediately on each reconnect, potentially far more often than Discord's ~15s guidance in the line 39 comment. This is intentional re-announce logic, but there is no minimum spacing. Test: toggle Discord/pipe repeatedly and count SET_ACTIVITY frames; check for rate-limit drops. Fix: reset `last_sent` to `now - RPC_UPDATE_INTERVAL` only if the last send is older than some floor, or track reconnect sends separately.

### [S4] Wall-clock `time()` drives the throttle — Severity: Low (suspected); Location: lines 213, 272-273
If the system clock steps backwards (NTP/manual change), `now - last_sent` goes negative and presence updates stall until wall time catches up; a forward step makes `start_time` appear far in the past/future to Discord. `time()` returning `(time_t)-1` on join is handled (135: `> 0` check omits timestamps), and `last_sent = 0` initial state correctly allows the first send; but `time()` returning -1 in `rpc_update` (272) makes `now - last_sent` negative, so no send is attempted while it persists (same silent-stall class). Test: set clock back 10 minutes while in-game and change player count. Fix: monotonic clock for `last_sent`, keep wall clock only for `start_time`.

### [S5] Presence says "Playing" before connection succeeds — Severity: Low (suspected); Location: lines 119, 254-259; caller hud.c:6826-6837
The join caller sets name/URL/slots (starting the elapsed timer) before the room-parse/connect calls visible at hud.c:6835-6837, so during connecting — and permanently if the connect fails without a slots-0 reset on that path (not verified beyond the 8-line context) — Discord shows "Playing" with a running timer and party `max(players,1)` ≥ 1. (The sentinel-slot half of the original S5 is promoted to F7.) Test: join an unreachable/full server and watch presence. Fix: set slots only on successful connect (or reset on failure).

### [S6] Activity size cap relies on an unverified version-string length; hardcoded asset keys — Severity: Low (suspected); Location: lines 46-48, 112-115, 146-153
Arithmetic check: fixed skeleton ≈203 bytes + worst-case escaped 63-byte name (63×6=378) ≈581 bytes, leaving ~443 bytes of the 1024 cap for `KYROSPADES_VERSION` (escaped) — comfortable unless the build defines an unusually long version string; its definition was not found under `src/` by grep (presumably build-system supplied), so length could not be verified. Overflow is silent (empty output → F1). Asset keys `"pic03"`/`"logo"` must exist in the Discord application identified by `DISCORD_APP_ID`; with a different app id they silently show no/wrong art. Test: build with the release version string and a long control-character server name, confirm payload <1024; visually check presence art for the shipped app id.

## Gameplay / physics / feel risks

N/A for gameplay/physics: this file has no simulation, input, or rendering. The only player-visible risks are presence accuracy/staleness, cross-referenced above: identical-resend throttle delay (F4), impossible party counts (F5/F7), stale elapsed timer (S1), premature/stuck "Playing" (S5), and the per-frame retry cost potentially stealing frame time on the main loop when sends persistently fail (F1).

## Suggestions (not bugs)

1. **Const-correctness/portability:** make `rpc_setv` take `const char*` (rpc.c:185, rpc.h:33) and write definitions as `rpc_init(void)` etc. to match rpc.h:31-35 (`()` is obsolescent pre-C23, `-Wstrict-prototypes` noise). Benefit: clearer contract; risk: trivial.
2. **Fix stale comments:** lines 63-66 mention a `*on_fail` parameter that does not exist; lines 58-60 call `pending` "awaiting send" although it is built just-in-time and cleared on failure. Benefit: prevents future maintainers trusting F1-style assumptions; risk: none.
3. **Log once on build/send failure** (mirroring the no-app-id warning, 237-242), including serialized length when it exceeds the cap. Benefit: F1/S2/S6 become diagnosable from user logs; risk: minimal.
4. **Skip the player recount when not ready** (254-259): the `PLAYERS_MAX` scan runs every frame even while disconnected from Discord or inside the throttle window. Trivial cost today, but moving it after the `ready` check (keeping a dirty check when ready) removes per-frame work in menu. Risk: must ensure a count change during disconnection is still picked up — the ready-edge forced resend (262-268) already covers it.
5. **Trim non-RPC build cost:** parson.h/player.h/config.h are included unconditionally (26-28) and the 1024-byte `pending` plus name/URL state exist even without `USE_RPC`, while `rpc_update` compiles to nothing. Benefit: marginally faster builds/cleaner dependency graph; risk: include-order surprises, low value — optional.
6. **Validate `RPC_UPDATE_INTERVAL`/`DISCORD_APP_ID` shapes:** a command-line `RPC_UPDATE_INTERVAL` of 0/negative silently disables throttling (273), and a non-string `DISCORD_APP_ID` fails cryptically at line 234. A `#if RPC_UPDATE_INTERVAL < 1 #error` (allowing an explicit test override) documents intent. Benefit: build-time clarity; risk: may break existing test builds that define 0 deliberately — the line 41 comment says tests override it, so check first.

## Cross-file checks

- `rpc.h:24-35` — enum has exactly SERVERNAME/PLAYERS/SLOTS/SERVERURL; prototypes use `(void)` and non-const `char*`. Why: judge F2, switch coverage.
- `hud.c:6539-6546, 6824-6837` (grep context) — disconnect sets slots 0 and `window_title(NULL)`; join guards `name && address`, sets name/URL/slots (`slots > 0 ? slots : 32`) before room connect. Why: reachability of F2/F5/S1/S5.
- `main.c:1978, 2329, 3198` — single init, deinit, and update call sites. Why: F6 reachability (order not verified).
- `discord_ipc.h:30-61` — process meant per-frame with internal reconnect; `start` safe to re-call while running, empty/NULL id disables; `set_activity` returns 0 queued / -1 error and validates locally; stop idempotence not stated. Why: F1/F6/S3, and to clear the "start failure ignored" concern (running=1 at line 248 is fine given internal retry).
- `parson.c:1409-1415, 2064-2074, 2107-2114; parson.h:174-176` — `json_object_set_value` rejects NULL object/value without taking ownership; `set_string` frees its value on failure. Why: confirms attach-helper ownership (74-78, 88-92) has no leak/double-free and a NULL `assets` (110-115, unchecked unlike `party`/`ts`) fails safe rather than crashing; `parson.c:1639-1641` string-init validates UTF-8 and returns NULL on invalid input (corrected F3).
- `common.h:128` — `max` is a plain ternary macro; arguments at line 131 are side-effect-free, so double evaluation is harmless. `player.h:30-34` — `PLAYER_ID_SERVER 255` sentinel ('never count it as a real player'), `PLAYER_COUNT_MAX 255`, `PLAYERS_MAX 256`; hud.c counters loop `PLAYER_COUNT_MAX` (3270, 3395, 3797) and network.c guards `player_id < PLAYER_COUNT_MAX` before marking connected (680, 732) — basis for F7. `config.h:194`, `config.c:503/753`, `main.c:2599` — `settings.discord_rpc` is an int setting, defaulted on. Why: F5/S5 and toggle semantics.
- Arithmetic (batched in the same call): skeleton ≈203 B + 378 B worst-case escaped name ≈581 B vs 1024 cap (S6). `KYROSPADES_VERSION` definition was not found under `src/`.

## Coverage statement

Read all 283 lines of `src/rpc.c` (10,508 bytes) in one numbered pass; block table tiles lines 1-283 contiguously with no gaps. One batched cross-file grep call consulted only the snippets listed above; no other file was read in full. Not verified: Discord's server-side field validation/rate-limit behavior, `discord_ipc.c` internals (queueing, stop idempotence, ready flapping), whether any path sets the sentinel's `connected` flag (F7), hud.c join-failure cleanup beyond the grep context, main.c execution order, the `KYROSPADES_VERSION` definition/length, and any runtime behavior — S1-S6 need the stated tests. Checked-and-OK, for the record: JSON tree/serialized-string freeing on all paths (146-156), attach-failure freeing (74-78, 88-92), `ok`-chain short-circuiting, first-send and ready-edge resend logic, disabled-toggle stop, warn-once for missing app id, and NUL-termination invariant for name/URL (fragile, see F3).

## Verification pass 1
- Source lines re-read: 283; findings checked: 12 (F1-F6, S1-S6; coverage table verified tiling 1-283 contiguously, no range fixes needed).
- Corrections: (1) F3 mechanism corrected/strengthened — parson rejects invalid UTF-8 itself (parson.c:1639-1641), so truncation-split or pre-existing invalid UTF-8 in a server name makes the build return empty and feeds F1 definitively, not unverified Discord-side rejection; F1 trigger, F3 effect/fix updated. (2) S5 sentinel-slot half promoted to new confirmed F7 (player.h:30-34 contract + hud.c PLAYER_COUNT_MAX counters); S5 retitled to premature-"Playing" only. (3) F5 clamp cap corrected PLAYERS_MAX to PLAYER_COUNT_MAX (255) and pseudo-player reference updated to F7. (4) F6 narrowed/strengthened — redundant unconditional discord_ipc_stop on shutdown (never-enabled / no-app-id / disabled-then-quit) is reachable today, only deinit-to-update and re-init sequences are not. (5) Header verdict, coverage row 245-269, cross-file player.h/parson entries, gameplay cross-ref and coverage-statement unverified list updated to match (sentinel value and parson UTF-8 handling now verified). (6) Minor: S2 test extended to 1-char details; S4 notes time()==-1 in rpc_update silently stalls sends.
- False positives removed/downgraded: none — F1-F6 and S1-S6 all stand; F1 Medium retained (persistent-failure trigger now concrete via F3), other severities sane, no duplicates or style-as-bug found.
- Missed findings added: none as new IDs beyond promoted F7; missed aspects folded into F3 (pre-existing invalid UTF-8) and F6 (redundant stop) above. Independent re-scan of JSON ownership/ok-chain, setters, throttle/ready-edge/toggle gating, and lifecycle found no other real bug.
- Coverage fixes: none to ranges (already contiguous 1-283); verdict cell for 245-269 now lists F7.
- Remaining unverified: Discord server-side validation/rate limits (S2/S3/S5/S6), discord_ipc.c internals incl. stop idempotence and set_activity validation beyond ready check, whether any path sets sentinel connected flag, hud join-failure cleanup, KYROSPADES_VERSION length, runtime behavior.
