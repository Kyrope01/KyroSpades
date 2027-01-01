# Audit: src/updater.h
- Lines/bytes: 152 lines, 5570 bytes. Role: public interface for the background in-game updater — state enum, local/remote build identity, HUD status snapshot, lifecycle/request functions, and pure helpers (timestamp parsing, asset matching, newer-release decision). No implementation, macros beyond the include guard, or inline code.
- Overall risk verdict: **Low in this file, Medium contract risk.** Nothing here can crash by itself; the hazards are underspecified thread/lifetime/null contracts around a worker thread, a contradictory newer-than specification, and `long` timestamps on a supported Windows target. Actual memory/thread safety lives in `updater.c` (separate audit).

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-18 | License header | GPL notice, KyroSpades | OK |
| 19-23 | Include guard + `<stddef.h>` | Guard; `size_t` for status fields | OK; S3, Suggestion 1 |
| 24-36 | Design comment | GitHub rolling-tag release, SHA-256 verify, commit identity | OK; context for F3/F6 |
| 37-48 | `updater_state` enum | IDLE..FAILED, 8 states, implicit values | OK; F5 |
| 49-58 | `updater_local_build` | `commit[64]`, `commit_time`, `build_time` (`long`) | F1, F6, S5 |
| 59-70 | `updater_remote_build` | `commit[64]`, `have_commit`, `release_time`, `build_time` | F1, F6, S5 |
| 71-85 | `updater_status` | state, `has_update`, progress, byte counts, `release[128]`, `message[256]` | F5, S4, S5 |
| 86-102 | `updater_init/deinit/request_check/request_update/delay_check_after_update` | Worker lifecycle and requests, all `void` | F4, S1 |
| 103-113 | `updater_request_exit/exit_requested` | Worker asks main loop to close; polled flag | S1 |
| 114-127 | `updater_get_status/release_page_url/can_install/platform_key` | Snapshot copy; URL/platform strings | S1, S2 |
| 128-134 | `updater_local_identity/parse_timestamp` | Borrowed identity pointer; GitHub time to `long` | F1, F2, S1, S2 |
| 135-150 | `updater_asset_matches_platform/release_is_newer` | Asset-name pattern match; update decision spec | F3, S1, S4 |
| 151-152 | `#endif` | Closes guard | OK |

## Confirmed bugs
### [F1] Timestamps use `long`, 32-bit on Windows — Severity: Low; Category: portability/overflow; Location: lines 55, 57, 67, 69, 134
Evidence: `long commit_time;` … `long updater_parse_timestamp(const char* text);` and line 125 lists `"windows"` as a platform.
Why wrong: Windows LLP64 keeps `long` 32-bit even in 64-bit builds, so unix times overflow in Jan 2038 (and any malformed/far-future remote timestamp overflows sooner, with signed-overflow UB wherever the arithmetic is done). Other fields carefully use `size_t`/`double`; time is the odd one out.
Trigger: build/release/commit time after 2038-01-19, or untrusted GitHub JSON with a year-9999 date reaching the parser.
Effect: wrapped/negative times feed the F3 fallback comparison → spurious or suppressed update prompt; possible UB in parser arithmetic.
Suggested fix: `int64_t` (include `<stdint.h>`) or `time_t` for all five places consistently; clamp/reject out-of-range parsed years.

### [F2] `updater_parse_timestamp` error sentinel collides with a real time; accepted grammar unspecified — Severity: Low; Category: API/edge case; Location: lines 132-134
Evidence: `Returns 0 when the text cannot be understood.`
Why wrong: 0 is also `1970-01-01T00:00:00Z`, and pre-epoch times are negative/ambiguous. Only the `...Z` shape is shown: offsets (`+02:00`), fractional seconds, leap second `:60`, and invalid dates (Feb 30) are neither promised nor rejected in the contract, yet the input is remote JSON.
Trigger: GitHub format variation or malformed `published_at`.
Effect: caller cannot distinguish "unknown" from epoch; silently treated as ancient release (suppressing an update) or, if a caller checks `< 0`, misclassified.
Suggested fix: `int updater_parse_timestamp(const char* text, int64_t* out)` returning success; document exact grammar and range validation.

### [F3] `updater_release_is_newer` spec is self-contradictory on commit-vs-time precedence — Severity: Medium; Category: logic/specification; Location: lines 141-150
Evidence: `When both commits are known they decide the answer: the release is only newer when it was built from a different commit.` vs `they also keep a build that is newer than the published release (a local development build) from being told to update.`
Why wrong: a local dev build is normally on a *different* (newer) commit, so sentence 1 says "update" and sentence 2 says "don't". Likewise a rollback/re-publish of an older commit differs from local. The header never states the tie-break (e.g. different commit AND remote build_time > local commit_time), which is the single most safety-relevant decision in the updater (downgrade-as-update).
Trigger: dev build ahead of release; release rolled back; commit known but timestamps 0/unknown (lines 54-57 allow 0).
Effect: depending on which sentence `updater.c` implements, users get downgrade prompts (losing fixes, possibly re-offered forever) or the documented behaviour is false. Cannot be resolved from this header.
Suggested fix: state the exact truth table in the comment, e.g. "newer iff commits differ and (either time unknown or remote build_time > local commit_time); equal commits never newer", and unit-test ahead/behind/equal/unknown-time cases.

