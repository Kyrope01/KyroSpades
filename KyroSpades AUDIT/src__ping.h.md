# Audit: src/ping.h
- Lines/bytes: 40 lines, 1039 bytes. Role: public interface to the server-browser ping worker — declares `struct ping_entry`, lifecycle (`ping_init/deinit/start/stop`), queueing one probe (`ping_check`), the worker entry (`ping_update`), and an untyped result callback. Only includers found: `ping.c`, `hud.c`, `main.c`.
- Overall risk verdict: **Low–Medium.** No executable code, so no direct memory bug in-file; risk is contractual — a latent shutdown-sentinel collision in the `ping_check` API (not reachable via the sole current caller, which validates the port), and a callback whose thread, dual-NULL convention, and borrowed-pointer lifetimes are nowhere stated. Current callers appear to use it as intended.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1–19 | Blank line + GPL licence comment | Copyright/licence for KyroSpades | OK |
| 20–24 | Include guard `PING_H`, `#include <enet/enet.h>` | Guard; pulls ENet for `ENetAddress` | F3, S4 |
| 25–31 | `struct ping_entry { ENetAddress addr; char aos[64]; float time_start; int trycount; }` | One queued/in-flight probe: destination, server identifier string, send time, retry count | F1, F3, S3 |
| 32–38 | Prototypes: `ping_init/deinit/check/update/start/stop` | Lifecycle, enqueue probe, worker entry, install callback, stop | F1, F2, F3, F4, F5, S2, S5 |
| 39–40 | Blank + `#endif` | Closes guard | OK |

## Confirmed bugs
### [F1] `ping_check` port 0 (or wrapping to 0) is the worker shutdown sentinel (latent: unreachable via sole current caller) — Severity: Low; Category: logic/API contract; Location: lines 26–31, 35
Evidence: `void ping_check(char* addr, int port, char* aos);` Cross-file: `ping.c:127` `struct ping_entry stop = {0}; /* Port zero is the worker's shutdown sentinel. */`, `ping.c:292` `.addr.port = port`, `ping.c:195` `if(entry.addr.port == 0) { ht_destroy(&pings); …`.
Why wrong: header accepts any `int` and never excludes 0; the implementation stores it into ENet's 16-bit port field and the worker cannot distinguish a queued probe for port 0 from `ping_deinit`'s stop message. Values ≡0 mod 65536 (65536, −65536) wrap to the sentinel; other out-of-range values (e.g. −1→65535) silently probe the wrong port.
Trigger: NOT reachable via the sole current caller: `hud.c:7467-7468` only calls `ping_check(ip, port, serverlist[k].identifier)` if `network_identifier_split` succeeds, and `network.c:2496-2501` rejects port 0 or >65535 (defaulting to 32887 when absent), so untrusted server-list JSON cannot reach it. Reachable only by a future/direct API caller passing 0 or a multiple of 65536, hence Low not Medium.
Effect: worker destroys its table and exits while `ping_initialized` stays set, so all further pings silently do nothing and `ping_init` early-returns (`ping.c:67`) instead of restarting it; server browser shows no/stale pings for the session (a `ping_deinit`+`ping_init` cycle could restart it, but no app path does that mid-session).
Suggested fix: `void ping_check(const char* addr, uint16_t port, const char* aos);` plus in `ping.c` reject `port == 0`; better, add an explicit `int shutdown;` field to the (internal) entry so no port value is magic.

