# Audit: src/log.h
- Lines/bytes: 43 lines, 1547 bytes. Role: public header for the vendored rxi log library (MIT, 2017, lines 2-7): defines severity levels, `log_trace`..`log_fatal` variadic macros injecting basename/line, and declares configuration setters plus `log_log`. It is included directly by 26 distinct `.c` files and `common.h` (28 include hits; `recorder.c` includes it twice; transitively far wider), with 489 macro call sites in-tree. Overall risk: **Medium** — no memory-unsafe code in the header itself, but 489 printf-style calls get no compiler format checking and the fatal-returns contract is undocumented; two declared setters have no definition in the tree (but also no caller), and log.c does have an internal mutex (see S3).

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-7 | Blank line + license comment | Vendored rxi MIT notice, points to `log.c` | OK; vendored |
| 8-10 | Include guard open | `#ifndef LOG_H` / `#define LOG_H` | S5 (generic guard name) |
| 11-17 | `__FILENAME__` macro | Basename of `__FILE__` via `__builtin_strrchr` on `/`, else `\`, else whole string; parenthesised | F3, F4, S5 |
| 18-20 | Includes | `<stdarg.h>`, `<stdio.h>` (latter needed for `FILE*`) | OK; `stdarg.h` unused by this API (Suggestion 5) |
| 21-22 | `LOG_VERSION "0.1.0"` | Version string, unused in-tree | Suggestion 5 |
| 23-26 | `log_LockFn` typedef; anonymous level enum | `void (*)(void*,int)`; `LOG_TRACE..LOG_FATAL` = 0..5 implicitly | F1 (lock API), Suggestion 4 |
| 27-33 | `log_trace`..`log_fatal` macros | Forward level, `__FILENAME__`, `__LINE__`, `__VA_ARGS__` to `log_log`; expand to a plain call expression, so `if/else` use is safe | F2, S1, S4, S6 |
| 34-39 | Setter declarations | `log_set_udata/lock/fp/level/quiet` | F1, S2, S3 |
| 40-41 | `log_log` declaration | `void log_log(int, const char*, int, const char *fmt, ...)` | F2, S4, S7 |
| 42-43 | Blank line + `#endif` | Closes guard; trailing newline present | OK |

## Confirmed bugs
### [F1] `log_set_udata` and `log_set_lock` declared but defined nowhere in the tree — Severity: Low; Category: broken API contract / link error
Location: lines 24, 35-36. Evidence: `void log_set_udata(void *udata); void log_set_lock(log_LockFn fn);`
Why wrong: a tree-wide grep for `log_set_\w+\s*\(` found 11 hits: the 5 declarations in this header, definitions of `log_set_fp` (log.c:69), `log_set_level` (log.c:73), `log_set_quiet` (log.c:77) and 3 calls in main.c. No definition of, and no caller of, `log_set_udata`/`log_set_lock` exists in `src/`. The header (vendored upstream, where these exist) was kept while the implementation was apparently stripped.
Trigger: any future/existing out-of-tree code calling either setter per the header. Effect: undefined-reference link failure if called; the advertised custom locking hook does not exist, although log.c already serialises `log_log` with an internal pthread mutex (log.c:61-67,90,156; see S3), so this does not leave ordinary concurrent logging unlocked.
Suggested fix: delete lines 24, 35-36 from the header so the contract matches the build (preferred given the internal mutex), or restore both functions in log.c integrated with that mutex.

### [F2] No printf format checking on `log_log` — Severity: Medium; Category: type safety / crash
Location: line 41 (and macros 28-33). Evidence: `void log_log(int level, const char *file, int line, const char *fmt, ...);` with no `__attribute__((format(printf,4,5)))`.
Why wrong: the header already depends on a GNU builtin (line 13), so GNU attributes are available, yet none is used. All 489 in-tree macro calls therefore bypass `-Wformat`: a `%s` given an `int`, a missing argument, or `%d` given a `double` compiles silently and is UB/crash inside `vfprintf` (log.c:134,146) at runtime, typically on an error path that is rarely exercised.
Trigger: any mismatched call site; none was verified in this audit (call sites were grep-sampled, not type-checked). Effect: garbage output, crash, or memory read while logging — e.g. while reporting an allocation failure.
Suggested fix: `void log_log(int,const char*,int,const char*,...) __attribute__((format(printf,4,5)));` (guard with `#if defined(__GNUC__)||defined(__clang__)` if portability is later needed), then build with `-Wformat=2` and fix fallout.

