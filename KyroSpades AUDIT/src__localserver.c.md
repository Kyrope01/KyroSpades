# Audit: src/localserver.c

- Lines/bytes: 385 lines, 10300 bytes.
- Role: Starts/stops the bundled `ngspades-server` as a child process for singleplayer and friends-by-room-code matches: finds the binary, picks a UDP port pair, builds argv/env, forks/execs, polls the child's log for readiness, and exposes port/code/error state to the HUD. Without `KS_LOCAL_SERVER` it is a stub that always reports unavailable. All state is in file-scope globals; the header contract is main-thread, poll-every-frame-while-starting.
- Overall risk verdict: **Medium.** No memory-corruption bugs found in normal paths (argv sizing, bot clamping, and log-scan carry logic check out), but there is a real binary-planting vector (CWD preferred over the install dir), CWD-relative data/log paths that break or hang startup from a read-only working directory, a UI-blocking stop, orphaned servers on crash, and the room code exposed in argv and logs.

## Block-by-block coverage

| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1–18 | License header | GPL notice | OK |
| 19–24 | Common includes | stdio/stdlib/string + `localserver.h` | OK |
| 25–39 | Stub build (`#ifndef KS_LOCAL_SERVER`) | All API calls report unavailable/stopped/empty | OK; `next_code` returns `""`, gated by `available()` in HUD |
| 40–61 | POSIX includes | errno/time/fcntl/signal/unistd/sockets/wait, macOS dyld, `ngnet/p2p.h`, `file.h`, `log.h` | OK on Linux/macOS; S10 (other desktop Unix has no exe-dir lookup) |
| 62–75 | Constants + globals | First port 32887, 100 tries, 90 s timeout, log path; pid/state/port/code/error/root/binary/start-time/atexit flag | F9 (stale fields), S8 (no locking) |
| 76–87 | `ls_now`, `ls_fail` | Monotonic clock; set error + FAILED + log | OK-ish; S6 note on unchecked `clock_gettime` |
| 88–111 | `ls_executable_dir` | macOS `_NSGetExecutablePath`, Linux `/proc/self/exe`, strip basename | F7 (silent truncation; exe in `/` yields empty), S10 |
| 112–140 | `ls_find`, `localserver_available` | Try `server/` in CWD, then `<exe_dir>/server`; `access(X_OK)`, `realpath` into globals | F1, F6, F7, F10 |
| 141–162 | `ls_port_free`, `ls_atexit` | Probe UDP bind on port and port+1; atexit calls stop | S4 (TOCTOU, IPv4/UDP only) |
| 163–278 | `localserver_start` | Preserve code, stop old, find binary, scan ports, mkdir data, clamp bots, build argv (max 19 + NULL in `argv[24]` — verified), log, unlink log, fork, redirect std fds, set password env, `execv`, record pid/state, register atexit | F1–F5, F7–F9, F11, S2, S3, S7 |
| 279–299 | `ls_log_has` | Re-read whole log, `strstr` with cross-chunk carry (carry math correct for text length > 1) | F6, S9 (NUL/false-positive) |
| 300–328 | `localserver_poll` | READY: reap-check; STARTING: reap-check, log scan, 90 s timeout → stop + fail | F3 (timeout path blocks), F6, S5, S9 |
| 329–351 | `localserver_stop` | SIGTERM, poll-wait up to 3 s, SIGKILL + blocking wait, clear pid/code | F3, F9, S5, S6 |
| 352–383 | Accessors, `localserver_next_code`, `forget_code`, `error` | running/port/code getters; generate+reformat p2p code; conditional forget; error string | F9, S1 |
| 384–385 | `#endif` | End of real implementation | OK |

## Confirmed bugs

