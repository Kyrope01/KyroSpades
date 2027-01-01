# Audit: src/chathistory.c
- Lines/bytes: 375 lines, 11106 bytes.
- Role: Intended to lazily load older chat, but reads `logs/MM-DD-YYYY.log` while the logger writes `logs/YYYY-MM-DD.log` (F12), so it finds no current logs; otherwise it would load on a worker thread, one producing day at a time, filtering by the current server IP/port and prepending batches to a public in-memory history. It infers which `main.c:N` log tag is chat output from a “joined the … team” line, and suppresses today's live-session lines via the last matching “Connecting to” line.
- Overall risk verdict: **High for the feature (silently dead via F12); Medium otherwise.** No ordinary-path memory corruption found; synchronization is mostly sound if all API calls except the worker are confined to one thread. Once F12 is fixed, the main risks are silent history loss/duplication (especially across midnight), poisoning of the parser by chat text copied into logs, unbounded work/memory on large logs, and several malformed-input/ignored-error paths.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-12 | Includes | stdio/stdlib/string/time/pthread/stat; local headers | OK; S6 |
| 13-38 | Constants and global state | Public/worker buffers, lock, version, loading/no-more, day offset, target, worker fields | S1, S2, S8 |
| 39-44 | `hist_state_clear` | Frees array, zeroes count/cap | OK |
| 45-56 | `hist_state_push` | Doubling realloc append, returns success | F4, S7 |
| 57-71 | `hist_state_prepend` | Reallocs exact total, memmoves old batch, copies older batch | F4, F5, S7 |
| 72-91 | `chathistory_reset` | Joins worker, clears state/target/flags under lock, bumps version | F5, S1 |
| 92-122 | `loading/no_more/count/version` getters | Locked scalar reads | OK; S8 |
| 123-132 | `chathistory_get` | Bounds-checks under lock, returns interior pointer after unlocking | S1 |
| 133-154 | `build_log_path` | `time(NULL)-days*86400`, reentrant localtime, `strftime` path (wrong date format vs writer) | F6, F12 |
| 155-171 | `parse_log_timestamp` | `sscanf` date/time, `mktime` | F7, F11 |
| 172-185 | `detect_main_c_tag` | Finds `main.c:N: ` anywhere, returns payload | F3, F7, S3 |
| 186-203 | `parse_connecting_line` | Finds `network.c:` then `Connecting to … at port …` anywhere | F3, F7, S5 |
| 204-214 | `payload_is_join_marker` | Substring heuristic for chat-tag discovery | F2, S3 |
| 215-236 | `scan_log_file` first pass | Opens file, finds first join-marker tag; no tag returns 1 | F2, F8, F10 |
| 237-254 | Today's cutoff pass | Finds offset of last connecting-to-target line | F1, F3 |
| 255-304 | `scan_log_file` emit pass | Tracks current server in-file, filters chat tag/target, truncates payload, pushes | F1, F3, F4, F10, F11 |
| 305-330 | `worker_main` | Scans today→30 days back until a day “produces”, publishes advance/no-more/done | F2, F5, F8, F9, F12 |
| 331-359 | `chathistory_request_load` | Guards, pins target once, clears worker result, creates thread | F4, S1, S2, S5, S9 |
| 360-375 | `chathistory_poll` | If done: joins, prepends, advances offset, clears loading | F4, F5, F9, S1, S9 |

## Confirmed bugs

