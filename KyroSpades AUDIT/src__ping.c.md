# Audit: src/ping.c
- Lines/bytes: 318 lines, 9239 bytes. Role: server-browser ping subsystem. Main thread queues `HELLO` UDP probes (`ping_check`) and installs a result callback (`ping_start`); a worker thread (`ping_update`) tracks outstanding probes in a hash table, retries on timeout, matches `HI` replies, and parses LAN-discovery JSON broadcasts into `serverlist_entry` records delivered via the callback. Overall risk verdict: **Medium-High** — no obvious memory-corruption in the common path (string copies are bounded, JSON counts clamped), but a channel-clear race can silently wedge the worker, LAN discovery appears never to be bound so it cannot work, `ping_stop` does not actually stop deliveries/retries, and untrusted LAN/UDP input is accepted with almost no validation, dedup, or rate limiting.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-20 | License header | GPL notice | OK |
| 21-37 | Includes | ENet, pthread, math, project headers | OK; portability S6 |
| 38-57 | Globals | Queue, sockets, valid/initialized flags, socket mutex, atomic callback address | F11, S4, Sug.6 |
| 58-65 | `ping_result_get/set` | Atomic load/store of callback fn-ptr via `uintptr_t` | S4, Sug.6 |
| 66-119 | `ping_init` | Creates queue, probe socket, LAN socket, worker thread; unwinds on failure | F2, F10 |
| 120-145 | `ping_deinit` | Clears queue, posts port-0 sentinel, joins worker, destroys sockets/queue, clears callback | F11; sentinel path itself sound |
| 146-165 | `pings_retry` | Hash iterate-remove callback: 2s timeout, resend `HELLO` up to 3 retries, then remove | F3, F7, F9 |
| 166-167 | `IP_KEY` macro | Packs host<<16 \| port into `uint64_t` key | OK here; Sug.6 (trailing `;`) |
| 168-180 | `ping_json_count` | JSON number → clamped non-negative int, rejects NaN/Inf | OK (NULL root safe, verified) |
| 181-189 | `ping_update` setup | Records `ping_start`, creates hash table | F4, F10 |
| 190-203 | Worker queue drain | Snapshots `channel_size`, blocking-awaits that many entries, inserts into table, port 0 = shutdown | F1, F5, F8, F13 |
| 204-241 | Probe-socket receive loop | Drains UDP replies, matches `HI` by source key, invokes callback, erases; non-`HI` bumps trycount | F7, F8, F12 |
| 242-243 | Retry sweep | `ht_iterate_remove(&pings, NULL, pings_retry)` every loop | F3, F14 |
| 244-281 | LAN receive + JSON parse | One datagram/loop, builds `serverlist_entry`, invokes callback | F2, F4, F6, F12 |
| 282-285 | Loop pacing | `usleep(1000)`, repeat | Sug.5 |
| 286-307 | `ping_check` | Builds entry, copies identifier, resolves host, queues entry, sends `HELLO` under lock | F5, F8, F9, S2 |
| 308-313 | `ping_start` | `ping_stop()` then installs callback | F1, F3, F11 |
| 314-318 | `ping_stop` | Only `channel_clear(&ping_queue)` if initialized | F1, F3, F11 |

