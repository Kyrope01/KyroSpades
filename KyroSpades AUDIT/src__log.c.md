# Audit: src/log.c
- Lines/bytes: 157 lines, 4186 bytes.
- Role: Vendored rxi `log.c` (2017, MIT header lines 2-22) with local modifications: a pthread mutex, per-message `fflush` of the log file, and a Win32 console-color path. It provides level filtering, timestamped/colored output to `stderr`, and optional plain output to a caller-owned `FILE*`. All game logging macros (`log_trace`..`log_fatal`, ~490 call sites) funnel through `log_log`.
- Overall risk verdict: **Low–Medium.** No critical/high bug reachable through the in-tree macros. The real defects are incomplete thread-safety (`localtime` and the setters race despite the mutex), an unchecked level index, a Windows color path that reads uninitialized state when console queries fail, and two declared-but-undefined setters (`log_set_udata`/`log_set_lock`, F8). Everything else is robustness, portability, or hot-path cost.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-22 | Blank line + license | rxi MIT copyright | OK (vendored) |
| 23-35 | Includes | pthread/stdarg/stdio/stdlib/string/time, `log.h`, `windows.h` under `WIN32` | S4, Suggestions |
| 36-43 | Global state | `pthread_mutex_t m` (non-static), static `L{fp,level,quiet}` zero-initialized | F3, F5 |
| 44-59 | Level tables | 6 names; Win32 `WORD` colors or ANSI colors under `LOG_USE_COLOR` | F1 |
| 60-67 | `lock`/`unlock` | Thin pthread mutex wrappers, return values ignored | OK-ish; S3 |
| 68-79 | `log_set_fp/level/quiet` | Plain stores, no locking/validation (quiet normalized) | F1, F3, F8, S2 |
| 80-90 | `log_log` entry | Level filter, `time`/`localtime` **before** lock, then lock | F2, F3 |
| 91-137 | stderr branch | Timestamp, optional color header (Win32/ANSI), `vfprintf` body, newline | F1, F4, F6, S5 |
| 138-153 | File branch | Datetime header, `vfprintf`, newline, `fflush` every message | F1, S1, S2 |
| 154-157 | Unlock + end | Single unlock, no early return between lock/unlock | OK |

Positives verified while reading: `va_list` is correctly re-`va_start`ed for the second sink (133-135, 145-147) rather than reused exhausted; there is no return path between `lock()` (90) and `unlock()` (156); timestamp buffers are correctly sized (`"%H:%M:%S"` = 8+NUL in `buf[16]`, `"%Y-%m-%d %H:%M:%S"` = 19+NUL in `buf[32]`, and `buf[strftime(...)]='\0'` is safe because `strftime` returns 0 or < size); the Win32 manual padding (115-119) correctly reproduces `"%-5s "`; the file sink gets no color codes.

## Confirmed bugs

### [F1] Unchecked `level` indexes `level_names`/`level_colors` out of bounds — Severity: Low; Category: memory safety / input validation; Location: lines 73-75, 81-83, 112-115, 128, 131, 144
Evidence: `void log_set_level(int level) { L.level = level; }` and `fprintf(stderr, "%s %-5s %s:%d: ", buf, level_names[level], file, line);` with tables of exactly 6 entries (45-47, 51-57). The only filter is `if(level < L.level) return;`.
Why wrong: `log_log(6, ...)` or `log_log(-1, ...)` (the latter passes whenever `L.level <= -1`, itself settable via `log_set_level(-1)`) reads past/before both tables; the resulting garbage `char*` is passed to `%s`/`strlen` (115), i.e. likely crash or memory disclosure into the log. Same absence of guards for `file==NULL`/`fmt==NULL` (`%s`/`vfprintf` UB; MSVC CRT crashes where glibc prints `(null)`).
Trigger/specific case: any direct `log_log` call with a sink enabled (default `quiet=0`, or `L.fp` set; quiet with no file reads neither table), or a future level added to the `log.h` enum (line 26: `LOG_TRACE..LOG_FATAL` = 0..5) without updating both tables here. In-tree macros (log.h:28-33) only ever pass 0..5 and the only `log_set_level` calls pass `LOG_INFO`/`LOG_TRACE` (main.c:2721, 2819), which is why this is Low, not higher.
In-game/runtime effect: none today; a latent crash the first time levels are extended or the public API is called directly with a computed level.
Suggested fix: at `log_log` entry, `if (level < LOG_TRACE || level > LOG_FATAL || !file || !fmt) return;` and clamp in `log_set_level`. Add a `_Static_assert` tying table size to `LOG_FATAL+1`.

