# Audit: src/localserver.h
- Lines/bytes: 66 lines, 2705 bytes. Role: public C API for singleplayer/friends matches backed by a child ngspades server (`KS_LOCAL_SERVER`, desktop Unix), covering lifecycle state, start options (mode/bots/friends/password/map), local UDP port, room code, and error string. It is declarations/comments only — no logic, allocation, or GL. Overall risk: **Low–Medium**; no memory-unsafe code in-file, but several underspecified contracts that the sole caller already relies on, plus polling guidance that defeats post-READY crash detection.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1–18 | License header | GPLv3 notice | OK |
| 19–23 | Include guard, `<stdbool.h>` | `LOCALSERVER_H` guard; only dependency needed | OK; no `extern "C"` (Suggestion 1) |
| 24–27 | Overview comment | Child process, 0.75 profile, bots, room code, build gating | F5, S4 |
| 28–34 | `enum localserver_state` | STOPPED/STARTING/READY/FAILED | F4 (transition table missing) |
| 35–42 | `struct localserver_options` | mode/bots_per_team/friends/password/map | F3, S4 |
| 43–52 | Lifecycle API | available/start/poll/stop/running | F1, F4, F5, S1–S3, S5 |
| 53–57 | `localserver_port`, `localserver_code` | Port once READY; room code or `""` | F2, F4 |
| 58–64 | `next_code`/`forget_code`/`error` | Pre-generated code, drop it, English error | F2, F4, F5, S6 |
| 65–66 | Blank, `#endif` | Closes guard | OK |

## Confirmed bugs
### [F1] Poll guidance stops at READY, so server death after READY is never detected via poll — Severity: Medium; Category: state machine / silently-not-working feature; Location: lines 46–49
- Evidence: `/* Call every frame while STARTING; returns the state. */` and start comment `Poll localserver_poll() until READY.`
- Why wrong: cross-file grep verifies the implementation's poll READY branch is a child-death check (`localserver.c:302–309`: `waitpid(..., WNOHANG)`, on death clears `ls_pid` and `ls_fail("The local server stopped unexpectedly")`, i.e. FAILED), but the only caller stops polling at READY (`hud.c:9872–9875`: polls only `if(hud_sp_starting)`, clears it on READY; no other poll call site in `src`). Header guidance makes that branch dead in practice, leaving the dead child unreaped (`running()` still true) until a later stop.
- Trigger/effect: child server crashes/hangs after the client joins; no FAILED transition is ever observed through this API, so UI recovery depends entirely on network disconnect handling; a half-dead child may linger until menu-return stop (`hud.c:7033–7034`).
- Suggested fix: document "call every frame while STARTING **or READY**" and poll while connected to a local match, or add a `localserver_state()` getter plus explicit reap semantics; state what FAILED-after-READY sets in `localserver_error()`.

### [F2] Returned-string/port validity contract is incomplete, but caller dereferences unchecked — Severity: Low; Category: null-deref risk / API contract; Location: lines 54–64
- Evidence: code promises `""` only for not-open-to-friends; `error` (63–64) and `next_code` (58–61) never promise non-NULL, lifetime, or when cleared/changed; port (54–55) is defined only "once READY" (no sentinel before/after/FAILED).
- Why wrong/trigger: caller does `localserver_code()[0]` (`hud.c:7010,9881`) and `localserver_error()[0]` (`hud.c:9994`) with no NULL check, and formats `localserver_port()` into an address (`hud.c:9877`). Current stub returns `""`/`0` (`localserver.c:34–38`) and the real getters return static buffers/`ls_port` (`localserver.c:353–382`), so no NULL deref occurs today — this is latent contract risk only, hence Low not Medium; but any implementation returning NULL for "no error" (a natural reading) crashes the menu. Conversely `stop` clears the code but not `ls_port`/error (`localserver.c:348–351`), so `port()`/`error()` are demonstrably stale after stop/FAILED. Also, error is only documented as set when `start` returns false (46), not for asynchronous FAILED via poll, and no rule says when a stale error/code is cleared (successful start? stop? reopening setup?) — stale red error text on the setup screen is the visible failure mode.
- Suggested fix: guarantee in-header: all `const char*` returns are non-NULL, valid until next mutating call, `error()==""` when none and set on both sync and async failure, cleared on start/stop (pick one); `port()==0` unless READY.