### [F1] Server binary is searched in the CWD before the install dir — binary planting / wrong binary — Severity: High; Category: security/logic; Location: lines 115–121, 211, 262–267
Evidence: `snprintf(candidates[count++], ..., "server");` is candidate 0; `<exe_dir>/server` is only candidate 1. The header (localserver.h:44) promises "the binary found next to the game".
Why wrong: The first `server/ngspades-server` that is executable wins and is `execv`'d with the game's full environment plus `SP_JOIN_PASSWORD` (line 263). CWD is attacker-influencable in a way the install dir is not.
Trigger: User launches the game from a directory they don't fully control (e.g. `cd ~/Downloads/map-pack && /opt/kyrospades/KyroSpades`, or a shortcut/archive-extract folder) containing a planted `server/ngspades-server`; clicking Singleplayer executes it. Even benignly, a stale dev `server/` in CWD silently shadows the shipped server (version skew, cryptic protocol failures).
Effect: Arbitrary code execution as the user; disclosure of the room password to the planted binary.
Suggested fix: Search `<exe_dir>/server` first; drop the CWD candidate in release builds (or gate it behind a dev env var). If CWD must stay for dev, require it to also contain `Resources/` and log the resolved absolute path at warning level when it isn't under the exe dir.

### [F2] Data/log paths are CWD-relative and mkdir/open failures are ignored — startup breaks or 90 s-hangs from a read-only CWD — Severity: Medium; Category: logic/error-handling; Location: lines 65, 188–189, 204–207, 241–243, 251–256, 320–326
Evidence: `mkdir("server-data", 0755);` and `mkdir("logs", 0755);` return values discarded; `data_s` is `"<cwd>/server-data"`; if `getcwd` fails, `cwd[0]=0` makes `data_s` literally `"/server-data"`. In the child, if `open(LS_LOG,...)` fails the server just inherits the game's stdout/stderr.
Why wrong: `ls_find` goes out of its way to locate the binary relative to the executable (because CWD may not be the game dir), but data and logs still assume a writable CWD. Readiness is detected only via the log file, so a log-open failure means a healthy server is never seen as ready. Conversely, `unlink(LS_LOG)` (line 243) is also unchecked: if unlink and the child's truncating open both fail (e.g. read-only `logs/` containing a readable old log), the old log's stale "Server started" line makes poll declare READY for a server that may not be up yet.
Trigger: Launch from `/` or any read-only dir (typical for a Finder-launched macOS app, or a system-wide install run from `$HOME` without write access to a pre-existing root-owned `logs` file, or `logs`/`server-data` existing as regular files). Child runs (or fails on its data dir); `ls_log_has` never matches; after 90 s poll kills it and reports the misleading "took too long to start".
Effect: Singleplayer unusable / 90-second hang then failure, with no actionable error; server data also silently lands in different places depending on launch CWD (non-persistent worlds/settings).
Suggested fix: Anchor `server-data` and `logs` to a known writable base (exe dir if writable, else the platform pref dir the rest of the game uses); check `mkdir`/`open` results and fail fast with the real `strerror`; treat `getcwd` failure as a hard error instead of fabricating `/server-data`.

### [F3] `localserver_stop` blocks the caller up to 3 s (and is called from frame/atexit paths) — Severity: Medium; Category: gameplay/UX jank; Location: lines 330–345; callers hud.c:7033–7034, 9845–9846; also line 167 (start) and 324 (poll timeout)
Evidence: SIGTERM, then `while(ls_now() < until) { waitpid(WNOHANG); usleep(20000); }` with `until = now + 3.0`.
Why wrong: The HUD calls stop from its draw/update path when returning to the menu, and poll's timeout path calls it mid-frame. A server that is slow to die (saving world, hung, or ignoring SIGTERM — see S3) freezes rendering/input for the full 3 s; on quit, atexit adds the same delay. This reads as a hang/crash to players.
Trigger: Leave a match / quit / restart singleplayer while the server takes >~100 ms to exit.
Effect: Multi-second frozen frame; OS "not responding" prompts on some platforms.
Suggested fix: Make stop asynchronous: send SIGTERM, record a deadline, reap in `localserver_poll` (which already runs per frame), escalate to SIGKILL after the deadline; keep a synchronous variant only for atexit, with a shorter grace.