### [F2] `localtime` called outside the lock: data race + unchecked NULL — Severity: Medium; Category: concurrency / crash; Location: lines 86-90, used 96, 143
Evidence: `time_t t = time(NULL); struct tm* lt = localtime(&t);` then `/* Acquire lock */ lock();`, with `strftime(buf, sizeof(buf), "%H:%M:%S", lt)` inside.
Why wrong: POSIX `localtime` returns a pointer to a shared static `struct tm` and is not thread-safe. The mutex at line 90 therefore does not protect the one piece of shared state most likely to be contended: two threads logging concurrently (this logger is used from chunk-worker and network-adjacent code, e.g. chunk.c, discord_ipc.c call sites) race on writing/reading that struct — technically UB, in practice torn/wrong timestamps, and any other `localtime` user in the process races too. Separately, `localtime` may return NULL (unrepresentable time); `strftime(..., NULL)` then dereferences NULL. A side effect of taking the time pre-lock: a thread blocked on the mutex writes an older timestamp after a newer one, so log timestamps can go backwards relative to line order.
Trigger/specific case: simultaneous log calls from two threads; ThreadSanitizer flags it immediately.
In-game/runtime effect: garbled/non-monotonic timestamps exactly when diagnosing multithreaded issues; rare crash on NULL.
Suggested fix: use `localtime_r(&t, &tm_buf)` (or `localtime_s` on Windows) into a stack `struct tm`, check its return, and take the time after acquiring the lock if monotonic order matters more than call-time stamps.

### [F3] Setters and the level pre-check are unsynchronized — Severity: Low; Category: concurrency; Location: lines 69-79, 82
Evidence: `log_set_fp`/`log_set_level`/`log_set_quiet` are bare stores (`L.fp = fp;` etc.); `log_log` reads `L.level` at line 82 before `lock()`, while `L.quiet`/`L.fp` are read under the lock (93, 140).
Why wrong: the API presents a mutex-protected logger but configuration is not protected. A setter racing a log call is a data race (UB); `log_set_fp` racing the file branch can make line 140 test one `FILE*` and lines 144-152 use another — including `NULL` if `log_set_fp(NULL)` lands between the test and the `fprintf(L.fp, ...)` calls, i.e. a NULL-stream crash — and if the caller then closes the old stream, that becomes use-after-close (see S2). The unlocked level read is a benign TOCTOU in isolation.
Trigger/specific case: reconfiguring level/quiet/file at runtime (e.g. a console command or config reload) while worker threads log. In-tree, all three setter calls are in main.c (2721, 2731, 2819) and appear to be startup-time, hence Low.
In-game/runtime effect: none if setters remain startup-only; torn config or crash if that ever changes.
Suggested fix: take `lock()` in each setter; keep the unlocked fast-path level read only if `L.level` becomes `_Atomic int`, otherwise move the check inside the lock.