## Confirmed bugs
### [F1] `channel_clear` vs counted blocking drain can wedge the worker — Severity: High; Category: concurrency / stuck state machine; Location: 190-202, 308-318
Evidence: `size_t drain = channel_size(&ping_queue); for(size_t k = 0; k < drain; k++) { channel_await(&ping_queue, &entry); ... }` vs `ping_stop(){ ... channel_clear(&ping_queue); }` (and `ping_start` calls `ping_stop`).
Why wrong: `channel.h:50-51` documents `channel_try_await` as "without waiting", implying `channel_await` blocks. If the main thread clears the queue after the worker snapshots `drain=N` but before it has awaited N items, the worker blocks awaiting items that no longer exist. It then consumes future `ping_check` entries against the stale count and blocks again if fewer than the remainder arrive; while blocked it does no receiving, retrying, or LAN processing. `ping_deinit` happens to rescue it (the stop sentinel is consumed as an awaited item and returns), but normal stop/start does not.
Trigger: server-list refresh queues many probes; user leaves/refreshes (`hud.c:6524,6538` `ping_stop`, `hud.c:7448` `ping_start`) while worker is mid-drain (window widened by per-item `ht_insert`).
Effect: pings silently dead/inflated for the session until enough new probes are queued to satisfy the stale count; replies sit in the socket buffer, retries never fire.
Suggested fix: drain with `channel_try_await` in a loop (ignore the size snapshot), or never clear a queue another thread is counted-draining — use a generation counter in entries and drop stale generations in the worker.

### [F2] LAN socket is never bound and never sent on — discovery cannot receive anything — Severity: Medium; Category: feature silently not working; Location: 89-100, 244-249
Evidence: LAN socket gets `ENET_SOCKOPT_NONBLOCK` and `ENET_SOCKOPT_BROADCAST`, but there is no `enet_socket_bind` and no send on `lan` anywhere in the file; it is `static`, so no other file can bind it.
Why wrong: an unbound UDP socket that never sends has no local port, so the OS delivers no broadcast/unicast datagrams to it. The whole 244-280 block is unreachable in practice (the probe socket works only because sending first assigns an ephemeral port).
Trigger: any LAN server broadcasting discovery JSON.
Effect: LAN servers never appear in the browser; dead code path masks F4/F6 until fixed.
Suggested fix: bind `lan` to the discovery protocol's port (with reuse options as the protocol requires) in `ping_init`, treat bind failure like current create failure, and add an end-to-end LAN test. Fix F4/F6 in the same change, since binding exposes them.

### [F3] `ping_stop` does not stop retries, replies, LAN delivery, or the callback — Severity: Medium; Category: logic / UI state; Location: 242, 274-275, 308-318
Evidence: `ping_stop` only does `channel_clear(&ping_queue)`; it neither clears `ping_result` nor the worker's `pings` table. `ping_start` = `ping_stop(); ping_result_set(result);`.
Why wrong: entries already drained into the hash keep being retried (up to ~8s of `HELLO` resends), `HI` replies still invoke the callback after stop, LAN datagrams invoke it indefinitely, and after a restart stale entries deliver into the *new* session/callback. The HUD callback appends non-NULL entries unconditionally (`hud.c:6694-6703`), so a post-stop LAN packet adds a server to a list the user may have left/refreshed.
Trigger: stop/refresh with probes outstanding, or any LAN broadcast after leaving the browser.
Effect: ghost/stale server entries, unexpected network traffic after "stop", results attributed to the wrong refresh.
Suggested fix: `ping_stop` should clear the callback (atomic store NULL) and signal the worker to drop its table (e.g. a generation bump checked in the drain/retry/receive paths); `ping_start` should start a fresh generation.

### [F4] LAN "ping" is measured from worker-thread start and grows forever — Severity: Medium; Category: logic / UI; Location: 182, 259, 275
Evidence: `float ping_start = window_time();` once at thread start; per LAN packet `e.ping = ceil((window_time() - ping_start) * 1000.0F);` and `result(&e, window_time() - ping_start, NULL);`. `ping_start` is never reset (not in `ping_start()`, which cannot reach the worker-local variable).
Why wrong: this is process uptime, not a round-trip or discovery latency. After 1h a LAN server shows ~3,600,000 ms and sorts last by ping; it worsens monotonically. `e.ping` is `int` (`hud.h:63`, verified), so the double→int conversion is UB once uptime exceeds ~24.8 days (2^31 ms). `float` storage also loses sub-ms resolution after hours.
Trigger: any LAN entry (once F2 is fixed), worse with uptime.
Effect: wrong displayed ping and broken ping-sort for LAN servers.
Suggested fix: timestamp the discovery broadcast/`ping_start` (shared atomic double) and measure from that, clamp to a sane range (e.g. 0..9999) before integer conversion; or set LAN ping to a fixed small/unknown value if no request/response exists.