### [F1] Sessions crossing midnight lose or duplicate chat — Severity: Medium; Category: logic/state
- Location: lines 220-221, 241-254, 267-282, 287-288.
- Evidence: `char cur_ip[64] = {0}; int cur_port = 0;` reset per file; `if(strcmp(cur_ip, target_ip) != 0 || cur_port != target_port) continue;`; cutoff only set from a connecting line in today's file.
- Why wrong: Connection state is not carried between day-files, and the actual log writer does not rotate at midnight: `main.c:2725-2731` opens `logs/YYYY-MM-DD.log` once at startup and calls `log_set_fp`, and `log.c` has no rotation (its only `L.fp` assignment is in `log_set_fp`). So a file is named for the process-start date, not the write date. In a process running across midnight, post-midnight live-session lines are appended to the startup-date file; next-day loading scans that file with `is_today=0`, so no cutoff is applied and the whole still-live session is emitted as history, duplicating the session log, while today's file is absent or belongs to an earlier run. Conversely, if log rotation per write-date is added (or files are otherwise split at midnight) without carrying state, a session begun yesterday has no connecting line in today's file and its continuation chat is filtered out as “other server”, and a connecting line at the end of one file loses `next_is_session_start` for the first chat in the next file. (All of this is currently masked by F12.)
- Trigger: Connect 23:50, chat after 00:00, later scroll history; or connect before midnight and first chat after midnight.
- In-game/runtime effect: Once F12 is fixed: duplicated live-session lines in history after midnight in a long-running process (or, with naive rotation, missing post-midnight history), and missing session separators across file boundaries.
- Suggested fix: Decide one coherent scheme: rotate the log at midnight AND persist/seed `cur_ip/cur_port/next_is_session_start` across scanned days, or keep startup-date files and apply the live-session cutoff to whichever file contains the live session (pass live-session start time/offset from the caller). Do not fix F12's filename format alone without this.

### [F2] A day with no join marker is skipped and blocks older history for that load — Severity: Medium; Category: logic/feature silently not working
- Location: lines 223-236, 316-322.
- Evidence: `if(chat_tag == 0) { fclose(f); return 1; }`; worker: `if(produced > 0) { produced_any = 1; days++; break; }`.
- Why wrong: Return value conflates “1 line produced” with “file existed but tag unknown”, including an empty file. That day's chat (present but no one joined that day, join was before midnight, or marker was split/changed) is never extracted, the offset advances past it, and older days are not reached until another load request. This is inconsistent with a tagged file containing no target chat, which returns 0 and the worker continues older in the same load.
- Trigger: Existing empty/no-join log for today or an intermediate day, with valid history yesterday/older.
- In-game/runtime effect: Scrolling appears to load nothing; repeated scrolls are needed per such day, and that day's chat is permanently absent for the session.
- Suggested fix: Return a distinct status (`-1`/enum) for no-tag; continue to older days in the same worker run. Better, cache/fall back to a known chat tag from adjacent days or a stable log category instead of requiring a join event in every file.

### [F3] Chat text in logs can spoof connection/chat-tag parsing — Severity: Medium; Category: untrusted input/parser anchoring
- Location: lines 174-183, 188-201, 248-251, 267-281.
- Evidence: `strstr(line, "main.c:")`, `strstr(line, "network.c:")` then `strstr(p, "Connecting to ")`; emit pass tests `parse_connecting_line` before `detect_main_c_tag`.
- Why wrong: Tags are not anchored to the log header, nor is the numeric tag/format position validated. A player chat payload containing `network.c:1: Connecting to <target> at port <port>` is consumed as a real connection: it can set today's cutoff (truncating earlier history or exposing live-session lines as history), change `cur_ip/cur_port` so subsequent real chat is dropped, or forge a session-start. Tag spoofing via chat payload is narrower: in a real chat line the first `main.c:` is the header tag, so a payload copy cannot forge the tag; only a non-chat log line quoting `main.c:N: … joined the X team` before any real join could misidentify it. The real header grammar is fixed (`log.c:144`: `%Y-%m-%d %H:%M:%S %-5s file:line: `), so anchoring is straightforward.
- Trigger: Any remote player sends the crafted string; it is written to the local log as chat, then history is loaded.
- In-game/runtime effect: Remotely triggerable disappearance/duplication/misattribution of local chat history.
- Suggested fix: Parse the fixed log-header grammar from column 0 (timestamp, source file:line) and only accept `network.c`/`main.c` in that header field; require the connecting payload to match the whole remainder. Ideally add an explicit stable category to log lines.