### [F4] Server is orphaned if the game crashes or `_exit`s — Severity: Medium; Category: resource/process lifecycle; Location: lines 245–276 (no parent-death mechanism), 160–162, 273–276
Evidence: Cleanup relies solely on `atexit(ls_atexit)`; no `PR_SET_PDEATHSIG` (Linux), no process-group/kqueue parent watch (macOS). `atexit` return value is also ignored while `ls_atexit_set = true` is set regardless (lines 274–275).
Why wrong: Crash, `kill -9`, or `_exit` paths leave `ngspades-server` running indefinitely, still holding its port pair and — for friends matches — still joinable under the room code/password the player thinks died with the game.
Trigger: Game segfaults during a friends match; friends can keep playing in a server the host believes is gone; next launch picks the next port pair, so orphans accumulate.
Effect: Leaked processes/ports, unexpected persistent network exposure, "port in use" drift across sessions.
Suggested fix: Linux: `prctl(PR_SET_PDEATHSIG, SIGTERM)` in the child before exec (with a getppid re-check for the fork race). macOS: have the server exit on stdin EOF and keep the pipe write-end in the parent, or poll `getppid` in the server. Check `atexit`'s return.

### [F5] Room code is exposed in argv and in the game log — Severity: Medium; Category: security/privacy; Location: lines 228–229, 237–238
Evidence: `argv[n++] = "--join-code"; argv[n++] = ls_code;` and `log_info("Local server: ... room %s", ..., ls_code)`. Contrast the password, which is carefully passed via environment (line 263).
Why wrong: On Linux, `/proc/<pid>/cmdline` is world-readable by default, so any local user/process can read the code that is the room's only credential (password optional). The code also lands in `logs/`, which players routinely paste into bug reports/Discord.
Trigger: Shared/multi-user machine, or user shares a log while the room is live.
Effect: Uninvited joins to a "friends only" room.
Suggested fix: Pass the code via environment like the password (e.g. `SP_JOIN_CODE`), and redact it from `log_info` (log at most that a room is open).

### [F6] Per-frame filesystem work: `available()` re-stats/realpaths, `poll()` re-reads the entire log — Severity: Medium; Category: hot-path performance; Location: lines 138–140, 280–299; header:48 "Call every frame while STARTING"; hud.c:6941 calls `localserver_available()` in menu draw, hud.c:9873 polls while starting
Evidence: `localserver_available` → `ls_find` → `readlink` + `access` + `realpath` (malloc/free) on every call while not running. `ls_log_has` `fopen`s and reads the log from byte 0 on every poll.
Why wrong: Immediate-mode HUD means these run at frame rate. The log can grow large during the 90 s window (map download progress), making poll O(file size) per frame, O(n²) over startup; on slow/network home dirs the menu itself stutters from `realpath` churn.
Trigger: Sit on the main menu (available) or on the starting screen while a big map downloads (poll).
Effect: Frame-time spikes exactly on loading/menu screens; needless syscall/malloc churn.
Suggested fix: Cache the `ls_find` result (invalidate on start failure); in `ls_log_has`, remember the file offset already scanned (reset on start) and only read appended bytes — the carry logic already supports incremental scanning.

### [F7] Path truncation is never checked (exe dir, candidates, root, binary) — Severity: Low; Category: edge-case/buffer; Location: lines 98–100, 115–130
Evidence: `readlink(..., out_size - 1)` then `out[length] = 0` — a path ≥1023 chars is silently truncated and then treated as a real directory; `snprintf(ls_root/ls_binary, ...)` results unchecked, so a >~1000-char install path yields a truncated `--root`/binary path. (`data_s` cannot truncate: `cwd` is capped at 1023 chars and `data_s` is 1100; an over-long CWD instead makes `getcwd` fail, which is F2.)
Trigger: Very deep install path (nested build trees, some CI/sandbox layouts).
Effect: Server "not installed" despite being present, or exec of a wrong/truncated path failing as generic "exited while starting".
Suggested fix: Check `snprintf` return ≥ size and `readlink` return == size-1; treat as not-found with a clear log line, or size buffers to `PATH_MAX` and still check.