### [F4] Lifecycle/request API is silent and partially undefined — Severity: Low; Category: ignored errors/state machine; Location: lines 87-102
Evidence: all five functions return `void`; only `Calling it twice is harmless` (init) and deinit `waits for it to finish` are specified.
Why wrong: thread-creation failure in `updater_init`, `updater_request_update` with no update available / already downloading / before init / after deinit, double `updater_deinit`, init-after-deinit, and `updater_delay_check_after_update` called after the first check (duration and repeat-call effect also unstated, lines 99-102) have no defined result and no error channel.
Trigger: resource exhaustion at startup; HUD double-click; shutdown ordering change.
Effect: update feature silently never works, or a request is silently dropped — indistinguishable from "up to date" in the UI.
Suggested fix: document each no-op case explicitly (or return `int` success), define delay duration/repeat semantics, and state legal call ordering.

### [F5] `has_update` semantics conflict with `state` — Severity: Low; Category: logic/UI state; Location: lines 73-76 (cross-file `updater.c:119`)
Evidence: header: `/* Whether a newer release is available. */ int has_update;` Implementation snippet: `has_update = (state == UPDATER_AVAILABLE || state == UPDATER_DOWNLOADING || state == UPDATER_INSTALLING);`
Why wrong: after a failed download (`UPDATER_FAILED`) a newer release is still known/available but `has_update` flips to 0; during DOWNLOADING it is 1 though no longer merely "available". Two sources of truth invite HUD code to hide the retry/update button exactly after failure.
Trigger: download/install failure, then HUD keys visibility off `has_update` rather than `state == FAILED`.
Effect: user cannot retry from the expected affordance (HUD snippet at `hud.c:7001` does special-case FAILED, mitigating this today).
Suggested fix: define `has_update` as "known newer release exists, including FAILED/INSTALLED-pending" or rename/document it as "update in progress or offered"; prefer deriving UI from `state` alone.

### [F6] `commit[64]` cannot hold a SHA-256 git hash — Severity: Low; Category: buffer size/future-proofing; Location: lines 53, 63
Evidence: `char commit[64];` in both identity structs.
Why wrong: 64 bytes hold 63 chars + NUL. SHA-1 (40) fits, but SHA-256 repositories use 64 hex chars needing 65 bytes; truncation then makes distinct commits sharing a 63-char prefix compare equal (or a truncated remote never equal an untruncated local, depending on fill code) in the F3 decision. Local unknown is `"?"` (line 52) while remote unknown is empty + `have_commit` (lines 62-65) — asymmetric sentinels that a future caller can easily cross-compare.
Trigger: repo migration to SHA-256, or any non-git 64-char build id.
Effect: missed or perpetual update offer.
Suggested fix: `char commit[65]` (or 128), one shared unknown convention, and state NUL-termination guarantee here.

## Suspected issues / needs runtime test
### [S1] Thread-safety and NULL contracts are nowhere stated — Severity: Medium (suspected); Category: concurrency/null deref; Location: lines 88-150
Evidence: design comment says the check runs `in the background` (line 27) and exit is polled (lines 104-113), but no function says which thread may call it. `updater_get_status(updater_status* status)`, `updater_parse_timestamp(const char*)`, `updater_asset_matches_platform(const char*, const char*)`, `updater_release_is_newer(const ..., const ...)` never say NULL is allowed or forbidden.
Why suspected: if `exit_requested`/`get_status` read plain non-atomic state written by the worker, that is a C data race (UB, stale reads on weak-memory ARM/Android/iOS); if helpers deref unchecked, a NULL JSON field crashes. Cross-file: the one asset-match caller guards `!name` (`updater.c:552`), suggesting NULL is a real input the header should address.
Test: read `updater.c` synchronisation for the flag/snapshot; run TSan build through check→download→exit; call each helper with NULLs in a unit harness.
Suggested fix: document "callable from any thread / main thread only", atomicity of the snapshot, and NULL behaviour (ideally handle NULL defensively in pure helpers).

### [S2] Borrowed-pointer lifetime/ownership unspecified — Severity: Low (suspected); Category: lifetime; Location: lines 120, 127, 130
Evidence: `const char* updater_release_page_url(void);` `const char* updater_platform_key(void);` `const updater_local_build* updater_local_identity(void);` with no lifetime note.
Why suspected: `updater_local_identity` returns a pointer to a file-static (`updater.c:226,228`); `const` is shallow and nothing promises it is immutable after init or valid after `updater_deinit`. Current HUD use passes the URL straight to `window_open_url` (`hud.c:6987`), which is safe only if that copies/opens synchronously.
Test: check whether identity is written after init (race with readers) and whether any caller stores the pointers.
Suggested fix: comment "static storage, never freed, do not free; identity immutable after init" — or copy-out like `updater_get_status`.