### [F4] Win32 color path: wrong handle + uninitialized `saved_attributes` on failure — Severity: Low; Category: uninitialized read / platform; Location: lines 100-124
Evidence: `HANDLE hConsole = GetStdHandle(STD_OUTPUT_HANDLE);` while all output goes to `stderr` (111-121); `GetConsoleScreenBufferInfo(hConsole, &consoleInfo); saved_attributes = consoleInfo.wAttributes;` with the return value ignored, later `SetConsoleTextAttribute(hConsole, saved_attributes);` (124).
Why wrong: (a) If stdout is redirected to a file/pipe (common when launched from a wrapper/IDE) `GetConsoleScreenBufferInfo` fails, `consoleInfo` is never written, and line 105/124 read and use uninitialized stack — UB, and the "restore" can set a random attribute. `GetStdHandle` can also return `NULL`/`INVALID_HANDLE_VALUE`, likewise unchecked. (b) Even on success it recolors the **stdout** console while writing to **stderr**: with the streams split, colors are applied to the wrong target (no color on the log, or stdout's colors disturbed during the header).
Trigger/specific case: Windows build (CMakeLists.txt:344 defines `LOG_USE_COLOR` for the target) with stdout redirected, or stderr redirected while stdout is a console.
In-game/runtime effect: usually benign (API calls fail harmlessly), but it is a genuine uninitialized read and produces missing/wrong console colors; a debug CRT/sanitizer build can fault on it.
Suggested fix: use `STD_ERROR_HANDLE`; check `hConsole` validity and `GetConsoleScreenBufferInfo`'s return, defaulting `saved_attributes = 7` and skipping color entirely on failure.

### [F5] Mutex `m` is a non-static global with a one-letter name — Severity: Low; Category: linkage / encapsulation; Location: line 37
Evidence: `pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;` (contrast `static struct {...} L;` at 39-43).
Why wrong: exports a symbol named `m` from this TU. Any other TU (or vendored lib) defining a global `m` causes a duplicate-symbol link error; conversely any TU can `extern pthread_mutex_t m;` and lock it, deadlocking all logging. Cross-file grep found exactly one `pthread_mutex_t m` definition in-tree, so no collision today.
Trigger/specific case: adding a file/library with a global `m`.
In-game/runtime effect: link failure at build time, or a mysterious total logging deadlock.
Suggested fix: `static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;` (or rename `log_mutex` and make it static).

### [F6] ANSI color emitted unconditionally when `LOG_USE_COLOR` — Severity: Low; Category: output correctness; Location: lines 126-128, CMakeLists.txt:344
Evidence: the non-Win32 branch always emits `"\x1b[94m"`-style codes and `\x1b[0m`; there is no `isatty(STDERR_FILENO)`, `TERM`, or `NO_COLOR` check anywhere in the file, and the build defines `LOG_USE_COLOR` unconditionally.
Why wrong: redirecting stderr to a file/pipe/CI log embeds raw ESC sequences around every level and file:line, polluting the very logs used for bug reports.
Trigger/specific case: `./game 2>log.txt` on Linux/macOS.
In-game/runtime effect: unreadable/grep-hostile captured logs; no gameplay impact.
Suggested fix: compute once (lazily, under the lock) `color_enabled = isatty(fileno(stderr)) && !getenv("NO_COLOR")`; fall back to the plain format at line 131.


### [F8] `log_set_udata`/`log_set_lock` declared in log.h but never defined — Severity: Low; Category: API contract / linkage; Location: log.h:35-36, absent from log.c (setters at 69-79 define only fp/level/quiet)
Evidence: `void log_set_udata(void *udata);` and `void log_set_lock(log_LockFn fn);` (with the `log_LockFn` typedef at log.h:24); a tree-wide grep finds exactly those 2 hits — no definition and no caller in-tree. Locking here is hardwired to the pthread mutex at lines 37/61-67.
Why wrong: the public header promises the upstream rxi custom-lock/udata API, but any TU that calls either function fails to link with an undefined reference, and a reader reasonably assuming `log_set_lock` is how thread-safety is configured is misled.
Trigger/specific case: calling `log_set_lock(...)` or `log_set_udata(...)` from any file including log.h.
In-game/runtime effect: none today (no caller); a build-time link failure the first time the declared API is used.
Suggested fix: either delete the two declarations (and the typedef) from log.h, or implement them (store udata; route `lock`/`unlock` through the callback with the pthread mutex as default).

## Suspected issues / needs runtime test

### [S1] Per-message lock + up to ~7 `fprintf` + `fflush` on the calling thread — Severity: Low (suspected Medium under trace); Category: hot-path performance; Location: lines 90-152
Evidence: whole message formatted under the global mutex; file branch ends `fflush(L.fp);` (152, deliberate per comment 149-151); even a fully suppressed-by-quiet/no-file message still does `time`/`localtime`/lock.
Why suspected: with `LOG_TRACE` enabled (main.c:2819 sets it, presumably a debug flag) and call sites in per-packet/per-chunk code (sampled: discord_ipc.c:237, chunk.c), a slow/full disk or a blocked stderr pipe stalls whichever thread logs — including the main thread — and serializes all other loggers behind it. Filtered-out levels are cheap here, but macro arguments are still evaluated at call sites (log.h:28-33 has no level guard).
How to test: enable trace + log file, profile frame time with disk throttling / stderr to a full pipe; count log calls per frame.
Suggested fix: keep `fflush` only for `>= LOG_WARN` (or make it configurable), format the header into one stack buffer with a single `fwrite`, and add a level pre-check inside the macros.

### [S2] `L.fp` ownership/lifetime contract is undocumented — dangling `FILE*` risk — Severity: Low; Category: UAF (conditional); Location: lines 40, 69-71, 140-152
Evidence: pointer stored verbatim, never cleared/closed by this file; no comment states the caller must `log_set_fp(NULL)` before `fclose`.
Why suspected: if the owner closes the log file (shutdown, rotation, reopen-on-config-change) without clearing, every subsequent log writes through a freed `FILE*`. The single in-tree `log_set_fp(logfp)` (main.c:2731) suggests set-once usage, so this may never trigger.
How to test: grep/audit the `logfp` lifecycle in main.c (outside this file's cross-check budget to read fully); ASAN build with a close-then-log sequence.
Suggested fix: document ownership in log.h; optionally `fflush` the old stream inside `log_set_fp` when replacing it.

### [S3] Non-recursive lock held across stdio: re-entrancy/signal/fork deadlock — Severity: Low; Category: deadlock (conditional); Location: lines 37, 90-156
Evidence: default (non-recursive) mutex held while `vfprintf` runs, which may allocate; common.h:206 shows an allocation-failure path that calls `log_fatal`.
Why suspected: if allocation inside `vfprintf` ever routes through a logging failure handler, or a signal handler/crash handler logs while the interrupted thread holds the lock, or the process forks with the lock held, logging deadlocks — worst case during crash reporting. No evidence in-tree that any of these paths exist today.
How to test: inspect the allocator-failure macro and any signal handlers for log calls; try `log_*` from a SIGSEGV handler in a test build.
Suggested fix: document "not signal-safe, not re-entrant"; if crash logging is wanted, add a lock-free emergency path to fd 2.

### [S4] Portability: `WIN32` vs `_WIN32`, unconditional `pthread.h` — Severity: Low; Category: portability; Location: lines 24, 33-35, 50, 99
Evidence: `#include <pthread.h>` unconditionally; Windows branches keyed on `WIN32`, which MSVC does not predefine (it defines `_WIN32`; `WIN32` typically comes from project settings/MinGW).
Why suspected: the current toolchain evidently supplies both pthread and `WIN32` (otherwise this would not build/link as-is), but an MSVC-native build would fail on `pthread.h`, and a build defining neither would silently take the ANSI branch on Windows consoles that may not interpret it. `windows.h` is also included without `WIN32_LEAN_AND_MEAN`/`NOMINMAX`, importing macros (e.g. `ERROR`) into this TU.
How to test: check the Windows toolchain's predefined macros / try an MSVC configure.
Suggested fix: key on `_WIN32`, define `WIN32_LEAN_AND_MEAN` before `windows.h`, and guard the pthread dependency explicitly.

### [S5] Untrusted strings reach the terminal unsanitized (escape/log injection) — Severity: Low; Category: security (diagnostic); Location: lines 133-136, 145-148
Evidence: message body is `vfprintf` verbatim; sampled call sites log network-derived data, e.g. discord_ipc.c:237 `log_trace("Discord RPC: reply: %.*s", ...)` and client_key.c:249 logs `current_address` at INFO.
Why suspected: embedded `\n` forges extra log lines; embedded ESC/OSC sequences act on the developer's terminal (clear screen, set title, hyperlinks) when stderr is a TTY, and persist in the log file to fire later when it is `cat`ed. The logger offers no sanitization and callers sampled don't sanitize either.
How to test: connect to a server/Discord payload containing `\x1b[2J` or a fake `12:00:00 FATAL` line and observe console + log file.
Suggested fix: optionally strip/escape control chars other than `\t` in a sanitizing variant for untrusted strings; at minimum document that callers must not log raw wire data at INFO+.

## Gameplay / physics / feel risks
No direct gameplay/physics logic in this file. The only feel-relevant risk is S1: synchronous, mutex-serialized, `fflush`-per-message logging can hitch a frame (main thread logging while a worker holds the lock through slow I/O), most plausibly with trace enabled. F6 and Suggestion 7 affect only readability of diagnostics. `log_fatal` notably does **not** terminate the process (81-157 has no `abort`/`exit`) — that matches upstream rxi semantics, so it is not counted as a bug here, but any caller assuming FATAL is terminal (e.g. chunk.c:171 "Could not allocate chunk queues") would continue in a broken state; verifying those callers is out of this file's scope.

## Suggestions (not bugs)
1. Add `__attribute__((format(printf, 4, 5)))` to the `log_log` declaration in log.h — compile-time checking of all ~490 call sites' format/arg agreement; the single highest-value change for this subsystem. Low effort/risk.
2. Default level is `LOG_TRACE` (zero-initialized `L`, line 43) until main.c:2721 raises it; defaulting `L.level = LOG_INFO` avoids verbose/expensive early-startup tracing if anything logs before setup. One-line, tiny behavior change.
3. Check/ignore deliberately: `fprintf`/`vfprintf`/`fflush`/`pthread_mutex_*` returns are all discarded (62, 66, 111-152). At minimum, on repeated file-write failure set `L.fp = NULL` (under lock) so a full disk doesn't add an `fflush` syscall to every message forever.
4. Drop unused includes (`stdlib.h` entirely; `string.h` only needed for Win32 `strlen` at 115, which could use the known name lengths) and define `WIN32_LEAN_AND_MEAN`. Cosmetic build hygiene.
5. Emit the header with one `fprintf` on the Win32 path too (build the padded level name into a small buffer) to cut syscalls/interleaving windows; note other code writing directly to stderr can still interleave mid-line since only log-vs-log is serialized.
6. Consider a monotonic elapsed-time or date in the stderr header (currently time-of-day only, line 96) to make long sessions/cross-midnight logs unambiguous. Purely additive.
7. Win32 color table (51-53) `{10, 11, 10, 6, 12, 12}` does not distinguish TRACE from INFO or ERROR from FATAL, unlike the ANSI table (55-57); e.g. `{9, 11, 10, 14, 12, 13}` would mirror the ANSI hues. Cosmetic only — not a bug.

## Cross-file checks
Batched greps over `/mnt/data/game_src_audit/src` (re-checked counts: `log_trace..log_fatal` 495 name hits including the 6 macro definitions, i.e. ~490 call sites; `log_set_*` 11 = 3 definitions + 5 declarations + 3 calls; `pthread_mutex_t m` 1; `log_set_udata`/`log_set_lock` 2, both declarations). Snippets actually consulted:
- `log.h:26` enum `LOG_TRACE..LOG_FATAL` (=0..5) — bounds for F1/table sizes.
- `log.h:28-33` macros pass fixed levels + `__FILENAME__`/`__LINE__` — why F1 is Low; argument-evaluation point in S1.
- `log.h:35-41` setter/`log_log` declarations — public API surface for F1/F3; lines 35-36 (`log_set_udata`/`log_set_lock`) have no definition anywhere in-tree (F8).
- `main.c:2721` `log_set_level(LOG_INFO)`, `main.c:2731` `log_set_fp(logfp)`, `main.c:2819` `log_set_level(LOG_TRACE)` — the only three setter calls in-tree, all in main.c; valid level values; context/timing not read.
- `CMakeLists.txt:344` `target_compile_definitions(${KS_TARGET} PRIVATE LOG_USE_COLOR)` — color path is live in builds (F4, F6).
- Sampled callers (first 70 non-header hits): chunk.c:171/179/184/188, discord_ipc.c:223-277, client_key.c:47-249, demo.c, config.c, common.h:206 — used only to establish multithreaded/network-adjacent usage (F2), wire-data logging (S5), and alloc-failure logging (S3). Format-string correctness of all ~490 sites was **not** audited.
- Arithmetic checks batched in the same call: name lengths {5,5,4,4,5,5}; buffer needs 9 and 20 bytes vs 16/32 provided.

## Coverage statement
Read every line of `src/log.c`, 1-157 (157 lines, 4186 bytes), in one numbered dump; block table tiles 1-157 contiguously with no gaps. Cross-file verification was limited to the batched greps described above — no other file was read in full. Could NOT verify: Windows compilation/runtime behavior (F4/S4/Suggestion 7 are code-reading conclusions; whether `WIN32` is defined by the actual toolchain is unconfirmed), the thread/timing context of the main.c setter calls (F3/S2), the `logfp` open/close lifecycle (S2), format-string safety of all ~490 call sites, and actual frame-time cost of logging (S1 needs profiling).

## Verification pass 1
- Source lines re-read: 157; findings checked: 12 (F1-F7, S1-S5); corrections: (1) F7 removed from Confirmed and moved to Suggestion 7 (duplicate Win32 colors are a cosmetic/design choice, not a bug), with coverage-table and gameplay references updated; (2) F4 severity Medium -> Low (uninitialized `WORD` passed by value to `SetConsoleTextAttribute` is UB but in practice only a wrong color, as the finding itself states); (3) missed F8 added (below), with header verdict and coverage row updated; (4) counts corrected: 496 macro hits -> 495 name hits incl. 6 macro definitions (~490 call sites), `log_set_*` 9 -> 11, unverifiable 566 total dropped; (5) F1 trigger qualified: tables are only read when a sink is enabled (default quiet=0 or fp set); (6) F3 consequence sharpened: a racing `log_set_fp(NULL)` between the line-140 test and lines 144-152 is a NULL-stream crash.
- False positives removed/downgraded: F7 (confirmed -> Suggestion 7); F4 severity downgraded Medium -> Low. No other finding disproved: F1/F2/F3/F5/F6 and S1-S5 re-verified against source (incl. `localtime` other users chatlog.c/demo.c/main.c/recorder.c strengthening F2, and CMakeLists.txt:344 defining `LOG_USE_COLOR` unconditionally, supporting F6).
- Missed findings added: F8 — `log_set_udata`/`log_set_lock` declared at log.h:35-36 with no definition or caller anywhere in-tree (2 grep hits, both declarations).
- Coverage fixes: none to ranges — table already tiles 1-157 contiguously and block names match; only finding IDs in rows 44-59 and 68-79 updated per (1)/(3).
- Remaining unverified: Windows compilation/runtime (F4/S4, whether the toolchain defines `WIN32`), timing/thread context of the main.c setter calls (F3/S2), `logfp` lifecycle (S2), format-string safety of the ~490 call sites, and logging frame-time cost (S1).