### [F8] Child std-fd redirection breaks when fds 0/1/2 start closed, and dup2 failures are ignored — Severity: Low; Category: process/fd handling; Location: lines 251–261
Evidence: `fd = open(LS_LOG,...); dup2(fd,1); dup2(fd,2); close(fd);` — if stdout was closed at launch, `fd == 1`, so `close(fd)` closes the just-installed stdout. Same pattern for `/dev/null` when `nul == 0`.
Trigger: Game launched with stdout (or stdin) closed — daemonized, some launchers/wrappers, `game >&-`.
Effect: Server's stdout closed; the next file/socket the server opens can land on fd 1 and receive stray `printf` output (corruption), or logging silently vanishes so readiness is never detected (compounds F2).
Suggested fix: Only `close(fd)` when `fd > 2`; check `dup2` returns; if log open fails, still redirect to `/dev/null` rather than inheriting the game's terminal.

### [F9] State getters leak stale/inconsistent state — Severity: Low; Category: API contract; Location: lines 173–176 vs 177, 348–351, 357–373, 301–308
Evidence: (a) `localserver_start` failure in `ls_find` returns before `ls_port = 0`, so `localserver_port()` returns the previous match's port; fork failure (lines 245–249) likewise leaves the newly assigned port set while FAILED; `stop` also never clears `ls_port`. (b) `localserver_next_code()` generates a code whenever `ls_code` is empty — including while a non-friends server is READY — after which `localserver_code()` returns it, contradicting the header ("\"\" when the match is not open to friends"); the server was never given that code. (c) Unexpected death (lines 305–307) leaves `ls_code` set, so the next friends match silently reuses the old room code, while timeout-stop (line 324) clears it — inconsistent.
Trigger: (b) any present/future caller that queries `next_code` during a solo match (setup UI is currently the only caller, hud.c:9975, so impact is latent).
Effect: UI can display a room code that doesn't work; stale port if a caller trusts it outside READY.
Suggested fix: Clear `ls_port` at top of start and in stop; make `next_code` refuse (return `""`) while a non-friends server is running, or track `ls_friends` and gate `code()` on it; decide one code-retention policy for death vs timeout.

### [F10] A directory passes the "is the server installed" check — Severity: Low; Category: edge-case; Location: lines 123–125
Evidence: `access(binary, X_OK) == 0` succeeds for a directory (search permission), so `localserver_available()` returns true and start proceeds to an `execv` that fails with EACCES → child `_exit(127)` → generic "exited while starting".
Trigger: Broken/partial install where `server/ngspades-server` is a directory (bad unzip), or a non-regular placeholder.
Effect: Singleplayer button shown, then an unactionable error instead of "not installed".
Suggested fix: `stat` and require `S_ISREG` plus `X_OK`.

### [F11] Password env set/unset failures are ignored in the child — Severity: Low; Category: error-handling/security; Location: lines 262–266
Evidence: `setenv("SP_JOIN_PASSWORD", options->password, 1);` / `unsetenv("SP_JOIN_PASSWORD");` return values discarded, and the child execs regardless.
Why wrong: If `setenv` fails (e.g. ENOMEM under memory pressure), the room opens without the password the UI shows as set. If `unsetenv` fails, an `SP_JOIN_PASSWORD` inherited from the game's own environment stays in force, imposing a password the player never chose.
Trigger: Allocation failure in the forked child at start (rare; the names are constant and valid, so EINVAL does not apply).
Effect: Silently unprotected friends room, or friends locked out by an unknown inherited password.
Suggested fix: Check both returns and `_exit(127)` before exec on failure (poll then reports start failure), or prepare the full `envp` in the parent (see posix_spawn suggestion).