### [S3] No `extern "C"` guard — Severity: Low (suspected); Category: portability; Location: lines 20-23, 151-152
Evidence: plain C declarations inside `#ifndef UPDATER_H`.
Why suspected: including this header from any C++ TU (platform glue for macOS/Android/iOS is the usual place) mangles every symbol and fails to link. All current includers found are `.c` (`main.c:66`, `hud.c:90`, `updater.c:20`), so it is latent, not live.
Test: compile a one-line `.cpp` including the header and linking `updater_init`.
Suggested fix: standard `#ifdef __cplusplus extern "C" { ... } #endif` wrapper.

### [S4] Asset matching and progress edge cases undefined — Severity: Low (suspected); Category: untrusted input/UI; Location: lines 77-80, 136-139
Evidence: `progress` is `0 to 1` with `size_t downloaded; size_t total;`; asset name `is matched by pattern and never compared exactly`, pattern unstated, `platform` any string, case rules unstated.
Why suspected: `total == 0` (unknown length / chunked response) leaves progress undefined (0, 1, or NaN from 0/0 in the implementation) for the HUD bar; substring-style matching could accept a wrong/arch-ambiguous asset (e.g. name containing both platform and another arch) — SHA-256 verification (line 30) limits this to installing a wrong-platform build that then fails to run, not arbitrary code. `size_t` is 32-bit on 32-bit targets, capping counts at 4 GiB.
Test: feed asset lists with decoy names (`...linux...windows...`, uppercase, `.sig`/checksum files) and a download with no Content-Length; observe selection and progress value.
Suggested fix: document pattern/case, unknown-total convention (`total==0`, progress 0), and clamp progress to [0,1] finite.

### [S5] Fixed string fields: termination/truncation unstated — Severity: Low (suspected); Category: buffer/encoding; Location: lines 53, 63, 82, 84
Evidence: `char release[128]; char message[256];` copied wholesale into the HUD snapshot (`hud.c:6978-6979`).
Why suspected: header never guarantees NUL-termination within the array or what truncation does; a `strncpy`-style fill of an exactly-full remote release name/error would leave the HUD reading past the field into `message`/beyond. Byte-wise truncation can also split a UTF-8 sequence in a remote-supplied name, garbling rendering.
Test: longest-possible release name/message (>127/>255 bytes, multibyte at the cut) through a fake API response; check termination (ASan/Valgrind) and rendering.
Suggested fix: state "always NUL-terminated, truncated on a UTF-8 boundary" in the field comments and enforce at fill sites.

## Gameplay / physics / feel risks
N/A directly — no gameplay, physics, input, or rendering code. Indirect feel risks are F5 (update/retry button visibility after failure), S4 (progress bar with unknown total), and F4 (silently dead update button); the exit path (lines 104-113) is correctly designed to let the main loop close the game rather than exiting from the worker.

## Suggestions (not bugs)
1. Rename guard to a project-unique `KYROSPADES_UPDATER_H` (lines 20-21): avoids collision with any vendored `updater.h`; trivial effort/risk.
2. Use `int`→`bool` (`<stdbool.h>`) for `have_commit`/`has_update`/`can_install`/`exit_requested` and give enum values explicit numbers if state is ever logged/persisted: clearer contracts, small churn.
3. Expose the delay/interval constants or at least the delay duration in the `updater_delay_check_after_update` comment (lines 99-102) so callers can reason about the post-update window.
4. Note that `updater_local_identity`/`updater_platform_key` currently have no external callers (only `updater.c` itself) — either document them as test/internal surface or move them to a private header to shrink the API.

## Cross-file checks
One batched grep over `src/` for every declared symbol/type (signatures and call sites only; no other file read in full):
- `updater.c:194,207,228,232,246,250,257,1898,1924,1936,1942,1949,1958,1964,1970` — every declaration has a matching definition; no signature drift found.
- `updater.c:119` — `has_update` formula, basis of F5. `updater.c:226,228` — static identity storage, basis of S2. `updater.c:254` — `can_install` excludes `"ios"` at that line (full condition not inspected). `updater.c:552` — caller NULL-guards asset name (S1). `updater.c:372,454,538,540,574` — timestamp parser fed from parsed fields (F1/F2 relevance). `updater.c:706` — sole `release_is_newer` caller, stack structs (F3).
- `main.c:66,1980,2332,2793,2904,2929` — init/deinit/delay/exit-poll call sites. `hud.c:90,6978-7004` — status snapshot, can-install/request/FAILED handling (F5 mitigation). Includers are all `.c` (S3).

## Coverage statement
Read lines 1-152 in full (entire file, single numbered dump); block table tiles 1-EOF with no gaps. Cross-file evidence is grep snippets listed above only. Could NOT verify: implementation behaviour in `updater.c` (synchronisation, NULL handling, parser arithmetic, matching pattern, fill/truncation code), HUD rendering of progress/strings, or build-system facts (whether any C++ TU or 32-bit target exists) — findings depending on those are labelled Suspected with tests.