### [F3] Start-options input contract undefined: NULL/invalid mode, bot range, string lifetime/limits — Severity: Low; Category: untrusted-input / contract; Location: lines 36–42, 47
- Evidence: `mode; /* "ctf" or "babel" */`, `bots_per_team; /* 0 to 16 */`, password/map NULL-or-`""` allowed; nothing on `options==NULL`, other modes, out-of-range/negative bots, max length/charset/encoding of password/map, whether strings are copied or retained past the async STARTING phase, or password set while `friends==false`.
- Why wrong/trigger: the implementation does at least check `!options` (`localserver.c:171`), so that case is not evidence of a crash; remaining validation was not verified. A UI slider/text field or future caller passing 17/−1 bots, `mode=NULL`/wrong case, or freeing/editing the password/map buffer after `start` returns (startup is asynchronous) has undefined behavior per this header — clamp, reject-with-error, or crash are all conforming. Caller passes `.password = hud_sp_password, .map = hud_sp_map` (`hud.c:9855–9858`), i.e. mutable UI buffers.
- Suggested fix: document reject-vs-clamp, define `LOCALSERVER_BOTS_MAX 16`, string copy semantics ("copied before return"), length limits, and password-without-friends behavior; prefer an enum for mode (Suggestion 2).

### [F4] State-transition semantics undocumented and partly surprising — Severity: Low; Category: state machine / API contract; Location: lines 29–34, 47–62
- Evidence: `localserver_running` (52) has no comment at all; nothing states start-while-STARTING/READY, stop-while-STARTING, forget-while-running, or code validity before READY.
- Why wrong: grep of the implementation shows non-obvious choices a header reader cannot predict: start first stops any existing server (`localserver.c:167`, silently killing a live match on double-start), `forget_code` is a no-op while running (`localserver.c:377`), stop preserves FAILED instead of forcing STOPPED (`localserver.c:348–349`, so poll-after-stop can return FAILED), and `code()` already returns the code during STARTING (`localserver.c:362`, friends may try to join before it is joinable). Whether `running()` means STARTING, READY, or either is guesswork from the header (implementation: simply `ls_pid != 0`, `localserver.c:353–354` — child exists in STARTING or READY, and still true for an unreaped dead READY child), yet menu logic branches on it (`hud.c:7033`). Also `stop` clears `ls_code` (`localserver.c:350`), so a match's code is dropped by stop, not only by `forget_code()` as lines 58–62 imply, while error/port survive stop (F2); and nothing states whether READY guarantees only the local UDP listener or also that a friends room is actually joinable.
- Suggested fix: add a small transition table to the header (per function × state: effect, return, error/code/port validity) and comment `running()` precisely.

### [F5] Unavailable-build behavior contradicts the simplified promise — Severity: Low; Category: portability / contract; Location: lines 25–27, 45–64
- Evidence: `without it every call says it is unavailable`, yet void calls (`stop`, `forget_code`) cannot say anything, and the stub (`localserver.c:29–38`) returns poll=STOPPED (not FAILED), `next_code()==""` (not the promised `"XXXX-XXXX"` made on first call, 58–59), and a preset error string before any start attempt.
- Why wrong/trigger: mitigated today because the menu gates Singleplayer on `localserver_available()` (`hud.c:6941`), but any ungated caller showing `next_code()`/error, or expecting FAILED after a failed stub start, gets blank/stale UI instead of an unavailable signal.
- Suggested fix: document per-function stub returns in the header (especially `next_code()==""` as the unavailable sentinel), or make stub poll return FAILED after a start attempt.

## Suspected issues / needs runtime test
### [S1] Blocking stop can freeze the frame loop for ~3s — Severity: Low (suspected); Category: gameplay jank/hang; Location: lines 50–51
- Evidence: `Stops it and waits for it to exit.` No bound/async variant in the header; called from menu rendering path (`hud.c:7033–7034`) and stop helper (`hud.c:9846`). The "unbounded" form is disproved by the implementation: SIGTERM, a 3.0s deadline, then SIGKILL + reap (`localserver.c:330–344`) — so the freeze is bounded at ~3s (plus reap) when the child ignores SIGTERM, but that bound is undocumented.
- Test: make the child ignore SIGTERM (or stop during map download) and measure frame time on return-to-menu, including reap after SIGKILL. Fix: document the worst-case bound or add non-blocking stop + poll-to-STOPPED.

