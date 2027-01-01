# Audit: src/td_server.h
- Lines/bytes: 56 lines, 2351 bytes.
- Role: Public API header for the embedded tower-defense server: an in-process 0.75-protocol host bound to 127.0.0.1:32890 so TD mode needs no external XRspades build. It declares five functions — start/running/stop, the hosted map's path, and a map-advance hook coupling the server back into the client's menu roster. It contains no code, types, macros, or includes; every risk here is therefore an API-contract risk (ownership, threading, failure semantics) rather than an in-file logic/memory bug.
- Overall risk verdict: **Medium.** The declarations themselves are clean (include guard, const-correct parameters/returns, documented empty-string sentinel), but the contracts omit details a multithreaded embedded server needs: pointer lifetime/invalidation, which thread calls the hook, reentrancy prohibitions, and distinguishable failure causes. Cross-file evidence shows one confirmed functional contradiction (F1: join anyway when the port is foreign-owned is impossible for the sole caller to honour with the current return type); the remaining lifetime/threading/swap concerns are documentation gaps that the current implementation and sole callers mitigate, so they are Suspected (S4-S6), not confirmed runtime bugs.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-18 | GPL license banner | Copyright/licensing notice | OK |
| 19-21 | Include guard open | `#ifndef TD_SERVER_H` / `#define` | OK; see S2 (no `extern "C"`) |
| 22-28 | Module overview comment | Explains embedded 0.75 host, loopback port 32890 shared with XRspades training host, join talks to whoever owns the port | OK; port only in prose, see Suggestion 1 |
| 29-35 | `td_server_start(const char* map_path)` | Binds port, reads+zlib-compresses map, starts service thread; idempotent for same map, swaps for another; returns 0 on unreadable map or foreign-owned port | F1, S6 |
| 36-38 | `td_server_running(void)` | Whether host is up and serving | S3 |
| 39-42 | `td_server_stop(void)` | Stops service thread, closes host, releases map buffers; safe when not running | S4, S1 |
| 43-47 | `td_server_map_path(void)` | Path of hosted map, `""` when none; key client's roster reads | S4 |
| 48-54 | `td_server_set_map_advance_hook(const char* (*hook)(void))` | Registers callback that advances menu selection to next course map, returns its display name or NULL | S5, S1 |
| 55-56 | Blank + `#endif` | Closes guard | OK |

## Confirmed bugs
### [F1] `td_server_start` return value cannot express its own documented failure semantics — Severity: Medium; Category: API contract / ignored-error conflation; Location: lines 30-35
Evidence: `Returns 0 when the map cannot be read or the port is owned by someone else (an XRspades host, most likely) - the join is still worth attempting then.` and `int td_server_start(const char* map_path);`
Why wrong: Two failures with opposite correct responses share one code. Foreign-owned port → proceed to join 127.0.0.1:32890 (the other host serves). Unreadable map → joining would reach a stale/foreign host or nothing; aborting is correct. A bare `int` also never states the success value (nonzero is only implied; cross-file, the same-map path returns 1 at `td_server.c:11643`).
Trigger/specific case: XRspades training host already owns 32890, user opens "Tower Defense (beta)". Cross-file check shows the sole caller, `hud.c:8125`, does `if(!td_server_start(td_map_path)) { log_warn(...); chat_showpopup("The embedded server could not start (see the log)", ...); return; }` — it aborts, directly contradicting this header's "the join is still worth attempting then."
In-game/runtime effect: TD mode silently refuses to start in exactly the coexistence scenario lines 23-28 were designed for, with a misleading popup. Conversely, a caller that followed the comment and always joined on 0 would join the wrong host after a map-read failure.
Suggested fix: Return an enum, e.g. `typedef enum { TD_START_FAILED=0, TD_START_HOSTING, TD_START_PORT_FOREIGN } td_server_start_result;` and update the caller to join on `TD_START_HOSTING`/`TD_START_PORT_FOREIGN`, abort only on `TD_START_FAILED`. At minimum document success as nonzero.

## Suspected issues / needs runtime test
### [S1] `td_server_stop`/`start` from the server thread (e.g. inside the hook) may self-join/deadlock — Severity: Low (suspected); Category: threading/deadlock; Location: lines 40-42, 54
Evidence: Header only promises stop is "Safe to call when not running"; cross-file `td_server.c:11558-11561` shows stop does `TD_SET_RUNNING(0); pthread_join(td_thread, NULL);`.
Why suspected: `pthread_join` on one's own thread is undefined/deadlocks on glibc (returns EDEADLK on Linux, hangs elsewhere). The hook (F3) is the natural place a future maintainer might stop/restart the server, and nothing forbids it. Concurrent double-`stop` from two threads could likewise double-join.
How to test: Register a hook that calls `td_server_stop()`; trigger course advance; watch for hang. Also grep-audit future callers. Fix by documenting "main thread only, never from the hook" and/or guarding `if(pthread_equal(pthread_self(), td_thread)) return;`.