### [F3] `__FILENAME__` returns a non-basename for mixed-separator paths — Severity: Low; Category: logic
Location: lines 12-17. Evidence: `/` is searched first and `\` only `:`-branch fallback.
Why wrong: for `__FILE__` = `C:\proj/src\main.c` (mixed separators, common with some Windows build setups) the `/` branch wins and yields `src\main.c`, not `main.c`. The correct basename is after the *later* of the two separators.
Trigger: build path containing both separators with `\` last. Effect: cosmetic but defeats the macro's purpose; log lines carry partial paths. No crash: result always points inside the `__FILE__` literal or at it.
Suggested fix: compute both `strrchr` results and take the max pointer, or use `__FILE_NAME__` where the toolchain supports it with this macro as fallback.

### [F4] Non-portable and reserved identifiers — Severity: Low; Category: portability/standards
Location: lines 12-17. Evidence: `#define __FILENAME__` using `__builtin_strrchr`.
Why wrong: `__builtin_strrchr` is GCC/Clang-only; MSVC (no such builtin) fails to compile every TU including this header — 26 distinct `.c` files plus `common.h:202` (28 include hits in total). Separately, `__FILENAME__` (double leading underscore) is an identifier reserved to the implementation; if a compiler/libc predefines it, line 12 is a redefinition. Other first-party code also uses GNU/pthread facilities (e.g. `__attribute__` in chunk.c, `__builtin_popcountll` in map.c), so MSVC appears unsupported already for reasons beyond this header — this is a portability landmine, not a demonstrated current build break.
Suggested fix: rename the macro to a non-reserved name (no external `__FILENAME__` uses exist in-tree) with a portable fallback (`strrchr` from `<string.h>`, or plain `__FILE__`) under `#if defined(_MSC_VER)`; at minimum add an `#ifndef __FILENAME__` guard.


## Suspected issues / needs runtime test
### [S1] `log_fatal` returns (confirmed); header never says so, caller misuse suspected — Severity: Medium (suspected); Category: contract / error handling
Location: line 33. Evidence: `log_fatal` is just level 5 into `log_log`; a grep of log.c found no `abort`/`exit(`/`_Exit`/`raise`/`assert(` token and `log_log` ends by releasing its lock (log.c:155-157), i.e. it returns; the declaration carries no `noreturn`/comment.
Why suspected (misuse only; return itself is confirmed): 20 call sites log conditions like `chunk.c:171 log_fatal("Could not allocate chunk queues")`, `map.c:737 "Could not allocate initial map"`, `window.c:610` context-creation failure. If any caller assumes fatal terminates and then dereferences the failed allocation/context, the crash is deferred and misleading. Callers' following lines were not read in this audit, so continuation is unproven.
Test: inspect the statement after each of the 20 `log_fatal` calls; or run with a forced allocation failure and observe whether execution continues past the fatal line. Fix: document "returns to caller" at line 33 regardless; if any caller assumes termination, fix that caller or make fatal abort in log.c and mark wrappers accordingly.

### [S2] Setter argument contracts unspecified — Severity: Low (suspected); Category: robustness
Location: lines 37-39. Evidence: `void log_set_fp(FILE *fp); void log_set_level(int level); void log_set_quiet(int enable);` with no documented validity rules.
Why suspected: a closed `FILE*` or `log_set_level(-1)`/`(99)` has unspecified effect in the header. `log_set_fp(NULL)` is in fact safe: the setter stores it verbatim (log.c:69-71) and the file branch is guarded by `if(L.fp)` (log.c:140) before `vfprintf(L.fp, ...)` (log.c:146), so NULL merely disables file logging. In-tree uses are valid: `main.c:2721 log_set_level(LOG_INFO)`, `2819 log_set_level(LOG_TRACE)`, `2731 log_set_fp(logfp)`. Ownership (who closes fp, and whether closing it while logging races) is also undocumented.
Test: call `log_set_level` out-of-range and close the fp while logging in a harness. Fix: document NULL-fp as disabling file output, clamp/document level range in log.c; state fp ownership.