### [S2] STARTING timeout exists but is undocumented and frame-dependent — Severity: Low (suspected); Category: stuck state machine; Location: lines 46–49
- Evidence: header gives only poll-every-frame while STARTING; no deadline value, progress, `start()` blocking bound, or cancel contract (cancel exists only implicitly via stop). The "no timeout" form is disproved: poll enforces `LS_START_TIMEOUT` → stop + FAILED "took too long to start" (`localserver.c:323–325`; macro value not verified). STARTING can therefore persist past the deadline only if polling/frames stop (minimized/occluded window, caller bug).
- Test: child that stays alive but never becomes ready (bad map download, port clash) with frames running vs paused; confirm deadline and error. Fix: document the startup deadline and that it is only enforced from `localserver_poll()`.

### [S3] `available()` cost and accuracy unspecified, called in UI draw path — Severity: Low (suspected); Category: hot-path performance / TOCTOU; Location: lines 44–45
- Evidence: "binary found next to the game"; implementation is `ls_pid != 0 || ls_find()` (`localserver.c:138–139`, `ls_find` cost/caching not verified); caller invokes it while building the nav menu (`hud.c:6941`), plausibly every frame. Header gives no caching/cost guarantee, no executable/architecture/version check, and availability can change between check and start.
- Test: profile menu frame with/without the binary present; replace binary with non-executable or wrong-version file and see whether `available` still returns true and start fails cleanly. Fix: document caching and that start re-validates.