### [S2] No `extern "C"` guard — Severity: Low (suspected); Category: portability/linkage; Location: lines 20-21, 56
Evidence: Guard opens directly into declarations.
Why suspected: If any C++ translation unit ever includes this header, the five symbols get C++ mangling and fail to link against `td_server.c`. Cross-file check found only C includers today (`hud.c:54`, `main.c:56`, `td_server.c:98`), so this is latent, not live.
How to test: Compile a one-line `.cpp` including the header and linking a call. Fix: wrap declarations in `#ifdef __cplusplus extern "C" { ... } #endif`.

### [S3] `td_server_running` is inherently TOCTOU and "serving" is undefined — Severity: Low (suspected); Category: race / semantics; Location: lines 37-38
Evidence: `/* Whether the embedded host is up and serving. */ int td_server_running(void);` Implementation (`td_server.c:11554-11556`) returns a flag macro, `TD_RUNNING()`.
Why suspected: A true result does not guarantee the socket still accepts (thread may be exiting, port released) by the time the caller joins; "serving" may mean merely "thread started" rather than "accepting and map loaded". No caller was found in the cross-file grep, so impact is currently nil — risk is a future caller gating the join on it and racing.
How to test: If a caller appears, stress start→running→join→stop loops. Fix by documenting it as advisory/diagnostic only.

### [S4] (formerly F2) `td_server_map_path` lifetime/invalidation/thread-safety unspecified — Severity: Low (suspected, documentation gap); Category: API contract; Location: lines 40-47 (with 31-32)
Evidence: `const char* td_server_map_path(void);` with no validity/threading statement. Cross-file verification disproves the original UAF claim: storage is `static char td_map_path_current[512]` (`td_server.c:753`), never freed; it is cleared at `td_server.c:11551` and rewritten by `snprintf` at `td_server.c:11832`, so the pointer cannot dangle, only its contents can change. The sole reader, `hud.c:7852`, is inside the map-advance hook itself (server thread, see S5), not menu code retaining the pointer across stop/swap; a different-map start stops (joining the server thread) before rewriting, and a same-map start does not rewrite.
Why suspected: A future caller reading only this header could still retain the pointer across start/stop or call it concurrently with a swap and read changed/torn contents. No such caller exists today.
How to test / fix: Document "contents valid only until next start/stop; do not retain; call only from main thread or the hook", or copy out under a lock: `size_t td_server_map_path(char* buf, size_t cap);`.

### [S5] (formerly F3) Map-advance hook: calling thread, reentrancy, NULL-clearing, and return lifetime unspecified — Severity: Low (suspected, documentation gap); Category: API contract / threading; Location: lines 49-54
Evidence: Header never says the hook runs on the server thread, whether it may call `td_server_start/stop`, whether NULL unregisters it, or how long the returned name must live. Cross-file verification disproves a current race: registration is published atomically (`td_server.c:1820-1824`, comment: menu thread publishes, server thread calls), and the sole hook (`hud.c:7845-7851`) explicitly comments that the server thread asks, takes the roster lock, and copies the name into `static char next_name[80]` for use after the lock. The lock at `hud.c:7882` is for clamping the selection after registration, not evidence about the hook.
Why suspected: Only a future hook author relying solely on this header would assume main-thread execution or return a short-lived pointer; the current hook is written correctly against knowledge not in the header.
How to test / fix: Document in the header: "Called on the server thread; must be thread-safe w.r.t. menu state (take the roster lock); must not call td_server_stop/start (see S1); returned string must remain valid until the next hook call; NULL clears the hook" — whichever the implementation guarantees.

### [S6] (formerly F4) `td_server_start` preconditions and swap-failure atomicity unspecified in header — Severity: Low (suspected, documentation gap); Category: API contract / edge cases; Location: lines 30-35
Evidence: `Idempotent: starting the map already hosted is a no-op, starting another map swaps the hosted one.` NULL/empty behaviour, reentrancy, and blocking duration (synchronous map read+zlib) are unstated. Cross-file, behaviour is in fact determinate: NULL/empty returns 0 before any state change (`td_server.c:11637-11638`, before the running check), and a different-map swap calls `td_server_stop()` (`td_server.c:11639-11644`) before loading the new map, so a failed swap leaves nothing serving, not the previous map. The sole caller aborts on 0 (F1), so it does not join a stale/previous host.
Why suspected: The header alone does not tell a caller any of this, and a future caller following the "join anyway" comment could join nothing/a foreign host after a failed swap (compounded by F1).
How to test / fix: Document NULL/empty -> 0 with no state change; failed swap leaves host stopped (or make swap atomic: validate/compress new map before stopping old); may block for map load; main-thread only, not reentrant.

### [S7] No maximum `map_path` length stated, but hosted-path storage is fixed 512 bytes — Severity: Low (suspected); Category: API contract / truncation; Location: lines 35, 47
Evidence: Header states no length limit for `td_server_start(const char* map_path)` or the `td_server_map_path` key. Cross-file: storage is `static char td_map_path_current[512]` (`td_server.c:753`) written with `snprintf(..., sizeof(td_map_path_current), "%s", map_path)` (`td_server.c:11832`), which silently truncates paths of 512+ chars; the same-map idempotence check `strcmp(td_map_path_current, map_path)` (`td_server.c:11642`) can then never match.
Why suspected: Whether `td_server_start` rejects over-long paths elsewhere in its body was not verified from the snippets; if it does not, a >=512-char path restarts instead of no-opping on re-start and the truncated roster key may not match the roster entry in the hook.
Trigger/effect: Course map under a very deep directory path; repeated start churn / wrong next-map lookup. Fix: document and enforce a maximum (reject >=512 in start), or size storage to the platform path limit.
How to test: Start with a synthetic >=512-char map path and re-start the same path; check for restart vs no-op and roster matching.