### [S3] Residual synchronisation gaps around an otherwise locked logger — Severity: Low (suspected, downgraded); Category: thread safety
Location: lines 35-39 (setters), 41 (`log_log`). Evidence: contrary to the original suspicion, log.c has an internal pthread mutex (`lock`/`unlock` log.c:61-67, acquired log.c:90, released log.c:156), so concurrent `log_log` output should not interleave. However the setters assign `L.fp`/`L.level`/`L.quiet` with no lock (log.c:69-79), and `log_log` calls `localtime` (log.c:87) before acquiring the lock (log.c:90), so concurrent setter-vs-log or log-vs-log use still has unsynchronised shared state (`localtime`'s static buffer is in log.c, outside this header).
Why suspected: in-tree setter calls are in main.c startup paths (2721,2731,2819) and were not shown to race with worker threads; whether workers log was not established (chunk.c's 5 log calls are at 171,179,184,188,305).
Test: ThreadSanitizer with concurrent logging plus a setter call. Fix: document setters as startup-only/not thread-safe, or take the same mutex in setters and move `localtime` under it in log.c.

### [S4] Format-string exposure if `fmt` is ever non-literal — Severity: Low (suspected); Category: security
Location: lines 28-33, 41. Evidence: macros forward `__VA_ARGS__` unchecked; nothing requires a string-literal format.
Why suspected: `log_info(player_name)` would interpret `%` sequences in untrusted text (chat/server strings) inside `vfprintf`. Mitigating evidence: a tree-wide regex for single non-literal-argument calls found 0 hits, and sampled calls all use literals — but multiline/complex expressions were not excluded.
Test: with F2's attribute added, `-Wformat-nonliteral` will enumerate any such sites. Fix: F2 plus that warning in CI.

### [S5] Generic names invite silent collisions — Severity: Low (suspected); Category: maintainability
Location: lines 9-10, 26, 28-33. Evidence: guard `LOG_H`; unprefixed enum constants and function-like macros `log_info` etc.
Why suspected: another `log.h`/library defining `LOG_H` first would make this header silently expand to nothing (missing declarations, confusing errors); the macros also break any future function/member named `log_error` etc. No collision exists in-tree today (single `log.h`).
Test: none needed beyond awareness. Fix: rename guard to e.g. `RXI_LOG_H`; accept macro names as de-facto API.

### [S6] Log arguments are always evaluated; no level gate in the macros — Severity: Low (suspected, downgraded from confirmed F5); Category: hot-path performance / side effects
Location: lines 28-33. Evidence: `#define log_debug(...) log_log(LOG_DEBUG, __FILENAME__, __LINE__, __VA_ARGS__)`.
Why wrong: C evaluates all arguments before `log_log` can decide the level is suppressed. Arguments at the 489 call sites run even when the level is suppressed; the only example verified here, `config.c:1072` passing `strlen(s)` while loading the config, is one-off and trivial, and no expensive/side-effecting or hot-loop argument was verified, and `log_trace`/`log_debug` calls are never compiled out of release builds. `__FILENAME__` also textually repeats `__builtin_strrchr(__FILE__, '/')`; on a string literal this is normally constant-folded, but that is an optimisation assumption, not a guarantee at `-O0`.
Trigger (unverified): per-frame/per-chunk logging in a hot loop, or a side-effecting argument at a suppressed level. Effect: frame-time cost and surprising side effects from "disabled" logging; magnitude unverified.
Suggested fix: gate in the macro against an exposed current-level variable (`do { if (level >= log_level) log_log(...); } while (0)` (a bare `if` would steal a caller's `else`; this also makes the macro statement-only) — needs the level readable, currently private to log.c), and/or compile-time-strip trace/debug under `NDEBUG`.

### [S7] Public `log_log` parameter contract unspecified (level/file/fmt) — Severity: Low (suspected); Category: robustness / OOB
Location: line 41. Evidence: `void log_log(int level, const char *file, int line, const char *fmt, ...);` with no documented range/non-NULL requirements; macros 28-33 always pass a valid level and `__FILENAME__`, but a direct caller could pass an out-of-range level or NULL `file`/`fmt`. Cross-file grep shows log.c indexing `level_names[level]`/`level_colors[level]` (e.g. log.c:112-113,127-128,144) and passing `fmt` to `vfprintf` (log.c:134,146); no bounds/NULL check was verified in the snippets consulted, and no direct in-tree `log_log` caller exists outside the macros/definition.
Why suspected: a guard at the top of log.c (not read in full) may already clamp/reject; trigger requires direct API misuse, not macro use.
Test: harness calling `log_log(99, "x", 1, "hi")` and `log_log(LOG_INFO, NULL, 1, NULL)` under ASan. Fix: document valid level 0-5 and non-NULL file/fmt, or validate in log.c; consider making `log_log` private if macros are the only intended API.

## Gameplay / physics / feel risks
N/A directly: the header contains no gameplay, physics, input, or GL code. Indirect risks only, cross-referenced: frame hitches from always-evaluated/hot-path logging (S6), and continued execution after a "fatal" allocation/GL failure presenting as later, harder-to-diagnose corruption (S1).

## Suggestions (not bugs)
1. Add `extern "C"` guards for C++ inclusion. Benefit: future-proof; currently zero `.cpp` files in-tree so no live bug. Risk/effort: trivial, but must wrap only declarations, not the macros' use sites.
2. Document the contract in one comment block: fatal returns (per S1), NULL fp disables file output, fp ownership, level range, and thread-safety (internal mutex in log.c, but setters unsynchronised — S3). Benefit: prevents S1-S3 misuse. Effort: minutes.
3. Give enum values explicitly (`LOG_TRACE = 0, ...`) so reordering can't silently change the log.c level-name mapping. Benefit: ABI stability within the vendored pair. Effort: trivial.
4. Type the level parameter: introduce `typedef enum {...} log_Level;` and use it in `log_set_level`/`log_log`. Benefit: catches passing arbitrary ints. Risk: touches log.c signatures; low.
5. Drop `<stdarg.h>` (unused by this header; check no includer relies on it transitively) and add numeric `LOG_VERSION_MAJOR/MINOR/PATCH` for preprocessor checks. Benefit: less namespace pollution, testable version. Risk: transitive-include breakage — verify by building.
6. Accept a zero-argument form or document that a format string is mandatory: today `log_info()` expands to `log_log(..., )`, a syntax error. No empty calls exist in-tree. Benefit: clearer errors. Effort: small (`##__VA_ARGS__` is GNU-only; a fixed `log_info("")` convention is simpler).

## Cross-file checks
Batched greps over `/mnt/data/game_src_audit/src` (182 files: 93 `.h`, 87 `.c`, 1 `.txt`, 1 `.md`); no other file was read in full. Consulted: include sites of `log.h` (28 hits incl. `common.h:202`, `log.c:31`, `recorder.c:20` and `:67` — double include, guard handles it); macro call count 489 (488 `.c`, 1 `.h` at `common.h:206`); `log_fatal` sites (20, listed under S1); `log_set_*` (11 hits incl. 5 declarations in log.h — basis of F1; calls at `main.c:2721,2731,2819`); direct `log_log` (no caller outside macros 28-33; definition `log.c:81`); `__FILENAME__` external uses (0); level constants (2 real uses, both valid, plus 1 mention inside a log string at main.c:2820); single-non-literal-arg and empty calls (0 each — basis of S4/Suggestion 6); log.c targeted lines 61-79 (mutex + setters), 81, 87-90 (localtime/lock), 112-146 (level indexing, vfprintf, `if(L.fp)` guard), 155-157 (unlock/return) (basis of S1/S2/S3/S7, bodies not read in full); headers with `extern "C"` (3 of 93 — basis of Suggestion 1). Also verified log.h ends with newline, no CRLF.

## Coverage statement
Read every line of `src/log.h`, lines 1-43 of 43 (1547 bytes), from numbered output; block table tiles 1-43 contiguously. Not verified: log.c function bodies in full (level filtering/bounds check at `log_log` entry — S7; NULL-fp guard, internal mutex and fatal-returns were verified from targeted lines), statements following the 20 `log_fatal` call sites, format/argument agreement at the 489 call sites, the actual build toolchain (MSVC vs MinGW/GCC — affects F4 severity), and whether worker threads log or setters ever race (S3). No coverage beyond `src/log.h` and the grep snippets above is claimed.

## Verification pass 1
- Source lines re-read: 43; findings checked: 10 (F1-F5, S1-S5) plus 6 suggestions; corrections: 11 — (1) header/F4 include counts fixed to 26 distinct `.c` files + `common.h`/28 hits; (2) F1 downgraded Medium to Low, `log_set_*` grep corrected to 11 hits, internal-mutex effect/fix; (3) F4 toolchain reasoning and rename-macro fix; (4) F5 moved/downgraded to S6, trivial one-off `strlen` example, dangling-`else`-safe gate fix; (5) S1 fatal-returns confirmed, misuse remains suspected (not promoted); (6) S2 NULL-fp shown safe/guarded and claim narrowed; (7) S3 replaced and downgraded Medium to Low (internal mutex disproves interleaving, residual setter/`localtime` race); (8) Suggestion 2 contract updated (no udata/lock ordering); (9) cross-file counts fixed (level constants 2 real uses, `log_set_*` 11 hits, no direct `log_log` caller, targeted log.c lines); (10) coverage statement updated for verified lock/NULL-fp/fatal-returns and remaining S7 bounds check; (11) coverage table 42-43 and finding IDs (F5 to S6, S7 added); false positives removed/downgraded: 2 claims removed — S3 original no-lock/interleaving claim and S2 NULL-fp crash claim (plus F5 classification downgrade, mechanism itself true); missed findings added: S7 (public `log_log` level/file/fmt contract); coverage fixes: 42-43 blank line + `#endif`, table IDs updated, table otherwise tiles 1-43 contiguously; remaining unverified: statements after the 20 `log_fatal` calls, format/argument agreement at 489 call sites, `log_log` entry bounds guard, MSVC-vs-GCC target, worker-thread logging/setter races, any hot-loop or side-effecting log argument.