### [F5] Unvalidated `port` truncates; port 0 / 65536 collides with the shutdown sentinel and kills the worker — Severity: Low; Category: input validation / truncation; Location: 195-198, 290-294
Evidence: `.addr.port = port` (`ENetAddress.port` is 16-bit) with no range check in `ping_check(char* addr, int port, ...)`; worker: `if(entry.addr.port == 0) { ht_destroy(&pings); return NULL; }`.
Why wrong: `port==0` or `65536` (or any multiple of 65536) becomes the shutdown sentinel: worker exits permanently while `ping_initialized` stays 1, so later `ping_check` calls queue and send but are never processed. Negative/over-range ports wrap to a different server's port (e.g. -1 → 65535).
Trigger: NOT reachable via the sole in-tree caller — `network_identifier_split` (`network.c:2497-2501`, verified) rejects port 0 or >65535 and defaults to 32887 before `hud.c:7468` calls `ping_check`. Reachable only via a future/other caller passing an unvalidated port, hence Low (defense-in-depth), not Medium.
Effect: one malformed/hostile list entry silently disables all pinging for the session (and probes the wrong port).
Suggested fix: in `ping_check`, `if(port < 1 || port > 65535) return;` (defense in depth regardless of caller), and use a dedicated sentinel flag/entry type instead of overloading port 0.

### [F6] LAN JSON accepted with no validation, dedup, or rate limit — list spam / unbounded growth — Severity: Medium; Category: untrusted input / DoS; Location: 250-275
Evidence: any parseable JSON is turned into an entry; missing/wrong-typed fields become `""`/`0` (262-272), so even `{}` yields a nameless entry `aos://host:port`. No check that root is an object with a name, no dedup by identifier, no per-source rate limit. The HUD callback appends and re-sorts on every call (`hud.c:6694-6708`: realloc + memcpy + `qsort` under `serverlist_lock`).
Why wrong: a buggy server rebroadcasting periodically, or any LAN host flooding UDP JSON, appends unbounded duplicate entries; each costs a realloc + O(n log n) sort on the worker while holding the UI's server-list lock. The one-packet-per-1ms loop caps intake at ~1000/s, which is still ~60k entries/minute. Source address is taken at face value, so spoofed identifiers point join clicks at arbitrary IPs. `current > max` is also not sanitized (display like 100000/0).
Trigger: repeated/hostile LAN broadcasts (once F2 is fixed; currently latent).
Effect: memory growth, UI lock contention/jank, browser filled with duplicates/garbage.
Suggested fix: require object root + non-empty `name`; dedup/replace by `identifier` in the callback or worker; rate-limit per source; cap total LAN entries; clamp `current <= max` when `max > 0`.

### [F7] Probe-socket receive loop is unbounded and junk replies burn retries — Severity: Medium; Category: untrusted input / DoS; Location: 212-240, 233-235
Evidence: `while(1) { recv...; if(recvLength > 0) { ... } else break; }` with no per-iteration cap; non-`HI` reply from a known source does `entry->trycount++` with no cap and no `time_start` reset.
Why wrong: a sustained UDP flood to the probe socket keeps the worker in this loop forever — retries, LAN, and queue drain starve, one core spins (mutex is released per packet, so the main thread can still send). A listed (untrusted) server knows the client's ephemeral port from the `HELLO` and can flood it; spoofed junk from a server's address increments `trycount` so 3 junk packets make `pings_retry` abandon the probe at first timeout without real retries. Conversely any spoofed `HI...` (only first 2 bytes checked, no nonce in `HELLO`) is accepted as a genuine low ping and erases the entry — inherent to the protocol, noted for completeness.
Trigger: hostile/buggy listed server or LAN flooder who learns the ephemeral port.
Effect: worker CPU burn, all other pings/LAN stall, premature probe abandonment or faked ping.
Suggested fix: cap receives per loop iteration (e.g. 64) then proceed to retry/LAN/sleep; don't count malformed replies toward `trycount` (or rate-limit them); consider a random token in `HELLO` echoed by `HI` if the protocol can change.