## Suspected issues / needs runtime test

### [S1] `localserver_next_code` trusts `p2p_code_generate/display` output completely — Severity: Medium (suspected); Category: untrusted/external API; Location: lines 365–372
Evidence: `const char* code = p2p_code_generate(); p2p_code_display(code, shown, sizeof shown); snprintf(ls_code, ..., "%.4s-%.4s", shown, shown + 7);` with `shown` uninitialized. The ngnet headers are not in this tree (deps submodule), so the contract couldn't be verified.
Why suspected: If `generate` can return NULL, or `display` can fail/leave `shown` short or unterminated, `shown + 7` reads past the string into uninitialized stack and `ls_code` becomes garbage — friends then can't join with the displayed code, or (rarely) a crash. The whole reformat hard-codes the `"XXXX - XXXX"` layout at fixed offsets.
How to test: Read `deps/ngspades-server/common/ngnet` p2p.h/impl for NULL/failure semantics and exact display format; unit-test with a stub returning short/empty strings under ASan/MSan. Fix regardless: initialize `shown[0]=0`, validate `strlen(shown) == 11` and separator positions before slicing, strip spaces generically instead of fixed offsets.

### [S2] `setenv`/`unsetenv` in the forked child of a multithreaded process — Severity: Medium (suspected); Category: crash/deadlock; Location: lines 250–268
Evidence: Child calls `setenv`/`unsetenv` between `fork` and `execv`. The game runs other threads (channel/recorder/water workers found in tree). POSIX only guarantees async-signal-safe functions in the child of a multithreaded fork; `setenv` may allocate and take locks another thread could hold at fork time.
Trigger: Another thread inside `malloc`/`getenv`/`setenv` at the instant of fork → child deadlocks before exec; parent sees STARTING until the 90 s timeout (F2/F3 compound it).
How to test: Stress start/stop with threads hammering `getenv`; or simply fix by construction — build a full `envp` in the parent and use `execve`, or `posix_spawn` with a prepared environment. That also removes F8-style fd juggling via spawn file actions.

### [S3] Child inherits all fds and signal dispositions/mask — Severity: Low (suspected); Category: process state; Location: lines 245–268
Evidence: No `FD_CLOEXEC` sweep, no `signal(SIGTERM, SIG_DFL)`, no unblocking of signals in the child.
Why suspected: The server keeps the game's sockets/files open (can hold a previous server's port or files against deletion/restart, and keeps them if orphaned per F4). If SDL or a library set SIGTERM to `SIG_IGN` or the calling thread blocks it, the child inherits that and every stop burns the full 3 s then SIGKILLs (no graceful save). No `sigaction`/`signal` use was found in `src/`, so this depends on libraries.
How to test: `ls -l /proc/<server-pid>/fd` during a match; check `SigIgn`/`SigBlk` in `/proc/<pid>/status` for SIGTERM. Fix: close fds > 2 in child (or set CLOEXEC at creation sites), reset SIGTERM/SIGINT to `SIG_DFL`, clear the signal mask before exec.

### [S4] Port probing is racy and IPv4/UDP-only; solo match may be LAN-reachable — Severity: Medium (suspected); Category: network/security; Location: lines 142–158, 178–187, 214
Evidence: `ls_port_free` binds UDP `INADDR_ANY` on port/port+1, closes, and the child binds later (TOCTOU); TCP and IPv6 occupancy aren't probed. Ports are predictable (32887, 32889, …). `--listen` is always passed; `--join-code` only with friends; password only with friends+password.
Why suspected: (a) A squatter (or second game instance) grabbing the port between probe and child bind makes startup fail generically, with no retry on the next pair. (b) If the server binds `0.0.0.0` and accepts direct game-protocol connections, a LAN peer who guesses the predictable port may join a "solo" match, or bypass the room code in friends mode — the header only promises the port is on 127.0.0.1 from the client's perspective. Child bind behaviour isn't in this file/tree.
How to test: `ss -ulnp` while solo and while friends; attempt a direct connect from another LAN host to the game port without code/password. Fix if exposed: pass a bind-address flag (127.0.0.1 when not friends), randomize the starting port, and retry the next port pair if the child exits immediately.