## Gameplay / physics / feel risks
No physics, rendering, or per-frame code is declared here, so no dt/collision/interpolation risk originates in this file. The gameplay-facing risks are session-level and cross-referenced, not duplicated: TD mode refusing to start when an XRspades host owns the port (F1), wrong/stale map after a failed swap or stale roster path (S4, S6), and menu-selection corruption at course advance if a future hook misreads the contract (S5). One feel note: `td_server_start` synchronously reading+compressing the map (line 30) implies a menu hitch on start/swap; the header should say so (see S6) so callers can show a loading state first.

## Suggestions (not bugs)
1. Expose the port as a macro (`#define TD_SERVER_PORT 32890`) instead of prose-only (lines 26, 30): the join side and bind side then cannot drift apart. Low effort, zero risk.
2. Use `<stdbool.h>` `bool` for `td_server_running` (and start, if F1's enum is rejected) to make truthiness explicit. Low effort; touches all callers.
3. Mark `td_server_start` with a warn-unused-result attribute where available, since ignoring its result means joining blind. Low effort, compiler-specific guard needed.
4. State the threading model once in the module comment (lines 23-28): which functions are main-thread-only, that the hook runs on the server thread. This single paragraph would have prevented S4/S5-class misuse by future callers. Zero code risk.

## Cross-file checks
One batched grep over `/mnt/data/game_src_audit/src` for all five symbols plus the header name; snippets consulted:
- `hud.c:54`, `main.c:56`, `td_server.c:98` — includers (all C; basis for S2).
- `hud.c:7845-7852` — sole hook definition; server-thread comment, roster lock, copy-out buffer, and sole `td_server_map_path` reader inside it (S4, S5).
- `hud.c:7881-7883` — hook registration; adjacent lock clamps selection, unrelated to hook execution (S5).
- `hud.c:8125-8128` — sole `td_server_start` caller, aborts on any 0 (F1).
- `main.c:2341` — `td_server_stop()` at shutdown, before map worker stop.
- `td_server.c:1820-1824` — hook published atomically, called on server thread (S5).
- `td_server.c:753, 11551, 11832, 1829-1831` — `td_server_map_path` returns static `char[512]`, cleared/rewritten but never freed (S4, S7).
- `td_server.c:11554-11561` — running flag; stop sets flag + `pthread_join` (S1, S3).
- `td_server.c:11636-11645` — start NULL/empty guard before state change, same-map return 1, stop-before-restart (F1, S6); `11642` same-map strcmp (S7).
No other files were read; no whole foreign file was opened.

## Coverage statement
Read: all 56 lines (1-56) of `src/td_server.h` in full, plus the cross-file snippets listed above. Verified cross-file in pass 1: `td_map_path_current` is static and never freed (no UAF, S4), the registered hook takes the roster lock and copies out (no current race, S5), and failed-swap state is host-stopped (S6). Could NOT verify from this header + snippets: whether start rejects >=512-char paths elsewhere in its body (S7), exact join-side port usage, and stop/start thread-identity guards beyond the join snippet (S1). Those belong to the `td_server.c`/`hud.c` audits or runtime tests noted in S1-S7. No unread range of the assigned file exists.

## Verification pass 1
- Source lines re-read: 56; findings checked: 7 (F1-F4, S1-S3) plus 4 suggestions and coverage table; corrections: (1) verdict/role reworded to one confirmed bug plus mitigated documentation gaps, (2) coverage-table finding IDs updated for downgrades, (3) F1 popup quote made exact and same-map success return 1 cited, (4) F2 UAF claim removed (static char[512], never freed; sole reader is inside the hook) and downgraded to S4 Low suspected, (5) F3 current-race claim removed (atomic publish; hook locks and copies out; hud.c:7882 lock unrelated) and downgraded to S5 Low suspected, (6) F4 failed-swap/NULL behaviour made determinate from implementation order and stale-join effect removed (sole caller aborts), downgraded to S6 Low suspected, (7) gameplay/suggestion/cross-file/coverage references updated to S4-S7 and verified facts; false positives removed/downgraded: F2, F3, F4 (as confirmed Medium/Low runtime bugs -> S4, S5, S6 suspected documentation gaps); missed findings added: S7 (no stated max map_path length vs fixed 512-byte storage/truncation); coverage fixes: none to ranges (1-56 already tiled contiguously), only finding-ID references in rows; remaining unverified: S7 long-path rejection elsewhere in td_server_start body, join-side port usage, S1 self-join runtime behaviour, S2 C++ includer (none today), S3 future caller TOCTOU.