### [S4] Map/password handling at the process boundary unspecified — Severity: Medium (suspected); Category: security/input; Location: lines 39–41
- Evidence: `map` is "a map's folder in the ngspades maps repo (downloaded when missing)"; no charset rule (e.g. `../`, absolute paths, leading `-`), download-integrity/failure behavior, or statement that password is kept out of child argv; the room code demonstrably is passed as `--join-code` argv (`localserver.c:228–229`, potentially visible in process listings subject to OS hidepid policy), while password passing was not verified.
- Test: inspect implementation invocation (outside this file's audit) / run with map=`../../etc`, map starting with `-`, long/UTF-8 password, and check `ps` output and download failure error. Fix in header: allowed map-name pattern and credential-passing guarantee.

### [S5] Thread affinity and child cleanup on exit/crash unspecified — Severity: Low (suspected); Category: lifecycle/leak; Location: lines 43–52
- Evidence: no "main thread only" or orphan-prevention note for a child-process-owning module; poll-every-frame implies main-thread use but stop-from-shutdown-path is natural. An `ls_atexit` handler calling `localserver_stop()` exists (`localserver.c:160–162`; registration not verified in grep), so normal-exit cleanup is at least partly addressed, leaving crash/`kill -9` orphans and thread affinity unspecified.
- Test: kill -9 / crash the client during READY and check for orphaned server holding the port/room; verify atexit registration and stop idempotence from the exit path while STARTING. Fix: document affinity and cleanup guarantees.

### [S6] Room-code strength and secrecy unspecified — Severity: Low (suspected); Category: security/UX; Location: lines 56–62
- Evidence: format `"XXXX-XXXX"` only; implementation delegates to `p2p_code_generate()` when the code is empty (`localserver.c:365–373`, entropy not verified); no charset, entropy source, collision/regeneration rule after forget, or "treat as a bearer secret" warning, while the code is displayed in HUD/popup (`hud.c:7010–7013,9881–9883`) and `next_code()` is a side-effectful getter called during rendering (`hud.c:9975`, with `forget_code()` in the else-branch every frame, `hud.c:9983`).
- Test: sample many codes for charset/entropy; verify unchecked→rechecked box does/doesn't reuse a previously shown code. Fix: document generation guarantees; consider separate peek vs generate.

## Gameplay / physics / feel risks
No physics/collision/dt code exists in this header (N/A directly). Feel risks are the lifecycle ones above: post-READY server death going unnoticed (F1), bounded (~3s worst-case) menu freeze on stop (S1), frame-dependent STARTING timeout (S2), and stale error/code UI (F2/F4).

## Suggestions (not bugs)
1. Add `extern "C"` guards for C++ includers (none found in `src` today; cheap insurance). Risk/effort: minimal.
2. Replace stringly-typed `mode` with an enum and add `LOCALSERVER_BOTS_MIN/MAX` constants; removes a class of invalid-input ambiguity (F3). Effort: small, touches caller+impl.
3. Add a state/validity table comment (see F4) and mark `start`/`available` warn-unused-result where the compiler allows. Benefit: contract discoverable without reading the `.c`.
4. Split `next_code` into peek (no side effect, for rendering) and generate; avoids mutation during draw (S6). Effort: small.
5. Return a structured error code alongside the English string so UI can localize/retry (e.g. port-in-use vs missing binary vs download failed) instead of string-matching. Effort: medium.
6. Expose capability/version info beyond the `available` bool (binary version, friends/relay support) so the menu can explain *why* singleplayer is missing. Effort: medium.

## Cross-file checks
Single batched grep over `/mnt/data/game_src_audit/src` for `localserver|LOCALSERVER|KS_LOCAL_SERVER` (95 hits; files: `CMakeLists.txt`, `hud.c`, `localserver.c`, `localserver.h`, `network.c/.h`); no whole other file read, no C++ includer found.
- `hud.c:6941` available-gated menu; `7010–7013,9881–9883` `code()[0]`; `7033–7034,9846` stop paths; `9851–9858` options/start; `9872–9877` poll-until-READY + port use; `9975,9983` next/forget in UI; `9994–9996` `error()[0]` — caller reliance for F1/F2/S1/S3/S6.
- `localserver.c:26–38` stub returns (F5/F2); `:138–139` available=`ls_pid||ls_find()`, `:160–162` atexit handler, `:167` start-stops-existing, `:171` `!options` check, `:228–229` `--join-code` argv, `:302–309` poll READY waitpid/FAILED (F1), `:323–325` start timeout, `:330–344` stop SIGTERM/3s/SIGKILL, `:348–362` stop preserves FAILED/clears code, running=`ls_pid`, port/code getters, `:365–382` next-code/forget/error (F4/S1/S2/S5/S6). Implementation bodies beyond these grep contexts were not audited.
- `CMakeLists.txt:571–593` `KS_LOCAL_SERVER` option, Unix/non-Android/iOS gating — confirms build-variant scope in lines 25–27.

## Coverage statement
Read all 66 lines (1–66) of `src/localserver.h` with line numbers; block table tiles 1–EOF with no gaps. Not verified: implementation behavior beyond the grep snippets above (validation in `localserver_start` beyond the `!options` check, `LS_START_TIMEOUT` value, `ls_find` caching, `p2p_code_generate` entropy, atexit registration, map download/path handling, password passing), runtime timing, and any caller outside `src`. Findings depending on those are labelled suspected with tests.

## Verification pass 1
- Source lines re-read: 66; findings checked: 11 (F1–F5, S1–S6) plus 6 suggestions; corrections: 8 (F1 READY waitpid/FAILED verified not presumed; F2 stale port/error after stop added; F3 `!options` check + exact hud buffer lines; F4 running=`ls_pid`, stop clears code, READY-vs-room guarantee; S3 `ls_find`, S4 `--join-code` argv, S5 atexit handler, S6 `p2p_code_generate` evidence; cross-file/coverage/gameplay lines updated); false positives removed/downgraded: S1 "unbounded stop" and S2 "no STARTING timeout" as stated (both disproved by implementation, rewritten in body); missed findings added: none (stop-clears-code/stale-port and READY-room ambiguity folded into F4/F2 rather than padded as new IDs); coverage fixes: none needed (table tiles 1–66 contiguously, ranges match); remaining unverified: `LS_START_TIMEOUT` value, `ls_find` caching, code entropy, atexit registration, map/password handling in implementation, runtime timing.
- Severity downgrades: F2 Medium→Low (no NULL deref today), S1 Medium→Low (~3s bounded), S2 Medium→Low (timeout exists, frame-dependent only). Promotions: none.