### [S5] `waitpid` errors (ECHILD) are ignored — stuck READY / possible PID-reuse kill — Severity: Low (suspected); Category: process lifecycle; Location: lines 302–319, 332–345
Evidence: Poll only handles `dead == ls_pid`; `r < 0` falls through (STARTING proceeds to log check and can go READY with a dead child). Stop's initial `kill(ls_pid, SIGTERM)` (line 332) is likewise sent before any reap check; it breaks out on `r < 0 && errno != EINTR` but then, since `r != ls_pid`, sends SIGKILL to `ls_pid` anyway.
Why suspected: Only reachable if something else reaps the child first (SIGCHLD handler/`SIG_IGN` in a library; none found in `src/`). Then READY/running stick forever, and stop's SIGTERM/SIGKILL could hit a recycled PID.
How to test: Link a test harness that installs `signal(SIGCHLD, SIG_IGN)` and start/stop. Fix: treat `r < 0 && errno == ECHILD` as "already dead": clear `ls_pid`, set FAILED/STOPPED, and never `kill` after ECHILD.

### [S6] Unbounded final wait and unchecked clock — Severity: Low (suspected); Category: hang; Location: lines 344, 77–81
Evidence: After SIGKILL, `while(waitpid(ls_pid, &status, 0) < 0 && errno == EINTR) {}` blocks forever if the child is in uninterruptible sleep (D state, e.g. hung NFS `server-data`). `ls_now` ignores `clock_gettime` failure, leaving `ts` uninitialized (practically unreachable on Linux/macOS).
How to test: Hard to force D state; code-inspection fix — cap the post-SIGKILL wait and abandon (leak the zombie) rather than hang the game; zero-init `ts`.

### [S7] `mode`/`map` values beginning with `-` may be parsed as child flags — Severity: Low (suspected); Category: input handling; Location: lines 191, 221–233
Evidence: Values are passed as separate argv entries after `--gamemode`/`--map` (no shell, so no shell injection), but whether the child's parser consumes the next argv unconditionally or treats a leading `-` as a new option is unknown; map names come from a maps repo listing.
How to test: Start with a map folder named e.g. `--help` or `-x` and watch the server log. Fix: validate mode against {"ctf","babel"} (per header) and reject map names starting with `-` or containing `/`/`..`.

### [S8] All state is unsynchronized globals — Severity: Low (suspected); Category: threading; Location: lines 67–75, all entry points
Evidence: No locks/atomics; `localserver_code()` returns a pointer into `ls_code` that `next_code`/`stop` mutate. Current callers found are HUD (main thread) only.
How to test: Confirm no network/audio thread calls this API (grep found HUD only); document "main thread only" in the header, or add a mutex if that ever changes. Concurrent `start` calls would double-fork and orphan the first server (F4).

### [S9] Readiness detection is a bare substring scan of the log — Severity: Low (suspected); Category: logic; Location: lines 280–299, 320
Evidence: `strstr(buf, "Server started")`. A NUL byte earlier in the same 4 KiB chunk hides the needle from `strstr` and the carry only keeps the last 13 bytes, so that occurrence is missed forever → 90 s timeout on a healthy server. Conversely the phrase appearing in a map name/config echo/error line before the socket is bound flips READY early; the HUD then tries to join, fails, and stops the server (hud.c:9880).
How to test: Point the server at a map/logging config that prints the phrase early or emits NUL/ANSI bytes; observe premature READY or timeout. Fix: anchor to a full line/prefix the server owns, scan with `memmem` over the byte count instead of `strstr`, and/or probe the UDP port for a response before declaring READY.