### [F8] Reply can be consumed before its entry is drained, discarding a valid `HI` — Severity: Low; Category: race / latency; Location: 190-202, 212-236, 301-305
Evidence: main thread queues then immediately sends (`channel_put` then `enet_socket_send`); worker only inserts queued entries at the top of its loop, but receives in a separate inner loop.
Why wrong: during mass pinging (refresh loops `ping_check` per server), a fast (LAN) reply can arrive while the worker is in the receive loop before it has drained that entry; lookup fails and the packet is dropped. The probe then waits for the 2s retry; because `pings_retry` resets `time_start` on resend (line 157), the reported ping value is not inflated — the result is delayed by ~2s (entry appears unresponsive meanwhile) or eventually times out.
Trigger: refresh with many servers, fast responders.
Effect: systematically delayed (~2s) or missing results for the fastest servers — the ones users most want ranked promptly.
Suggested fix: have the worker send `HELLO` itself when it dequeues/inserts the entry (also removes main-thread socket-lock contention), or stash unmatched `HI` sources briefly and match on insert.

### [F9] Resolution/send/insert errors ignored; failed resolution probes 0.0.0.0 — Severity: Low; Category: ignored errors; Location: 155, 201, 296-305
Evidence: `enet_address_set_host(&entry.addr, addr);` return ignored; both `enet_socket_send` returns ignored; `ht_insert` return ignored.
Why wrong: `entry` is zero-initialized apart from designated fields, so failed resolution leaves `addr.host == 0` and the client queues/retries `HELLO` to 0.0.0.0:port for ~8s. A failed send still resets `time_start` and increments `trycount` in `pings_retry`, consuming retries for packets never sent. A failed `ht_insert` (OOM) loses the entry while the `HELLO` was already sent, so the reply is unmatchable and no retry occurs.
Trigger: unresolvable/invalid address from list, transient send failure, OOM.
Effect: silent dead entries, wasted retries, misleading "server not responding".
Suggested fix: check `enet_address_set_host(...) != 0` and bail before queueing; log/count send failures without consuming a retry (or consume deliberately); check `ht_insert` result.

### [F10] Worker hash-table setup failure is invisible; subsystem reports initialized but is dead — Severity: Low; Category: error propagation; Location: 102-117, 184-188
Evidence: `ping_init` sets `ping_initialized = 1` after `pthread_create`; worker on `ht_setup` failure logs and `return NULL` without clearing any flag.
Why wrong: `ping_check` keeps queueing (queue grows; `chunk.c:1636` notes `channel_put` can grow its allocation) and sending, no results ever arrive, and nothing retries or disables cleanly. Only OOM-triggered, hence Low. `ping_deinit` still works (join on exited thread).
Suggested fix: create the hash table in `ping_init` before spawning, or have the worker set an atomic "dead" flag checked by `ping_check`/`ping_start`.

### [F11] Callback lifecycle gaps when uninitialized — Severity: Low; Category: state machine; Location: 308-318, 120-123
Evidence: `ping_start` installs the callback even if `ping_initialized == 0` (`ping_stop` early-returns, `ping_result_set(result)` still runs); `ping_stop`/`ping_deinit` early-return without clearing a previously installed callback; successful `ping_init` does not clear a stale callback.
Why wrong: a callback installed before a failed/late init can start receiving deliveries the moment the worker runs, without a fresh `ping_start`; combined with F3 the callback's effective lifetime is "until deinit after successful init", which callers are unlikely to expect.
Trigger: `ping_start` before `ping_init`, or init failure then retry.
Effect: unexpected deliveries into possibly stale UI state.
Suggested fix: clear callback in `ping_init` and in `ping_stop` unconditionally; only install in `ping_start` when initialized (or document queueing semantics).