### [F2] Callback contract undocumented: worker thread, dual-NULL convention, borrowed pointers — Severity: Medium; Category: thread-safety/lifetime contract; Location: line 37
Evidence: `void ping_start(void (*result)(void*, float, char*));` Cross-file: worker created at `ping.c:102 pthread_create(&ping_thread, NULL, ping_update, NULL)`; callback invoked inside it as `result(NULL, window_time() - entry->time_start, entry->aos)` (`ping.c:231`, then entry erased at :232) and `result(&e, …, NULL)` (`ping.c:275`, `e` a stack `serverlist_entry` from :256).
Why wrong: nothing states (a) it runs on the ping worker thread, not the UI/main thread; (b) exactly one of arg1/arg3 is NULL, encoding LAN-discovery vs. probe-reply; (c) both pointers are borrowed — `&e` dies on return, `entry->aos` is erased immediately after — so retaining either is use-after-return/free; (d) `float` is seconds. `main.c:2330` even carries the comment "Join before freeing HUD state used by ping callbacks", proving the hazard is real and known only at call sites.
Trigger: a future/edited callback that touches HUD/GL state directly, stores the pointer for next frame, or dereferences the wrong arg (`hud.c:6689 strcmp(serverlist[k].identifier, aos)` would crash on the LAN path if its guard were lost).
Effect: data race with main thread, UAF, or NULL deref in server-browser code.
Suggested fix: document all four points in the header; preferably type it: `typedef void (*ping_result_fn)(const struct serverlist_entry* lan, float seconds, const char* aos);` (already typedef'd privately in `ping.c:38` — move it here).

### [F3] Internal types/entry point exported; ENet leaked to every includer — Severity: Low; Category: encapsulation/API surface; Location: lines 24, 26–31, 36
Evidence: `struct ping_entry`, `#include <enet/enet.h>`, `void* ping_update(void* data);`
Why wrong: grep shows `ping_entry` and `ping_update` are used only inside `ping.c` (queue/hash element; `pthread_create` argument at `ping.c:102`). Exporting them forces `hud.c`/`main.c` to compile against ENet and permits any includer to call `ping_update(NULL)` directly or spawn a second worker competing for `ping_queue`/sockets, or hand-craft entries (incl. the F1 sentinel).
Trigger: misuse by a future includer; no current caller does this.
Effect: blocked/raced worker, corrupted ping state; needless rebuild coupling.
Suggested fix: move `ping_entry` into `ping.c`, make `ping_update` `static` there, drop the ENet include from the header.

### [F4] `ping_check` parameters non-const, nullability/length unspecified — Severity: Low; Category: input contract; Location: line 35
Evidence: `void ping_check(char* addr, int port, char* aos);` vs `ping.c:296 strncpy(entry.aos, aos, sizeof(entry.aos) - 1);` and `ping.c:299 enet_address_set_host(&entry.addr, addr);`
Why wrong: implementation dereferences `aos` unconditionally (NULL ⇒ crash in `strncpy`) and passes `addr` to ENet unchecked; both must be NUL-terminated, yet header says none of this, and non-const falsely implies the callee may modify them (it only reads; likewise callback `char*` at line 37 lets a callback mutate the hash entry's `aos` before erase/retry-logging). Current caller passes arrays (`hud.c:7468`), so no live crash found.
Trigger: `ping_check(ip, port, NULL)` or a `const char*`/string-literal caller (hard error if ever compiled as C++).
Effect: crash, or const-correctness friction/workarounds.
Suggested fix: `void ping_check(const char* addr, uint16_t port, const char* aos);` document non-NULL, NUL-terminated; guard `if(!addr || !aos) return;` in `ping.c`; make callback arg `const char*`.

### [F5] All-void API: init/queue failures and lifecycle ordering invisible to callers — Severity: Low; Category: ignored errors; Location: lines 33–38
Evidence: every prototype returns `void`. Cross-file: init failure only logs and leaves pings disabled (`ping.c:70-72`); `ping_check`/`ping_stop` silently no-op when uninitialised (`ping.c:287`, `:315`); `ping_start` implicitly stops first (`ping.c:309`); `ping_start(NULL)` is accepted (worker NULL-checks, `ping.c:231/275`).
Why wrong: `main.c:1972 ping_init()` and `hud.c:7448/7468` cannot tell success from failure, nor does the header state required ordering (init→start→check→stop→deinit), idempotency, or that check-before-init drops probes. It also does not state that `ping_stop` (`ping.c:314-318`) only clears the queue — it neither unregisters the callback nor stops the worker/in-flight probes, so callbacks can still arrive after `ping_stop` (unlike `ping_deinit`, which joins and clears the result at `ping.c:129/143`).
Trigger: queue/socket/thread creation failure at startup.
Effect: ping column silently dead for the session; only a log line explains it. (Mitigated: it does log, and guards prevent crashes.)
Suggested fix: return `int`/`bool` from `ping_init` (and maybe `ping_check`), and document ordering/idempotency/NULL-callback semantics.

## Suspected issues / needs runtime test
### [S2] Empty parentheses mean "unspecified args" in pre-C23 C — Severity: Low; Category: portability/type safety; Location: lines 33, 34, 38
Evidence: `void ping_init();` etc. (definitions in `ping.c:66/120/314` match). Why suspected: in C ≤C17 `()` disables argument checking, so `ping_stop(1)` compiles silently; in C++ / C23 it means `(void)` and is fine. Language standard flag not verified. Test: check build std / compile a deliberate wrong-arity call. Fix: write `(void)` — free in all standards.

### [S3] `float time_start` loses ping precision in long sessions — Severity: Low; Category: numeric; Location: line 29
Evidence: `float time_start;`, set from `window_time()` (`ping.c:293`), delta at `ping.c:231`; crucially `window_time()` itself returns `float` (`window.h:172`; `window.c:457` returns `glfwGetTime()`), so precision is already lost before the field stores it. Why suspected: float32 ulp is ~7.8 ms at 18.2 h uptime and ~31 ms at 3 days — comparable to the ping being measured; also affects the 2 s retry test (`ping.c:149`). Test: fake/offset clock or long-running session, compare displayed ping vs. known RTT. Fix: a double-returning clock used by `ping.c` *and* `double time_start;` — changing the field alone cannot recover precision `window_time()` already discarded.

### [S4] No `extern "C"` guard; generic guard macro — Severity: Low; Category: portability; Location: lines 21–22
Evidence: `#ifndef PING_H`. Why suspected: all current includers are `.c`, so no live issue; inclusion from a C++ TU would mangle names and fail to link, and `PING_H` could collide with another library's guard, silently emptying the header. Test: compile a C++ TU including it; grep include paths for `PING_H`. Fix: project-prefixed guard (e.g. `KYROSPADES_PING_H`) and `#ifdef __cplusplus extern "C" { … }` if C++ inclusion is ever intended.

### [S5] Callback re-entrancy rules unstated — Severity: Low; Category: threading; Location: lines 37–38 (with 34)
Evidence: callback runs on worker (F2); `ping_deinit` joins that worker (`ping.c:129 pthread_join`). Why suspected: header doesn't forbid calling `ping_deinit`/`ping_stop`/`ping_start`/`ping_check` from inside the callback; `ping_deinit` from the callback would join itself (deadlock/UB), others' safety depends on channel internals not inspected. Current HUD callback not shown to do this. Test: harness callback calling each API under timeout/ASan+TSan. Fix: document "callback must not call ping_*; defer to main thread" or make them safe.

## Gameplay / physics / feel risks
N/A for gameplay/physics — this is server-browser networking UI. Feel-adjacent risks are F1/F5/S3: dead, missing, misattributed, or imprecise ping values in the server list, which can mislead server choice but cannot affect in-match simulation.

## Suggestions (not bugs)
1. Add a short header comment block: lifecycle order, which thread calls what, callback ownership (fixes F2/F5 documentation half; zero code risk).
2. Name the magic sizes: `#define PING_AOS_MAX 64` plus, in `ping.c` (which includes both headers), `_Static_assert(sizeof(((struct ping_entry*)0)->aos) >= sizeof(((struct serverlist_entry*)0)->identifier), "aos too small")` (locks in the current safe 64 >= 32 relationship against future drift; trivial effort).
3. Rename fields/params for clarity (`aos`→`identifier`, `trycount`→`attempts`, callback `void*`→named type); note `ping.c:182` already shadows function `ping_start` with a local `float ping_start`, which this naming invites (readability; rename is mechanical).
4. Consider `trycount` as `uint8_t`/documenting its cap (retries are small, `ping.c:149-158`); only if entry size ever matters — currently copied through a 64-slot queue, so benefit is negligible.

## Cross-file checks
- `ping.c` grep contexts only (not read whole): :38 callback typedef, :66/:102/:120/:127–129 init/thread/deinit-sentinel, :147–159 retry/`aos` log, :181–195 worker/sentinel test, :223–234 reply callback+erase, :256–275 LAN callback, :286–299 `ping_check` copy/host-set, :308–317 start/stop — to judge F1/F2/F4/F5/S1/S3/S5.
- `hud.c`: :89 include, :6524/:6538 `ping_stop`, :6680 callback signature, :6689 identifier `strcmp`, :7448 `ping_start`, :7467 identifier-split guard, :7468 `ping_check` — caller contract for F1/F2/F4. `network.c:2489-2501` `network_identifier_split` rejects port 0/>65535 (F1 reachability); `hud.h:64` `identifier[32]` vs `aos[64]` (disproves former S1); `window.h:172`/`window.c:457` `window_time` returns `float` (S3).
- `main.c`: :65 include, :1972 `ping_init`, :2330 `ping_deinit` + join comment — lifecycle/threading for F2/F5.
- Repo-wide symbol grep under `src/` for `ping_*`, `ping_entry`, `ping.h`, `aos`: confirmed `ping_entry`/`ping_update` have no external users (F3).

## Coverage statement
Read all 40 lines / 1039 bytes of `src/ping.h` with line numbers; block table tiles 1–40 contiguously. Cross-file evidence limited to the grep contexts listed above — `ping.c`, `hud.c`, `main.c` were not read whole, HUD-side port validation (`network.c:2497`), `serverlist_entry.identifier` size (`hud.h:64`), and `window_time()` return type (`window.h:172`) were verified in pass 1; channel thread-safety, build C standard, SDL-branch clock origin, and ENet version headers could not be verified; findings depending on them are labelled suspected or caveated accordingly. No runtime test was performed.

## Verification pass 1
- Source lines re-read: 40; findings checked: 10 (F1-F5, S1-S5); corrections: 5 — (1) F1 downgraded Medium→Low and trigger corrected: sole caller is guarded by `network_identifier_split` (`network.c:2497` rejects port 0/>65535), so untrusted JSON cannot reach the sentinel, header verdict and restart effect clarified accordingly; (2) S1 removed and its coverage/gameplay/suggestion references deleted (see false positives); (3) S3 evidence/fix corrected: `window_time()` returns `float` (`window.h:172`), so `double time_start` alone is insufficient; (4) F5 clarified with `ping_stop` semantics (queue-clear only, callbacks can still arrive); (5) cross-file/coverage statements updated for the now-verified port validation, identifier size, and clock type. False positives removed/downgraded: S1 removed — `serverlist_entry.identifier` is `char[32]` (`hud.h:64`), smaller than `aos[64]`, so truncation/misattribution cannot occur via the sole caller (IDs S2-S5 not renumbered); F1 downgraded as in (1). Missed findings added: none. Coverage fixes: none needed (table already tiled 1-40 contiguously; only the S1 ID reference was removed). Remaining unverified: channel thread-safety/callback re-entrancy (S5), build C standard (S2), C++ inclusion (S4), ENet header port width (external to src/), SDL-branch clock origin, and any runtime behaviour.