### [S10] Exe-dir lookup exists only for Linux/macOS, and macOS path may be an unresolved symlink — Severity: Low (suspected); Category: portability/logic; Location: lines 91–111
Evidence: `ls_executable_dir` has only `__APPLE__` (`_NSGetExecutablePath`) and `__linux__` (`/proc/self/exe`) branches; on any other desktop Unix (which the header/CMake gate, `UNIX AND NOT ANDROID AND NOT IOS`, nominally allows) `out` stays empty and only the CWD candidate in `ls_find` can succeed. `_NSGetExecutablePath` may also return a symlink path rather than the real file, unlike `/proc/self/exe`, so the macOS candidate can point beside a symlink outside the install dir (compounding F7's empty-dir case).
Why suspected: Whether non-Linux/macOS Unix is a supported target, and whether macOS launches go through a symlink, are layout/runtime questions outside this file.
How to test: Build/run on a non-Linux Unix; on macOS launch via a symlink in another directory with CWD elsewhere and check `localserver_available()`. Fix: `realpath` the macOS executable path before stripping the basename, and either add a branch for other Unix or narrow the header/CMake gate to Linux/macOS.

## Gameplay / physics / feel risks

No physics here; the feel risks are F3 (up-to-3 s frozen frame on leave/quit/restart/timeout — the single most player-visible defect), F6 (menu/loading frame hitches from per-frame `realpath` and whole-log rescans), and F2 (90 s "starting…" then failure from a read-only CWD, which reads as a hung game). F9(b) can show friends a room code that never works.

## Suggestions (not bugs)

- Replace fork+manual fd/env setup with `posix_spawn` + prepared `envp` and file actions: removes S2/F8 classes; S3 still needs explicit spawnattr signal reset/mask and fd closing (e.g. `POSIX_SPAWN_CLOEXEC_DEFAULT` where available), as `posix_spawn` alone inherits fds/signals. Moderate effort, available on Linux/macOS.
- Retry loop: if the child exits within ~1 s of spawn, try the next port pair (up to N) before failing — makes S4(a) and multi-instance use robust. Low effort.
- Per-instance log names (include pid) so two game instances from the same CWD don't unlink/read each other's log; currently a second instance can make the first see "Server started" from the wrong server. For `server-data`, take an advisory lock / refuse a second instance instead of pid-naming it, which would break persistence across runs. Low–medium effort. (Borderline bug; listed here because multi-instance may be unsupported — if it is supported, promote to Medium.)
- Bound the server log (rotate/truncate on start is done, but a long match grows it unboundedly; the child inherits a plain fd). Consider `O_APPEND` + a size cap in the server, or log to a pipe the parent drains. Low effort.
- Log the child's exit status/signal in poll's failure paths (`WIFEXITED/WTERMSIG`) — "exited while starting" plus status 127 vs SIGSEGV would make F10-style failures self-diagnosing. Low effort.
- `ls_fail` could take `errno` and append `strerror` for fork/mkdir/open failures once F2 checks exist. Low effort.
- Use `nanosleep` instead of deprecated `usleep` (removed in POSIX.1-2008; still present on Linux/macOS). Trivial.
- Cache `localserver_available()` even if F6's log fix lands first; menu code shouldn't do filesystem I/O per frame as a matter of policy. Low effort.

## Cross-file checks

- `src/localserver.h` (66 lines, full): API contract — poll every frame while STARTING, port valid once READY, code `""` when not open to friends, mode is "ctf"/"babel", bots 0–16 (clamp at lines 193–196 matches), desktop-Unix-only. Basis for F1 (header vs CWD search), F6, F9.
- `src/hud.c` call sites via grep: 6941 `available()` in menu draw; 7010–7013 `code()` display; 7033–7034 `stop()` when back at menu; 9845–9858 start/stop wrappers; 9872–9883 poll-while-starting, join `aos://16777343:%d` (127.0.0.1) with `port()`, stop on join failure, popup with `code()`; 9975 `next_code()` in setup, 9983 `forget_code()`, 9994–9996 `error()` display. Basis for F3, F6, F9(b) latency, S9 impact.
- `src/CMakeLists.txt`:569–620 via grep: `KS_LOCAL_SERVER` off by default, gated `UNIX AND NOT ANDROID AND NOT IOS`; server built from `deps/ngspades-server` submodule and copied to `build/KyroSpades/server/` with `Resources/` — confirms exe-relative layout intent (F1/F2) and that p2p/server internals are outside this tree (S1, S4 unverifiable here).
- Greps for `SIGCHLD`/`sigaction`/`signal(`/`pthread_sigmask` in `src/`: no hits outside `pthread_cond_signal` — basis for downgrading S3/S5 to suspected.
- Grep for `chdir` in `src/`: only iOS/Android paths in main.c (feature disabled there) — no desktop chdir rescues F2.
- `src/file.c`:132 `file_dir_exists` is `opendir`-based, so permission-denied also reads as "doesn't exist" → the ignored `mkdir` then fails EEXIST/EACCES (F2).
- Arithmetic checked: max argv entries 19 + NULL ≤ 24; port pairs span 32887–32986, no uint16 overflow; `shown + 7` needs an 11-char display string (S1).

## Coverage statement

Read all 385 lines (1–385) of `src/localserver.c` in one numbered pass; block table tiles 1–EOF with no gaps. Cross-file consultation was limited to the greps/snippets listed above; no other file was read whole. Could NOT verify: `ngnet/p2p.h` semantics and code format (S1), the child server's flag parsing, bind addresses, and log wording (S4, S7, S9) — the `deps/ngspades-server` submodule is not part of the audited `src/` tree — nor SDL/library signal and fd behaviour (S3, S5), nor runtime behaviour on macOS. Nothing was compiled or executed.

## Verification pass 1
- Source lines re-read: 385; findings checked: 19 (F1–F10, S1–S9); corrections: (1) coverage table — removed nonexistent S1b reference, added missing F3/F4/F9/F11 to the `localserver_start` row, S9 to the poll row, S10 to includes/exe-dir rows (table already tiled 1–385 contiguously); (2) F2 — added stale-log false-READY subcase (unchecked `unlink` at line 243 plus failed truncating open leaves a readable old log); (3) F7 — removed incorrect `data_s` truncation subclaim (cwd capped at 1023, `data_s` is 1100; over-long CWD is F2's `getcwd` failure) and narrowed title/location/trigger; (4) F9(a) — added fork-failure stale-port path (lines 245–249); (5) S5 — initial SIGTERM (line 332), not just SIGKILL, can hit a recycled PID, location widened; (6) suggestion — `posix_spawn` alone does not fix S3 fd/signal inheritance; (7) suggestion — pid-naming `server-data` would break persistence, use a lock/refusal instead, pid-name only the log.
- False positives removed/downgraded: none (F7's data-path subclaim corrected above; all other confirmed findings' lines, evidence, reachability, and severities verified, incl. header/hud/CMake cross-references).
- Missed findings added: F11 (ignored `setenv`/`unsetenv` password failures, Low), S10 (exe-dir lookup Linux/macOS-only + macOS unresolved-symlink path, Low suspected).
- Coverage fixes: ID-list fixes in (1) above; no range/gap/overlap fixes needed.
- Remaining unverified: `ngnet/p2p.h` contract (S1), child server bind addresses/flag parsing/log wording (S4, S7, S9), SDL/library signal/fd behaviour (S3, S5), non-Linux/macOS Unix and macOS symlink-launch runtime behaviour (S10); nothing compiled or executed.