### [F12] Datagram edge cases: 512-byte LAN packet dropped, empty packet ends drain, recv errors silent — Severity: Low; Category: edge cases; Location: 221, 237-239, 250
Evidence: LAN requires `length < (int)sizeof(tmp)`; probe loop treats `recvLength == 0` and `< 0` identically as would-block `break`.
Why wrong: a valid exactly-512-byte JSON datagram is dropped (the guard is needed to detect truncation of >512, but sacrifices the exact-fit case); an empty UDP datagram breaks the drain loop delaying queued replies by a loop iteration; a persistent socket error loops at 1kHz forever with no log/backoff.
Effect: rare missing LAN server; minor latency; silent permanent failure mode.
Suggested fix: enlarge `tmp` (e.g. 2048) and accept `length <= sizeof(tmp)-1` with truncation detection via a larger buffer; `continue` on 0-length; log first/recurring recv error with rate limiting.

### [F13] Duplicate `ping_check` overwrites pending entry, resetting timer/trycount (promoted from S3) — Severity: Low; Category: logic / timing; Location: 200-201, 286-305
Evidence: `ht_insert(&pings, &ID, &entry)` return ignored; verified `hashtable.c:143-145` duplicate insert `memcpy`s the new value over the old and returns `HT_UPDATED`.
Why wrong: re-checking a pending host:port (duplicate list entries, or refresh while pending — `ping_stop` does not clear the table, F3) resets `time_start`/`trycount`/`aos`. A reply to the earlier `HELLO` is then timed from the later entry, understating ping; repeated refreshes inside the 2s timeout keep resetting `trycount`, postponing expiry indefinitely while refresh continues.
Trigger: refresh/duplicate entries for a slow or dead server.
Effect: understated ping for that server; dead entries linger across refreshes.
Suggested fix: check for `HT_UPDATED` and preserve the original `time_start`/`trycount` (or dedup in `ping_check`/the caller) unless explicitly treating it as a fresh probe.

### [F14] Retry sweep is O(outstanding) every ~1ms with a clock call per entry — Severity: Low; Category: performance / jank; Location: 149, 242, 282
Evidence: every loop iteration runs `ht_iterate_remove(&pings, NULL, pings_retry)`, `pings_retry` calls `window_time()` per entry (line 149), and the loop paces with `usleep(1000)`, despite a 2s timeout granularity.
Why wrong: with e.g. 1000 outstanding probes this is ~1000 hash-iterations plus ~1000 clock calls per millisecond (~1M/s) on the worker, competing with receive/callback work, for a check that only needs ~4-10Hz.
Trigger: server-browser refresh against a large list.
Effect: worker CPU burn/jank during browsing; amplifies F7 starvation.
Suggested fix: run the sweep at most every 100-250ms, and/or pass a single cached `now` via the iterate `user` pointer (currently `NULL`) instead of calling `window_time()` per entry.

## Suspected issues / needs runtime test
### [S2] `ping_check` blocking DNS on the calling thread (NULL args unreachable via caller) — Severity: Medium (suspected); Location: 286-305
NULL arguments would crash (`strncpy(entry.aos, aos, ...)`, `enet_address_set_host`), but that is not reachable via the sole caller (`hud.c:7468` passes stack `ip[32]` and `serverlist[k].identifier`). The live concern is blocking resolution: `network_identifier_split` (`network.c:2512-2514`) copies any dotted substring verbatim, so an identifier like `aos://evil.example.com:32887` reaches `enet_address_set_host` as a hostname and resolution can block the calling thread (and `time_start` was already stamped at line 293, inflating ping/timeout). Test: time `ping_check` with an unresolvable dotted hostname.

