# Audit: src/discord_ipc.c
- Lines/bytes: 709 lines, 29735 bytes. Role: optional (`USE_RPC`) Discord Rich Presence transport: discovers `discord-ipc-N` (Windows named pipe / POSIX Unix socket), performs the handshake, queues length-prefixed JSON frames, pumps non-blocking/overlapped I/O once per frame, answers PING, and wraps `SET_ACTIVITY` JSON via parson. Overall risk: **Medium-High** — the parser/queue basics are careful, but queue eviction can free an in-flight/partially-sent frame, Windows teardown does not wait for cancelled overlapped I/O, and a stalled/flooding peer can respectively wedge presence forever or livelock the frame pump. No gameplay/physics code; all impact is presence correctness, frame hitches/freezes, and local IPC safety. Findings: 11 confirmed (F1-F11), 6 suspected (S1-S6).

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-25 | License, libc includes | GPL header; stdint/stdlib/string/stdio/time | OK |
| 26-44 | `USE_RPC` gate, platform includes, project includes | Windows vs POSIX headers; `log.h`, `parson.h`, `discord_ipc.h`; whole file compiled out without `USE_RPC` | S5 |
| 45-69 | Opcodes and limits | Handshake/frame/close/ping/pong; 256 KiB RX cap; 10 pipes; 4 KiB read chunk; 4 s reconnect; TX queue max 8 | F1 (queue policy), Suggestions |
| 70-119 | State, frame struct, globals | Connection enum, flexible-array TX frame, client id, diagnostics, TX queue, incremental RX parser state, Win32 overlapped handles / POSIX fd | F2, F7, S6 |
| 120-141 | Helpers | LE u32 store/load (alignment/endian safe), pid | OK |
| 142-200 | TX queue: clear/send/pop | FIFO; handshake clears queue; full queue drops oldest; allocs header+payload copy; pop frees head | **F1**; pop assumes non-empty head (holds at call sites) |
| 201-259 | `ipc_rx_reset`, `ipc_dispatch` | Frees RX payload; PING→PONG, CLOSE→disconnect, READY substring detect, other FRAMEs trace-logged/ignored | F3, F8, F10-ish diagnostics in Suggestions |
| 260-306 | `ipc_rx_feed` incremental parser | Reassembles split header/payload across reads, caps payload, NUL-terminates, dispatches per complete frame | Mostly sound; F8 (continues after CLOSE), F3 (partial-frame stall) |
| 307-339 | `ipc_disconnect` | Cancel/close pipe+events or close socket, clear queue/RX, schedule reconnect in 4 s | **F2** (Win32), F10 |
| 340-397 | `ipc_try_connect` (Windows) | Tries pipes 0-9 overlapped, 200 ms busy-wait+retry, creates read/write events, cleanup on event failure | F5, F10, F11 |
| 398-459 | `ipc_try_connect` (POSIX) | Candidate dirs (XDG/flatpak/snap/TMPDIR/TMP//tmp) × indices 0-9, non-blocking Unix connect, macOS `SO_NOSIGPIPE` | F6, F11, S2, S5 |
| 460-475 | `discord_ipc_start` | Validates non-empty id, no-op if already running, copies id, connect ASAP | F7 |
| 476-480 | `discord_ipc_ready` | State check | OK |
| 481-520 | `discord_ipc_process` reconnect + handshake | 4 s retry cadence, failure diagnostics, builds/queues handshake JSON | F3, F7, F10, F11 |
| 521-580 | Windows pump | Single outstanding overlapped write, then overlapped reads until would-block; feed parser; CLOSE check | **F1, F2**, F4, S1 |
| 581-625 | POSIX pump | `send` loop until EAGAIN, then `recv` loop until EAGAIN; feed parser; CLOSE check | **F1**, F4, S1 |
| 626-700 | `discord_ipc_set_activity` | READY gate, parse activity, build envelope {cmd,args{pid,activity},nonce}, serialize, queue; careful ownership unwinding | F9, S4 |
| 701-709 | `discord_ipc_stop`, `#endif` | Clear queue, disconnect, forget client id | F2 (clear-before-cancel order) |

## Confirmed bugs
### [F1] Queue eviction frees the in-flight / partially-sent head frame — Severity: High; Category: memory safety / stream corruption; Location: lines 163-170, 524-549, 583-600 (enqueue sites 218, 685)
Evidence: `while(ipc_tx_count >= IPC_QUEUE_MAX) { struct ipc_frame* old = ipc_tx_head; ... free(old); }` with no check of `old->sent` or `ipc_write_pending`.
Why wrong: the head is exactly the frame being written. On Windows its buffer was handed to `WriteFile(..., f->data + f->sent, ...)` and may still be referenced by the OS; freeing it is use-after-free. On POSIX, if `sent > 0` (partial send then `EAGAIN`), dropping the remainder means the next frame's bytes are parsed by Discord as the tail of the previous payload — permanent stream desync until the length field happens to resync or the oversized check trips. The comment at 66-68 ("dropping the oldest frame under pressure is harmless") is false for the head.
Trigger/specific case: write pending/partial (Discord slow to read), then 8 more frames queued — e.g. a peer sending a burst of PINGs in one read chunk, each queueing a PONG at line 218 while the write is still outstanding; or repeated `set_activity` while the pipe is back-pressured. Also, if the evicted frame was a `SET_ACTIVITY`, rpc.c has already cleared `needs_update` on queue success, so presence stays stale with no ready-edge to retrigger it.
Runtime effect: heap UAF/corruption on Windows — and even without a crash, the pending write's completion is then credited to the new head (`ipc_tx_head->sent += written`, line 547), skipping or popping unsent bytes; garbled frames, lost presence, or forced reconnect on POSIX.
Suggested fix: never evict a frame with `sent > 0` or the overlapped-pending head; evict the oldest *unsent* frame (skip head), or drop the *incoming* frame / coalesce `SET_ACTIVITY` frames instead. E.g. walk from `head->next` for the first `sent==0` victim; if none, return -1/drop new.

### [F2] Windows teardown cancels overlapped I/O but never waits for completion before freeing/reusing buffers — Severity: High; Category: memory safety / Win32 contract; Location: lines 310-338, 375-378, 702-704
Evidence: `CancelIo(ipc_handle); CloseHandle(ipc_handle);` then events are closed, `ipc_queue_clear()` frees the write buffer, and the next connect does `ZeroMemory(&ipc_read_ovl, ...)` / `ZeroMemory(&ipc_write_ovl, ...)`. `discord_ipc_stop` is worse: `ipc_queue_clear(); ipc_disconnect();` frees the in-flight write buffer *before* even cancelling.
Why wrong: `CancelIo` only initiates cancellation; the `OVERLAPPED` struct, its event, `ipc_read_buf`, and the write frame buffer must stay alive until the operation completes (`GetOverlappedResult(..., TRUE)` or event wait). A late completion can write into the freed frame / zeroed-and-reused `OVERLAPPED` of the *next* connection.
Trigger: disconnect/stop/CLOSE/oversized-frame while a read or write is pending (the normal state — a read is almost always outstanding), then reconnect 4 s later reuses the same static `OVERLAPPED`s.
Runtime effect: intermittent heap corruption / corrupted next connection, timing-dependent and hard to reproduce.
Suggested fix: `CancelIoEx` per operation, then wait for each pending operation (`GetOverlappedResult(handle, ovl, &n, TRUE)`) before closing events/handle or freeing the queue; in `stop`, disconnect before clearing the queue.

### [F3] No handshake/stall timeout: non-READY reply or silent peer wedges presence forever — Severity: Medium; Category: stuck state machine; Location: lines 241-256, 486-520
Evidence: unexpected handshake reply only logs: `log_warn("Discord RPC: unexpected handshake reply: ...")`; state stays `IPC_HANDSHAKE_SENT`, and reconnect logic only runs in `IPC_DISCONNECTED`.
Why wrong: anything that accepts the connection but never sends a matching READY — wrong/stale endpoint squatting `discord-ipc-0`, Discord error dispatch (bad client id, cf. F7), a peer that sends a partial header/payload then stalls (parser waits for up to 256 KiB), or READY JSON whose spacing differs from the three hard-coded substrings at 248-249 (e.g. `"evt" : "READY"`, or an embedded NUL before `evt` truncating `strstr`) — blocks trying pipes 1-9 and all retries until the peer closes or the game restarts.
Trigger: start game before Discord finishes starting / another app holds ipc-0 / truncated client id.
Runtime effect: presence silently never appears for the whole session; only one warn line.
Suggested fix: record handshake start time; in `process`, if `HANDSHAKE_SENT` for >~5 s or a non-READY FRAME arrives, `ipc_disconnect()`; note the existing 4 s backoff alone retries the *same* first candidate, so pair this with candidate rotation (F11) to actually reach other indices. Ideally parse `evt` properly (see Suggestions).

### [F4] Read pump is unbounded per frame: flooding peer livelocks the game loop and floods the log — Severity: Medium; Category: DoS / frame hitch; Location: lines 553-580, 605-623, 233-238
Evidence: `for(;;) { ... recv/ReadFile ... ipc_rx_feed(...) }` exits only on would-block/error/CLOSE; every FRAME in READY state is `log_trace("... reply: %.*s", (int)length, ...)` with length up to 256 KiB.
Why wrong: contradicts the header contract ("non-blocking and cheap... returns immediately", discord_ipc.h:32-46). A peer that keeps sending (buggy Discord, squatter per S3, PING flood — each PING also allocates/queues a PONG) keeps `recv` succeeding forever, so `discord_ipc_process()` never returns; trace logging adds disk-fill/log-spam amplification.
Trigger: local process on the socket/pipe streaming frames; or Discord dispatching a large burst.
Runtime effect: game freeze (100% CPU in pump), possible multi-MB log growth.
Suggested fix: budget per pump (e.g. max N frames / 64 KiB / ~1 ms, then return and continue next frame); cap/sanitize payload logging (first ~200 bytes, strip control chars).

### [F5] Windows connect sweep can block the main thread ~2 s — Severity: Medium; Category: frame hitch / contract; Location: lines 347-372
Evidence: `if(last_err == ERROR_PIPE_BUSY && WaitNamedPipeA(pipe_name, 200))` inside the 10-pipe loop.
Why wrong: worst case 10 × 200 ms = 2 s inside one `discord_ipc_process()` call, repeated every reconnect sweep (every ~4 s) while all pipe instances stay busy — a recurring multi-second freeze, not "returns immediately".
Trigger: Discord starting up / other clients holding all pipe instances.
Runtime effect: visible hitch/freeze every few seconds until a pipe frees.
Suggested fix: wait on at most one pipe per sweep, use a much smaller timeout (e.g. 10-20 ms), or remember the busy index and retry it next sweep without waiting.

### [F6] POSIX candidate base dirs silently truncated at 64 bytes, defeating the path-length check — Severity: Low; Category: portability / silent feature failure; Location: lines 401-422
Evidence: `char bases[8][64]; snprintf(bases[base_count++], 64, "%s/app/com.discordapp.Discord", env);` return value ignored; later `plen` check at 420-422 only validates the already-truncated path.
Why wrong: flatpak suffix is 27 chars, so any `XDG_RUNTIME_DIR` longer than 36 chars truncates the flatpak candidate (snap: >50); a long `TMPDIR` (common on macOS) truncates the base itself. Result is connecting to a wrong/nonexistent directory with only generic "can't reach Discord" logs.
Trigger: long runtime/tmp paths; flatpak Discord with non-default `XDG_RUNTIME_DIR`.
Runtime effect: presence never connects for those installs.
Suggested fix: size bases to e.g. 108/128 and check `snprintf` return, skipping (and trace-logging) candidates that don't fit instead of truncating.

### [F7] Client ID silently truncated and interpolated into handshake JSON unescaped — Severity: Low; Category: input validation; Location: lines 88, 463-474, 512-516
Evidence: `static char ipc_client_id[32]; snprintf(ipc_client_id, sizeof(ipc_client_id), "%s", client_id);` then `"{\"v\":1,\"client_id\":\"%s\"}"`.
Why wrong: an ID >31 chars is silently cut (handshake then fails — and per F3 wedges); an ID containing `"`/`\`/control chars breaks/inject into the handshake JSON. Current IDs are build-time (`DISCORD_APP_ID` from CMake) and Discord IDs are ~17-19 digits, so impact is latent, but failure mode is undebuggable.
Trigger: misconfigured/oversized app id at build time.
Runtime effect: presence dead with misleading logs.
Suggested fix: reject IDs that don't fit or aren't `[0-9]+` (log once, disable), or build the handshake with parson escaping like `set_activity` does.

### [F8] Bytes after a CLOSE frame in the same read chunk are still parsed as a new stream — Severity: Low; Category: state machine; Location: lines 214-228, 264-305
Evidence: `ipc_dispatch` CLOSE calls `ipc_disconnect()` (clears queue/RX), but `ipc_rx_feed`'s `while(count > 0)` loop keeps consuming the remaining bytes; a trailing PING queues a PONG onto the just-cleared queue, a trailing oversized header makes feed return -1 and the caller disconnects again (resetting the reconnect timer).
Why wrong: post-close bytes belong to a dead connection; queuing frames for it relies on the next handshake's queue-clear (line 160-161) to clean up. No UAF today because `ipc_rx_reset` is idempotent and the payload pointer is nulled, but it is fragile.
Trigger: Discord sends CLOSE+anything coalesced in one `recv`.
Runtime effect: stray queued PONG (dropped at next handshake), possible extra reconnect delay; confusion if queue policy changes.
Suggested fix: have `ipc_dispatch`/`ipc_rx_feed` stop consuming once state becomes `IPC_DISCONNECTED` (check after each dispatch and return).

### [F9] `set_activity` accepts any JSON value, not just an object — Severity: Low; Category: API contract / silent failure; Location: lines 634-673 (contract: discord_ipc.h:52-57)
Evidence: `activity = json_parse_string(activity_json);` with no `json_value_get_type(activity) == JSONObject` check; `123`, `"x"`, `[]` are wrapped and shipped (parsed `null` is fine — it serializes back to `activity:null`, i.e. clear).
Why wrong: Discord rejects non-object, non-null activity with an `evt:"ERROR"` reply that this file only trace-logs (237), while the function returns 0 (queued) — caller believes presence updated. The in-tree caller (rpc.c, 1024-byte cap, always builds an object) doesn't trigger it today.
Trigger: future/other caller passing non-object JSON.
Runtime effect: silently missing presence.
Suggested fix: validate type is object (or JSON null ≡ clear) and return -1 with a warn otherwise; also warn-log ERROR replies instead of trace (see Suggestions).

### [F10] Diagnostics lose the real error and latch forever — Severity: Low; Category: observability; Location: lines 357-370, 95-97, 497-509
Evidence: (a) if `WaitNamedPipeA` succeeds but the retry `CreateFileA` fails, `last_err` is never refreshed (only set to 0 on success), so access-denied detection/logging at 368-370 uses stale `ERROR_PIPE_BUSY`; (b) `ipc_warned_denied` is set once and never reset — not on successful connect (509 resets only `ipc_fail_streak`) nor in `stop` — so after fixing an elevation mismatch once, a later recurrence gets no hint; similarly a peer that accepts-then-closes every sweep resets the fail streak each time and logs connect/disconnect every ~4 s indefinitely; (c) each such cycle can also emit the full CLOSE payload at warn level (lines 222-224, up to 256 KiB per cycle, unsanitized), so a flapping peer grows the log at ~64 KiB/s.
Trigger: busy-then-denied pipe; repeated elevation mismatch across sessions within one run; flapping endpoint.
Runtime effect: misleading/absent log guidance — the exact failure this diagnostics block exists to prevent.
Suggested fix: `last_err = GetLastError()` after the retry; reset `ipc_warned_denied` on successful READY (and in start/stop); count accept-then-close cycles toward backoff/log throttling.

### [F11] No candidate rotation: first accepting endpoint monopolizes every retry — Severity: Low; Category: stuck state machine / discovery; Location: lines 347-394, 416-457, 486-519 (teardown line 338)
Evidence: every connect sweep starts again at pipe index 0 (Windows) or the first base directory x index 0 (POSIX), `ipc_try_connect` returns on the first endpoint that accepts, and `ipc_disconnect` only sets the 4 s retry timer — no failed candidate is remembered.
Why wrong: an endpoint that accepts and then closes, sends CLOSE/error, or trips the oversized-frame check is re-picked on every sweep forever, so a real Discord listening on `discord-ipc-1..9` (it takes the next index when 0 is occupied) or in a later base directory (e.g. flatpak) is never tried. Distinct from F3 (peer stays open but never sends READY) and from the log flap in F10.
Trigger/specific case: a bridge/squatter/wrong-flavour endpoint on `discord-ipc-0` that accept-then-closes (or rejects the handshake then closes), with Discord on a later index/dir.
Runtime effect: presence never connects despite a reachable Discord; connect/disconnect cycle every ~4 s.
Suggested fix: remember the last candidate (base + index) that failed before READY and start the next sweep after it (wrapping around), or continue the sweep within the same attempt on pre-READY failure; reset rotation once READY is reached so a transient close of the real Discord is still retried.

## Suspected issues / needs runtime test
### [S1] Zero-progress write spins forever — Severity: Medium (suspected); Category: livelock; Location: lines 540-550, 592-600
Evidence: POSIX handles `n < 0` but `n == 0` falls through to `f->sent += 0` and loops; Windows likewise if `written == 0`. Why suspected: `send` with length>0 returning 0 and overlapped pipe writes completing with 0 bytes are both rare/implementation-dependent, but the code has no progress guard if they occur. Test: fake endpoint / fault injection returning 0-length completions; or simply add the guard (`if(n==0) break;` / treat as would-block) defensively.

### [S2] POSIX `EINPROGRESS` treated as connected; `SO_ERROR` never checked — Severity: Medium (suspected); Category: connection correctness; Location: lines 444-448
Evidence: `if(connect(...) == 0 || errno == EINPROGRESS) { ipc_socket = fd; ... return 0; }`. Why suspected: for AF_UNIX, non-blocking connect usually completes or refuses immediately (backlog-full gives `EAGAIN`, which here is treated as "absent" and moves to the next index), so how often `EINPROGRESS` occurs is platform-dependent; but if it does and the connect later fails, the handshake is queued into a dead socket, the sweep stops at this candidate, and every retry re-picks the same first candidate — never reaching the real Discord on a later index/dir. Test: connect to a socket with a full listen backlog on Linux/macOS and observe errno + subsequent send/recv behavior. Fix if confirmed: poll for writability and check `getsockopt(SO_ERROR)` before declaring connected, continue sweep on failure.

### [S3] Unauthenticated local endpoint: squatter can harvest presence or feed frames — Severity: Medium (suspected/design); Category: local security/privacy; Location: lines 347-351, 401-455
Evidence: first `discord-ipc-N` that accepts wins; no peer credential/ownership check (`SO_PEERCRED`, socket-file owner, pipe server identity). The `/tmp` fallback (line 414) is world-writable, and activity includes the server name (rpc.c details field). Why suspected: partly inherent to Discord IPC, but the `/tmp` fallback and relative-path env dirs widen it; any local process racing Discord can receive client id + activity (server name, party size, timestamps) and inject PING/CLOSE/flood frames (F4/F8). Test: plant a fake Unix socket at `$TMPDIR/discord-ipc-0` (and named pipe on Windows) before Discord starts; observe handshake/activity. Mitigation options: prefer private runtime dirs, verify socket owner == euid before connecting, drop the `/tmp` fallback when `XDG_RUNTIME_DIR` exists.

### [S4] `json_value_free(NULL)` tolerance not verified — Severity: Low (suspected, downgraded in verification pass 1); Category: memory; Location: lines 646-661
Evidence: the original double-free concern is disproved — parson's own wrappers (`json_object_set_string`/`_number`/`_boolean`/`_null`, parson.c:2108-2149) call `json_value_free(value)` when `json_object_set_value` fails, so a failed `set_value` leaves ownership with the caller and lines 657/697 are correct. What remains unverified: lines 648/659 call `json_value_free(activity)` when `activity` is NULL (clear-activity path, on allocation failure), and `json_value_free` (parson.c:1579) switches on `json_value_get_type(value)` with no explicit NULL check in its opening lines. Why suspected: if `json_value_get_type` dereferences NULL, that OOM-only path crashes instead of returning -1. Test: read `json_value_get_type` and the tail of `json_value_free`, or run clear-activity under ASan with allocation-failure injection.

### [S5] SIGPIPE protection is partial — Severity: Low (suspected); Category: portability/crash; Location: lines 432-436, 587-591
Evidence: `SO_NOSIGPIPE` set only `#ifdef __APPLE__` and its return ignored; `MSG_NOSIGNAL` used only `#ifdef MSG_NOSIGNAL`, else flags 0. Header scopes POSIX support to Linux/macOS, where this mostly works; but if `setsockopt` fails on macOS, or the file is built on another BSD, a send to a closed socket raises SIGPIPE and kills the game instead of returning EPIPE. Test: build/run on macOS with forced setsockopt failure; check signal disposition. Fix: check the return (fail the connect), and/or ignore SIGPIPE process-wide at start, or use `SO_NOSIGPIPE` wherever defined.

### [S6] No stated threading contract; all state is unsynchronized globals — Severity: Low (suspected); Category: race; Location: lines 87-119 and all entry points
Evidence: header says `process()` is meant for the main loop but doesn't forbid calling `set_activity`/`stop`/`start` from another thread; queue/state/fd have no locks. In-tree caller rpc.c appears to drive everything from one tick path (grep: rpc.c:181-276), so likely safe today. If any future caller enqueues from a network thread while `process` pumps, F1-class UAF races result. Test: confirm rpc tick thread affinity; fix by documenting "main thread only" in the header or adding a mutex around queue/state.

## Gameplay / physics / feel risks
N/A for gameplay/physics — no simulation, input, or rendering code. Feel-adjacent risks are frame-time only: F4 (unbounded pump), F5 (~2 s connect sweep), S1 (write spin). Presence-correctness risks: F1, F3, F6, F9.

## Suggestions (not bugs)
1. Log `evt:"ERROR"` replies at warn (bounded/sanitized) instead of trace-only (line 237) — unknown asset keys etc. currently fail invisibly at default log level. Low effort.
2. Cap and sanitize payload logging: first ~200 bytes, escape control/non-printable bytes — prevents log injection and disk fill from a 256 KiB frame. Low effort.
3. Add an outgoing frame size cap inside `ipc_queue_send` (e.g. 256 KiB, mirroring RX): currently `malloc(sizeof(*f)+8+length)` and the `(uint32_t)strlen` cast at 685 are only safe because callers cap input (rpc.c 1024 B; PONG ≤256 KiB); on 32-bit a huge length could wrap the allocation. Low effort, defense in depth.
4. Parse READY with parson (`evt` field equality) instead of substring variants (248-249) — removes false positives (READY string nested in an error payload) and spacing false negatives feeding F3. Low effort.
5. Use a monotonic clock for reconnect/handshake deadlines instead of `time(NULL)` (338, 484-491) — wall-clock adjustments can stall retries for arbitrarily long or fire them early. Low-medium effort (platform shim).
6. POSIX hygiene: `SOCK_CLOEXEC`/`FD_CLOEXEC` on the socket (currently inherited by any child process the game spawns, keeping Discord's connection open), ignore relative `XDG_RUNTIME_DIR`/`TMPDIR` values, and dedupe candidate bases (TMPDIR==/tmp etc. currently rescans the same 10 sockets). Low effort.
7. Reset diagnostics (`ipc_fail_streak`, `ipc_warned_denied`, nonce optionally) in `discord_ipc_start`/`stop` so a disable/enable cycle starts clean (cf. F10). Trivial.
8. Add a fake-IPC test harness (scriptable Unix socket / named pipe): fragmented header/payload, PING burst during pending write (F1), CLOSE+trailing bytes (F8), silent peer (F3), oversized frame, busy pipes (F5). Medium effort, high value given how timing-dependent F1/F2 are.

## Cross-file checks
- `discord_ipc.h` (65 lines, read in full via grep dump): API contract — "non-blocking and cheap / returns immediately" (32-46, basis for F4/F5), activity must be a JSON object or NULL (52-57, basis for F9), desktop-only scope (25-30, bounds S5).
- `rpc.c` symbol/field grep (lines 40-61, 96-156, 181-283): activity capped at 1024 B, coalesced, includes server name as `details`; resends on ready-edge (261-278) but clears `needs_update` when merely queued (276-278, relevant to F1); sole in-tree caller of all five API functions.
- `parson.h:175-176`, `parson.c:2064`, `parson.c:1579`, plus parson's own wrappers (parson.c:2108-2149) which `json_value_free(value)` when `json_object_set_value` fails: failed `set_value` leaves ownership with the caller, so lines 657/697 do not double-free; only `json_value_free(NULL)` tolerance remains unverified — see S4.
- `CMakeLists.txt:549`: `USE_RPC` + `DISCORD_APP_ID` are build-time definitions (bounds F7 to misconfiguration).
- Grep for `discord_ipc_*` / `USE_RPC` across src: no other callers; mobile builds compile the file out via the header/`#ifdef` pairing.

## Coverage statement
Read lines 1-709 in full (entire file, single numbered dump; 709 lines / 29735 bytes). One batched cross-file grep call as listed above; no other files read in full except `discord_ipc.h` (65 lines). Not verified: `json_value_free(NULL)` tolerance (S4, narrowed in verification), actual Win32 overlapped-cancellation timing (F2 is contract-based, not runtime-reproduced), AF_UNIX `EINPROGRESS`/`EAGAIN` behavior per OS (S2), Discord's real READY/ERROR payload shapes and size distribution, rpc.c threading beyond symbol grep (S6), and `log.h` macro argument evaluation/level defaults.

## Verification pass 1
- Source lines re-read: 709; findings checked: 16 (F1-F10, S1-S6); corrections: (1) F1 runtime effect now includes the pending Windows write completion being credited to the new head at line 547 after eviction; (2) F3 fix no longer claims backoff retries other indices — it retries the same first candidate, rotation needed (F11); (3) F6 flatpak suffix arithmetic corrected to 27 chars / truncation above 36 chars; (4) F9 removed parsed `null` from rejected examples (`activity:null` is a valid clear); (5) F10 now includes full unsanitized CLOSE payload (up to 256 KiB) logged at warn per flap cycle; (6) S4 narrowed/downgraded and cross-file/coverage statements made consistent (see below); false positives removed/downgraded: S4 downgraded Medium->Low and narrowed — `json_object_set_value` failure double-free disproved by parson wrappers at parson.c:2108-2149, only `json_value_free(NULL)` tolerance remains; missed findings added: F11 (no candidate rotation, first accepting endpoint monopolizes retries); coverage fixes: none to ranges (table already tiles 1-709 contiguously), added F11 tags to the 340-397, 398-459 and 481-520 rows and finding counts to the header; remaining unverified: `json_value_free(NULL)`/`json_value_get_type` tail, actual Win32 overlapped-cancellation timing, AF_UNIX `EINPROGRESS`/`EAGAIN` behaviour per OS, Discord's real READY/ERROR payload shapes, rpc.c threading beyond sole-caller grep, and `log_log` level filtering/formatting order.