### [F4] Allocation failures are ignored but the day is marked consumed — Severity: Low; Category: error handling/memory
- Location: lines 45-55, 59-70, 297-298, 367-372.
- Evidence: `hist_state_push(out, &hl); produced++;`; poll: `hist_state_prepend(&public_state, &worker_result); hist_state_clear(&worker_result); … next_day_offset = worker_advance;`.
- Why wrong: `push`/`prepend` correctly report realloc failure, but callers discard it. A failed push still counts as produced and stops the worker; a failed prepend discards the whole batch, bumps version, clears loading, and advances past the scanned day(s), so no retry occurs.
- Trigger: OOM/fragmentation while loading a large day or prepending to a large history.
- In-game/runtime effect: Silent partial/empty history that cannot be recovered by scrolling further (until reset/reconnect).
- Suggested fix: Propagate failure: count only successful pushes, abort scan with an error status, and in poll only advance `next_day_offset`/clear result after successful prepend; otherwise keep result for retry or reset offset and surface/log the error.

### [F5] Unbounded log size, memory, passes, and blocking join — Severity: Medium; Category: resource/performance
- Location: lines 215-303, 305-328, 72-77, 367.
- Evidence: No cap on lines/bytes; up to three `fgets` passes over today's file (two over older files, first pass may scan nearly all of it); `hist_state_prepend` memmoves the entire existing history each batch; `chathistory_reset` unconditionally `pthread_join`s.
- Why wrong: A spam-inflated or corrupt multi-hundred-MB/GB day log is fully scanned, every matching line becomes a ~272-byte `chathistory_line` (`raw[256]` plus fields, per header), then poll copies the accumulated array on the main thread. Reset/disconnect/shutdown can block for the whole remaining scan of up to 31 files.
- Trigger: Busy/spammed server day, log not rotated, then scroll history or disconnect.
- In-game/runtime effect: Long loading, RAM spike, frame hitch on poll, freeze on reset/exit; possible OOM (see F4).
- Suggested fix: Cap total/per-day lines and bytes (keep newest), single-pass scan where possible (remember tag/candidates or store offsets), reserve geometric capacity in prepend or store batches in a deque, and make reset cancellable/cooperative (atomic cancel checked per N lines) instead of an unbounded join.

### [F6] Fixed 86400-second days skip/duplicate files around DST and midnight — Severity: Low; Category: date/time
- Location: lines 134-135, 307-316.
- Evidence: `time_t t = time(NULL) - (time_t)days_back * 86400;` recomputed per file.
- Why wrong: Local calendar days are 23/25 hours at DST transitions, so early-morning offsets can land on the wrong date (skipping or repeating a log). If a scan/request straddles midnight, the meaning of each offset shifts mid-scan and `next_day_offset` thereafter refers to a different date than when it was stored.
- Trigger: Load history shortly after midnight on/after a DST transition, or a slow scan crossing 00:00.
- In-game/runtime effect: One day missing or duplicated in history.
- Suggested fix: Capture “today” once per load/session as a civil date and subtract calendar days via `tm_mday -= days_back; mktime()` normalization.

### [F7] Malformed log numbers can overflow signed int / invoke UB — Severity: Low; Category: malformed input/overflow
- Location: lines 159, 179, 200.
- Evidence: `sscanf(line, "%d-%d-%d %d:%d:%d", …)`; `n = n * 10 + (*p - '0')` unbounded; `*out_port = atoi(…)`.
- Why wrong: A corrupt/crafted log line with many digits (reachable via F3-style payloads in non-header positions) overflows `int` in tag accumulation; `%d` and `atoi` overflow are also undefined. Port is not range-checked (negative/>65535/garbage suffix accepted).
- Trigger: Log containing `main.c:999999999999999999: x` outside a real header, huge timestamp fields, or `at port 999999999999`.
- In-game/runtime effect: UB; in practice wrong tag/port matching, sanitizer abort in debug builds.
- Suggested fix: Parse with `strtol`/`sscanf` width limits plus range checks (tag 1..INT_MAX with early bail, port 1..65535, date fields sane) and require delimiters/end-of-token.