### [S4] Thread-safety contracts assumed but not verified — Severity: Low (suspected); Location: 40-56, 149-159, 231, 275
`ping_initialized`/`sock_valid`/`lan_valid` are plain `int`s: safe only if init/deinit/check/start/stop are all main-thread (call sites seen: `main.c:1972,2330`, `hud.c` — consistent with that, not proven). Worker calls `window_time()` and `log_warn` and the result callback; their thread-safety was not verified (HUD callback locks `serverlist_lock`, `hud.c:6681`). Callback receives pointers to hash-entry/stack storage (`entry->aos`, `&e`) valid only during the call — undocumented in `ping.h`; a callback retaining them would UAF. Test: TSan run of browser refresh + shutdown; document copy-during-callback contract.

### [S5] Float time precision (identifier truncation disproved) — Severity: Low (suspected); Location: 259-260, 293; `ping.h:29`
Identifier truncation is disproved: `e.identifier` is `char[32]` (`hud.h:64`, verified) and worst case is 22 chars + NUL, so `snprintf(..., sizeof-1, ...)` only wastes a byte. Remaining issue is time precision: `window_time()` itself returns `float` (`window.h:172`) and `time_start`/`ping_start` are `float`; after ~1 day uptime float resolution is ~8ms, so small pings quantize (to 0 for fast replies). Test: simulate long uptime.

### [S6] No rate limiting on outbound probes; portability assumptions — Severity: Low (suspected); Location: 21-26, 59-63, 282, 286-306
Each refresh sends `HELLO` (×4 with retries) to every listed address with no dedup/rate limit in this file; a hostile list can aim many clients at a victim UDP port, and identifier strings flow into `log_warn` (newline/control-char log injection, line 159). Whether HUD rate-limits refresh was not verified. Portability: `unistd.h`/`usleep` (deprecated), pthreads, GNU `__atomic_*` on a fn-ptr cast through `uintptr_t`, and K&R `ping_init()`/`ping_stop()` unspecified-arg declarations. Test: check HUD refresh throttling; build with `-std=c11 -pedantic` on target platforms.