### [F8] Transient I/O errors are treated as “no history” and skipped permanently — Severity: Low; Category: ignored errors
- Location: lines 216-217, 262, 301-302, 313-322.
- Evidence: `if(!f) return 0;`; `if(stat(path, &st) != 0) { days++; continue; }`; no `ferror(f)` check after any `fgets` loop.
- Why wrong: `stat` failure conflates ENOENT with permission/transient errors; the stat→fopen race (rotation/deletion) returns 0 and the worker advances; a mid-file read error looks like EOF and may return a partial “produced” batch. None of these is logged or retried. The redundant `stat` also admits directories/special files to `fopen`: a directory makes `fgets` fail and fall into the F2 pseudo-produced return, and a FIFO at that path would block the worker in `fopen` (and thus block reset's join, F5) indefinitely.
- Trigger: Log rotated/deleted between stat and fopen, unreadable file, disk/read error.
- In-game/runtime effect: A day silently missing until reset; no diagnostic.
- Suggested fix: Drop `stat`, `fopen` directly, distinguish ENOENT (skip) from other `errno` (log + stop without advancing), and check `ferror` before returning produced.

### [F9] No-more detection needs an extra empty load; range is 31 days — Severity: Low; Category: off-by-one/state machine
- Location: lines 13, 310, 325-326, 370-372.
- Evidence: `while(days <= HIST_MAX_DAYS)`, `worker_no_more = (days >= HIST_MAX_DAYS && !produced_any);`.
- Why wrong: Offsets 0..30 inclusive are 31 calendar days. If day 30 produces (or returns the F2 pseudo-1), `days` becomes 31 but `produced_any` forces `worker_no_more=0`; the next request runs a worker that scans nothing before finally setting no-more. Version is bumped for the empty prepend too.
- Trigger: History exists exactly 30 days back, then scroll again.
- In-game/runtime effect: One spurious loading cycle/rebuild; minor.
- Suggested fix: `worker_no_more = (days > HIST_MAX_DAYS);` after the loop (and decide whether 30 means offsets 0..29).

### [F10] Long/binary log lines are split and payload truncation is unsafe for encodings — Severity: Low; Category: edge cases/truncation
- Location: lines 224-225, 245, 262, 291-295.
- Evidence: fixed `char line[1024]` with `fgets`; `if(pl >= sizeof(hl.raw)) pl = sizeof(hl.raw) - 1;`.
- Why wrong: Lines over 1023 bytes are processed as multiple pseudo-lines: join/connect markers can be split and missed, and a continuation chunk can be parsed as a new tagged/connecting line (compounding F3). Embedded NULs truncate string processing mid-chunk. Truncating `raw` to 255 bytes can split a UTF-8 sequence or a color-code escape the renderer expects.
- Trigger: Very long chat/log line, binary corruption in log.
- In-game/runtime effect: Missing/forged history lines, garbled tail characters/colors.
- Suggested fix: Read with dynamic `getline`-equivalent and discard/merge overlong lines explicitly; truncate on a UTF-8/color-code boundary.

### [F11] Timestamp parsing accepts/normalizes invalid dates; failure aliases real times — Severity: Low; Category: validation
- Location: lines 157-170, 286.
- Evidence: Only `sscanf(...) != 6` is checked; fields go straight to `mktime`; failure returns `0`.
- Why wrong: Month 99/day 999/hour 99 are silently normalized by `mktime` to a different date; `mktime` failure returns `(time_t)-1` unchecked; parse failure `0` is indistinguishable from 1970-01-01 local. Format is not anchored to exact widths/delimiters after seconds.
- Trigger: Corrupt log header or changed log timestamp format.
- In-game/runtime effect: Wrong dates/times shown in chatlog, possibly huge/negative ordering if the renderer sorts/groups by `when`.
- Suggested fix: Validate ranges (including days-in-month) and check `mktime != -1` with `errno`; store an explicit “unknown time” flag if needed.


### [F12] Reader looks for `MM-DD-YYYY.log`, writer creates `YYYY-MM-DD.log` — history never loads — Severity: High; Category: logic/feature silently not working
- Location: lines 133-151, 310-326 (reader); writer `main.c:2723-2731`.
- Evidence: Reader: `strftime(out, out_size, "logs/%m-%d-%Y.log", tm)`. Writer: `strftime(buf, 32, "logs/%Y-%m-%d.log", localtime(&t)); FILE* logfp = fopen(buf, "a"); … log_set_fp(logfp);` with comment “Match the log content's ISO-8601 date”. Grep of `src/` finds no other `%m-%d-%Y` log writer.
- Why wrong: The two filename formats never coincide (`01-02-2026.log` vs `2026-01-02.log`), so `stat(path)` fails for every offset 0..30, the worker advances to 31, sets `worker_no_more`, and the UI reports no/beginning-of history. Only manually renamed or pre-format-change files could ever be found. This masks F1-F11 in the current build; they become live once this is fixed.
- Trigger: Any normal run: connect, chat, open chatlog, press load-previous.
- In-game/runtime effect: Previous-chat history is silently always empty, regardless of how much chat is in `logs/`.
- Suggested fix: Change the reader to `logs/%Y-%m-%d.log`, ideally via one shared format constant used by both writer and reader; optionally fall back to the old `MM-DD-YYYY` name per day for legacy logs. Add a smoke test that writes a log via the real logger and loads it back. Coordinate with F1 (startup-date file, no midnight rotation) before shipping the one-line fix.

## Suspected issues / needs runtime test

### [S1] Thread-confinement contract is implicit; violating it gives races/UAF — Severity: High if violated; Category: concurrency (suspected)
- Location: lines 72-90, 123-131, 331-375; worker accesses lines 307, 316, 325-327.
- Evidence: `chathistory_get` returns `&public_state.lines[i]` after unlocking; poll reads `loading_flag` unlocked (361); request checks loading/no-more then later sets `loading_flag` (332, 346) and sets `worker_running = 1` only after `pthread_create` (349-356); reset reads `worker_running` unlocked (74).
- Why suspected: If reset/poll/request/get are all on one main thread, create/join plus the acquire/release `worker_done` flag make worker handoff of `worker_result/target_ip/next_day_offset/worker_advance` safe, and the comment at 123-124 states that assumption for readers. But nothing in the consulted header lines states it for all entry points. From a second thread: two requests can spawn two workers sharing `worker_result`; reset between create and `worker_running=1` can free `worker_result` under the worker; a cached `get` pointer is invalidated by poll's realloc/free.
- How to test: Inspect/confirm caller threads in chatlog/main (only call sites were grepped, not their threading context); run ThreadSanitizer with concurrent API calls if any non-main caller exists.
- Suggested fix: Document and assert main-thread confinement, or hold a reference/copy in `get`, set `worker_running` before create under lock, and make request's check-and-set atomic under one lock hold.

### [S2] Target server is pinned until reset; server switch without reset loads the wrong history — Severity: Medium; Category: state (suspected)
- Location: lines 336-341, 87-88.
- Evidence: `if(target_ip[0] == 0) { … target_port = network_current_port; }` — subsequent loads never compare against current `network_current_ip/port`.
- Why suspected: Correct if reset is guaranteed on every disconnect/server change; wrong if reconnecting to a different IP/port (or same IP, new port) can happen without `chathistory_reset`, in which case old-server history is prepended while connected elsewhere and `next_day_offset`/public buffer also carry over.
- How to test: Grep finds only two reset call sites — `chatlog.c:1827` inside `hud_chatlog_init` (referenced in the `struct hud` at `chatlog.c:2479-2480`) and shutdown `main.c:2331`; no disconnect/connect path resets. Remaining unknown is how often the HUD init callback runs (once at startup vs per chatlog activation). Runtime: load history on server A, switch to B, scroll without restarting; repeat with/without reopening chatlog.
- Suggested fix: In request, if pinned target differs from current network target, reset state before pinning the new one.

### [S3] One chat tag per file fails after a mid-day binary update — Severity: Low; Category: heuristic (suspected)
- Location: lines 223-231, 279-281.
- Evidence: First join marker wins (`break`); only `n == chat_tag` lines are emitted.
- Why suspected: If the game is updated/rebuilt during a day, `chat_add`'s `main.c` line number changes and the same log file contains two valid chat tags; only the first session's tag is extracted. A non-chat log line quoting a join phrase (F3) can likewise win the race. Proven second instance: `chat_add` logs via two different `log_info` call sites — `main.c:262` in the segment loop and `main.c:298` for the overflow tail segment when the segment cap is hit — so tail-segment lines carry a different `main.c:N` tag and can never match the join-derived tag.
- How to test: Concatenate logs from two builds with different chat line numbers in one day-file and load.
- Suggested fix: Collect all tags that produce join markers, or log a stable category token.

### [S4] Cutoff is the last connecting *attempt*, not a proven session start — Severity: Low; Category: de-duplication (suspected, narrowed)
- Location: lines 238-254, 263; `network.c:2323-2325, 2239`.
- Evidence: Comment: lines after last connecting-to-target “already in the in-memory ring”. But `Connecting to …` is logged before disconnecting the old session and before the connect attempts (`network.c:2323-2344`), so a failed attempt also writes a cutoff candidate.
- Why suspected: The original duplicate hypothesis is largely disproven: disconnect clears the session log (`chat_clear(0)` at `network.c:2239`, and `network_connect` disconnects first), so pre-cutoff lines from a previous session should not also be in the ring. What remains is narrow: a failed target attempt followed by a successful connection through any path that does not log a fresh `Connecting to <target>` would place the cutoff at the failed attempt and misclassify lines between the two. No such path was found in the grepped connect flow (room-code connects set port 0 and are rejected by request_load).
- How to test: Chat, fail a reconnect attempt to the same server, reconnect successfully, open chatlog and check for duplicated/missing lines around the failed attempt.
- Suggested fix: De-duplicate against the ring by timestamp+text, or pass the live session's actual start timestamp/sequence to the loader instead of inferring it from attempt logs.

### [S5] Server identity string may not match between log and current state — Severity: Low; Category: matching (suspected)
- Location: lines 196-201, 249, 274, 282, 334-340.
- Evidence: Exact `strcmp` on a token capped at 63 chars (`n >= out_ip_size` rejects); target copied from `network_current_ip[64]`.
- Why suspected: Mostly disproven for the normal path: the same `ip` argument is logged (`network.c:2323`) and stored to `network_current_ip` on connect success (`network.c:2281-2283`, via `network_connect_sub`), so hostname-vs-resolved-IP/case differences cannot arise between the two. Remaining mismatch modes are truncation: current/target IP are capped at 63 chars while `parse_connecting_line` rejects a logged token of `n >= 64`, so a >63-char hostname makes every comparison fail and history silently empty; an `ip` containing ` at port ` would likewise break tokenisation. Room-code connects set port 0 (`network.c:2408-2409`) and are already rejected by request_load. Negative port is also accepted by request (only `== 0` rejected).
- How to test: Connect by >63-char hostname and by IPv6 literal; check whether history loads.
- Suggested fix: Canonicalize both sides the same way (store the exact string logged at connect time as the history key), validate port 1..65535.

### [S6] Windows portability of the `_WIN32` branch is doubtful — Severity: Low; Category: portability (suspected)
- Location: lines 6, 140-144, 244, 252, 258, 327, 362.
- Evidence: `pthread.h`, `__atomic_store_n/__atomic_load_n`, and `localtime_s(&tm_buf, &t)` coexist; `ftell` returns 32-bit `long` on Windows.
- Why suspected: MSVC has no pthread/`__atomic` builtins; MinGW variants differ on `localtime_s` availability/signature; >2GB logs break `ftell` offsets on Windows. Which toolchain is supported was not verified.
- How to test: Build with the project's Windows toolchain; scan a >2GB log there.
- Suggested fix: Use the project's portability layer for threads/atomics/time, and `ftello`/`_ftelli64` with `off_t`/`int64_t` offsets.

### [S7] Count/capacity integer overflow is theoretically reachable only at absurd sizes — Severity: Low; Category: overflow (suspected)
- Location: lines 46-48, 61-62, 257, 298.
- Evidence: `int nc = s->cap ? s->cap * 2 : 64;`, `int total = dst->count + add->count;`, `produced++` as `int`.
- Why suspected: Signed overflow needs ~2^30 lines (~290GB of structs), so allocation failure (F4) will occur first on 64-bit; on 32-bit, `nc * sizeof(*nl)` size_t wraparound is conceivable only if a near-address-space allocation previously succeeded. Not practically triggerable, but cheap to guard.
- How to test: Unit-test push/prepend with fabricated counts near INT_MAX under UBSan (no real allocation).
- Suggested fix: Check `cap > INT_MAX/2`, `total` overflow, and a hard line cap (F5) before realloc.

### [S8] `public_version` wrap can alias a reader's cached version — Severity: Low; Category: wraparound (suspected)
- Location: lines 25, 81, 116-121, 369.
- Evidence: `static unsigned int public_version`; incremented on reset and every poll completion, including empty batches (F9).
- Why suspected: After 2^32 increments a caching reader comparing equality could miss a change. Requires billions of loads/resets in one process lifetime; negligible unless version is bumped per frame somewhere (it is not in this file).
- How to test: Code inspection only; optionally seed version near UINT_MAX in a test build.
- Suggested fix: Use `uint64_t` for the version counter.


### [S9] Offset advances past today, so a later same-day reconnect makes the earlier session unreachable — Severity: Medium; Category: state (suspected)
- Location: lines 316-322, 370; reset sites `chatlog.c:1827`, `main.c:2331`; ring clear `network.c:2239`.
- Evidence: Any scan of today — produced, zero, or the F2 pseudo-1 — moves `next_day_offset` to at least 1 (further if older days were scanned in the same load). Disconnect clears the session log via `chat_clear(0)`.
- Why suspected: Connect in the morning, load previous chat (today scanned, offset advances), disconnect/reconnect to the same server in the afternoon: the morning session is no longer in the ring, and further loads start at yesterday, so it is in neither place until a reset. Whether this bites depends on how often `hud_chatlog_init` (the only non-shutdown reset site) runs — per chatlog activation would mitigate it on reopen; once at startup would not. Currently masked by F12.
- How to test: After fixing F12: load history, reconnect to the same server, load again without reopening chatlog and check the earlier session is present; repeat with reopening.
- Suggested fix: Don't advance past today until the day/session boundary is closed, or rescan today's segment before the new cutoff and insert (not prepend) it in order; simplest robust option is reset+reload on disconnect/connect.

## Gameplay / physics / feel risks
No gameplay/physics code. Feel risks are UI-only: history feature dead (F12), gaps/duplicates and wrong session separators (F1-F3, S9), spurious loading cycles (F2, F9), and frame hitches/freezes from unbounded scanning, prepend copying, and reset's join (F5).

## Suggestions (not bugs)
1. Log a stable chat category (e.g. `[chat]`) instead of inferring `main.c:N` from a join phrase — removes F2/S3 heuristics entirely; medium effort, needs log-format compatibility for old files (keep heuristic as fallback).
2. Keep geometric spare capacity in `hist_state_prepend` (don't set `cap = total`) or store per-day batches in a list — avoids O(n²) copying across 30 batches; low effort/risk.
3. Don't bump `public_version` when a poll prepended 0 lines and nothing else changed — avoids full reader rebuilds on empty cycles; low effort.
4. Add `log_error`/debug diagnostics for no-tag files, target mismatch (log both identities), and I/O errors — currently every failure mode is silent and indistinguishable from “no history”; low effort.
5. Batch reader access (e.g. expose count+array snapshot under a documented lifetime, or a `for_each` callback) instead of per-line locked `chathistory_get` calls from the renderer; low-medium effort, reduces mutex traffic on large histories.

## Cross-file checks
Grep-only snippets (no whole files read), used to judge contracts in this file:
- `chathistory.h:13-18` — `raw[256]`, `when`, `is_session_start` (struct size/truncation, F5/F10); `chathistory.h:22-40` — reset/request/poll/get/version declarations and “call poll each frame” (S1).
- `chatlog.c:1000,1021` version caching, `1039` `chathistory_get` use, `1827` reset call, `1844` poll call, `2014-2015` can-load guard, `2038` request call — call sites only; threading/reset timing not verified (S1, S2, S4).
- `main.c:2331` — reset at shutdown with join comment (F5).
- `network.h:111-112`, `network.c:94-95` — `network_current_ip[64]`, port type (S5); `network.c:2281-2283` and `2408-2409` — current IP/port writers, including a `code` value with port 0 (S5); `network.c:2323` — exact `Connecting to %s at port %i` log format; `network.c:157,175` — join message format confirming the marker substrings exist despite color codes.

- `main.c:2723-2731` — log writer opens `logs/%Y-%m-%d.log` once at startup, `log_set_fp` (F12, F1); `log.c:143-144` — header grammar `%Y-%m-%d %H:%M:%S %-5s file:line: ` (F3), `log.c:69-70` only `L.fp` assignment, no rotation (F1).
- `main.c:244,262,298` — `chat_add` two `log_info` sites, segment loop vs overflow tail (S3); `network.c:2239` `chat_clear(0)` on disconnect and `2323-2344` connecting-log/disconnect/attempt order (S4); `chatlog.c:1793,2479-2480` `hud_chatlog_init` in `struct hud` (S2, S9).

## Coverage statement
Read all of `src/chathistory.c`, lines 1-375 (375 lines, 11106 bytes), in one numbered pass; block table tiles 1-EOF with no gaps. Cross-file evidence was grep snippets only, as listed above. Could NOT verify: caller threading (S1), how often `hud_chatlog_init` runs and thus reset-on-activation vs once (S2, S9), chat line-length limits (F3/F10 trigger rates), whether >63-char hostnames occur (S5), supported Windows toolchain (S6), and runtime behavior under OOM/huge logs (F4/F5) — no build or runtime test was performed.

## Verification pass 1
- Source lines re-read: 375; findings checked: 19 (F1-F11, S1-S8); corrections: 8 — (1) header role/verdict and coverage-table tags updated for F12/S9; (2) F1 rewritten for the actual no-rotation startup-date log writer, removing the stale-`next_is_session_start`/converse-duplication sub-claims; (3) F3 tag-spoofing softened (header tag is first `main.c:` in a chat line) and real header grammar `log.c:144` cited; (4) F8 directory/FIFO `fopen` consequences added; (5) S2 reset-site evidence strengthened (only `hud_chatlog_init` + shutdown); (6) S3 second `chat_add` `log_info` tail tag `main.c:298` added; (7) S5 corrected — same `ip` flows to log and `network_current_ip`, only >63-char truncation/tokenisation remains; (8) cross-file checks, coverage statement, and gameplay section updated accordingly.
- False positives removed/downgraded: 2 — F1's stale-flag and converse-dedup sub-claims removed (core per-file-state bug kept, effect corrected); S4's ring-duplicate hypothesis downgraded/narrowed to failed-attempt cutoff (disconnect clears session log, `network.c:2239`).
- Missed findings added: 2 — F12 (High, reader `MM-DD-YYYY` vs writer `YYYY-MM-DD` filename mismatch, history never loads) and S9 (offset advances past today; earlier same-day session unreachable after reconnect, pending HUD-init frequency).
- Coverage fixes: none needed — block table already tiles 1-375 contiguously; only finding-ID tags in three rows updated.
- Remaining unverified: HUD init call frequency (S2/S9), caller threading (S1), Windows toolchain (S6), runtime/OOM behavior; no build or runtime test performed. F1-F11/S3/S9 are currently masked by F12 and were judged as latent once the filename format is fixed.