## Gameplay / physics / feel risks
No gameplay/physics code. Feel risks are server-browser correctness/latency: F8 (fast servers' results delayed ~2s), F4 (LAN ping/sort meaningless), F1/F5 (browser silently stops updating), F3/F6 (ghost/duplicate entries), F7 (worker spin can contend with the frame thread via `serverlist_lock` in the callback). The 1ms polling loop (line 282) also wakes ~1000×/s even in-game when no browsing is happening (see Sug.5).

## Suggestions (not bugs)
1. Move `HELLO` sending into the worker on dequeue (fixes F8, removes main-thread socket lock + DNS from UI path if resolution also moves there). Effort: small-medium; risk: retry timing semantics change, retest.
2. Generation counter for stop/start instead of `channel_clear` (fixes F1/F3 cleanly). Effort: small.
3. Dedup LAN entries by identifier and cap LAN list size at insertion (mitigates F6 even before protocol fixes). Effort: small, in HUD callback or worker.
4. Cap probe receives per iteration and add first-error logging for recv/send (F7/F12). Effort: trivial.
5. Replace `usleep(1000)` polling with `enet_socket_wait`/poll on both sockets + a wakeup pipe, or at least sleep longer when table empty and browser inactive. Benefit: idle CPU/battery. Effort: medium.
6. Hygiene: `void` parameter lists, initialize `sock`/`lan` to `ENET_SOCKET_NULL`, drop trailing `;` in `IP_KEY` and parenthesize args, `_Atomic` callback or mutex instead of `uintptr_t` cast, `memset` the LAN entry, `snprintf` full size. Effort: trivial each.
7. Store times as `double` (`ping.h:29`, line 182) and clamp reported ping to ≥0 — but this only helps if `window_time()` (currently `float`, `window.h:172`) also returns `double` from its clock source. Effort: small; touches struct layout and the time API.

## Cross-file checks
- `ping.h:26-38` — `ping_entry { ENetAddress addr; char aos[64]; float time_start; int trycount; }` and API declarations; judged F5/S5, sentinel, copy bounds.
- `channel.h:40-53` — `channel_try_await` "without waiting" vs blocking `channel_await`; basis for F1. Verified `channel.c:192-223`: `channel_await` blocks in `pthread_cond_wait` while count==0 and `channel_clear` signals but waiters re-check, confirming F1; `hashtable.c:143-145` duplicate insert overwrites (F13).
- `hashtable.h:19-26,60-82` — `HT_SUCCESS/INSERTED/UPDATED`, insert/lookup/erase signatures (F9/F10/S3).
- `hud.c:6680-6709` — `hud_serverlist_pingupdate`: locks, appends non-NULL entry via realloc+memcpy, qsorts; basis for F3/F6 impact. `hud.c:6524,6538` `ping_stop`, `7448` `ping_start`, `7468` `ping_check(ip, port, identifier)` call sites (parser not verified, F5/S2/S6).
- `hud.h:58-67` — `serverlist_entry {int current,max; char name[32]; char map[21]; char gamemode[8]; int ping; char identifier[32]; char country[4]; int pinned;}`; all fields assigned at 258-273, disproving S1/S5 truncation.
- `parson.c:1391-1394,1541-1568` — NULL object/value getters return NULL/0, so non-object LAN JSON feeds F6 rather than crashing (S1 removed).
- `network.c:2489-2528` — `network_identifier_split` validates port 1-65535/default 32887 (F5 downgraded) but copies dotted hostnames verbatim (S2).
- `main.c:1972` `ping_init`, `main.c:2330` `ping_deinit` with join-before-HUD-free comment (S4).
- `hud.c:6712` pinned identifiers `[128][32]`, `hud.c:8067` same `aos://%u:%u` host-integer format — confirms LAN identifier encoding matches convention (not a byte-order bug); `chunk.c:1636` comment that `channel_put` can grow allocation (F10).
- Arithmetic checked: `IP_KEY` max `0xffffffffffff` (injective for 32-bit host + 16-bit port); worst identifier `aos://4294967295:65535` = 22 chars.

## Coverage statement
Read all 318 lines (1-318) of `src/ping.c` in full. Cross-file material was limited to the snippets listed above. Verified on re-check: `serverlist_entry` layout (only struct padding uninitialized in the LAN entry), `channel.c` blocking/clear semantics (F1), `hashtable.c` duplicate-overwrite (F13), parson NULL-root tolerance, and identifier parsing (F5/S2). NOT verified: HUD refresh throttling (S6), `window_time`/`log_*` thread-safety (S4), ENet's exact failure semantics for `enet_address_set_host`, and the intended LAN discovery port/protocol (F2). No runtime tests were run.

## Verification pass 1
- Source lines re-read: 318; findings checked: 18 (F1-F12, S1-S6); corrections: 10 — (1) coverage table ranges made contiguous 1-318 (blank-line gaps closed, F13/F14 IDs added, S1 refs dropped); (2) F4 `e.ping` int confirmed via hud.h:63; (3) F5 downgraded Medium->Low, sole caller validates port; (4) F8 effect corrected to ~2s delay, not inflated ping (retry resets time_start); (5) S1 removed as disproved; (6) S2 narrowed (NULL unreachable, dotted-hostname DNS remains); (7) S3 promoted to F13 (overwrite verified); (8) S5 identifier-truncation disproved, window_time is float; (9) Suggestion 7 corrected (double storage needs double window_time); (10) cross-file/coverage statements updated with verified channel.c/hashtable.c/parson.c/hud.h/network.c facts.
- False positives removed/downgraded: S1 removed (parson NULL-safe; all serverlist_entry fields assigned, country[4]/identifier[32] fit); S2 NULL-arg part and S5 truncation part disproved; F5 downgraded (see above).
- Missed findings added: F14 (O(outstanding) retry sweep every ~1ms with per-entry window_time()).
- Coverage fixes: ranges now tile 1-318 contiguously.
- Remaining unverified: HUD refresh throttling (S6), window_time/log thread-safety and callback copy contract (S4), ENet set_host failure semantics (F9), intended LAN discovery port (F2); no runtime tests.
