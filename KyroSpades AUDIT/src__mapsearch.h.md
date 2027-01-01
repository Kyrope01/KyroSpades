# Audit: src/mapsearch.h
- Lines/bytes: 46 lines, 1622 bytes. Role: public interface for a background-fetched remote map catalog (`ngspades/maps` `maps.json`) used to pick a singleplayer map by name: a 4-state fetch state machine, a substring+mode search returning catalog indexes, and name/folder accessors for those indexes. No executable code, types beyond one enum, or macros beyond the include guard.
- Overall risk verdict: **Low direct/contract risk, with one Medium retry issue (F5).** Nothing here can crash by itself. Grep context from `mapsearch.c` shows the implementation already guards the main crash paths (mutex, READY gating, `""` for out-of-range indexes, catalog never replaced), so F1/F2 are Low documentation-contract gaps, not Medium crash risks for the known caller. The unthrottled FAILED retry (F5) is the substantive behaviour issue.
- Findings: 5 confirmed (F1-F5: 1 Medium, 4 Low), 1 suspected (SUS2). SUS1 was promoted to F5 and SUS3 removed in verification pass 1 (see log).

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-18 | License header | GPL-3.0-or-later notice | OK |
| 19-24 | Blank, include guard, `#include <stddef.h>`, blank | `MAPSEARCH_H` guard; provides `size_t` | OK; S4 |
| 25-27 | Module comment + blank | Catalog source, fetched once in background, purpose | OK; background thread implied but never specified again — F2 |
| 28-34 | `enum mapsearch_state` + blank | IDLE / LOADING / READY / FAILED | OK; F4 (name reuse), S3 |
| 35-37 | `mapsearch_request`, `mapsearch_state` decls | Start fetch if not run/failed, never blocks; poll state | F2, F5, S2 |
| 38-41 | `mapsearch_find` decl + comment | Case-insensitive substring on name/folder + mode filter; fills `out[]` up to `max`, returns total matched | Return-total semantics well documented; F1, F3 |
| 42-44 | `mapsearch_name`, `mapsearch_folder` decls | Display name; folder string for server `--map` | F1, F2, SUS2 |
| 45-46 | Blank + `#endif` | Closes guard | OK |

## Confirmed bugs
These are confirmed as defects in the header's stated contract (the only thing this file defines), except F5, whose retry behaviour is also confirmed by grep context from the implementation and caller. Where `mapsearch.c` grep context disproves a runtime trigger, that is stated in the finding and the severity reflects it.

### [F1] Nullability, bounds, and failure returns are unspecified for some pointer/index parameters — Severity: Low; Category: API contract; Location: lines 38-44
Evidence: `size_t mapsearch_find(const char* query, const char* mode, size_t* out, size_t max);` and `const char* mapsearch_name(size_t index);` with comments covering only the happy path.
Why wrong: The header never says whether `mode==NULL` means "match all" or is forbidden (only `""` is defined, and only for `query`); whether `out==NULL` with `max==0` is a legal count-only query or `out==NULL` with `max>0` is checked; what `mapsearch_name/folder` return for an out-of-range index or before READY; or whether their return is ever NULL. There is also no count accessor, so a caller cannot bounds-check an index itself. Mitigations verified in implementation grep context (not stated in the header): `mapsearch_find` returns 0 for `query==NULL` (`mapsearch.c:163-165`) and unless READY (`mapsearch.c:169-172`); `mapsearch_name/folder` return `""` for an out-of-range index (`mapsearch.c:193-202`); the published catalog is never freed or replaced (`mapsearch.c:109-115,191-192`), so the previously hypothesised stale-index-across-reload trigger does not occur. The `mode`/`out` handling inside the find loop was not in grep context and remains unverified.
Trigger/specific case: A new caller following only this header passes `mapsearch_find("", NULL, NULL, 0)` to count all maps, or `out==NULL` with `max>0`. The existing caller does neither: it gates on READY, passes `"ctf"`/`"babel"` literals and `found[6]`, and uses only indexes from `mapsearch_find` (`hud.c:9928-9941`).
In-game/runtime effect: At most a crash/undefined result for those unspecified inputs in a hypothetical new caller; no effect on the known caller, and no NULL return from name/folder in the current implementation.
Suggested fix: Document the guarantees the implementation already provides and pin down the rest, e.g. "`query==NULL` returns 0; `mode` must be non-NULL [or NULL = any mode]; `out` may be NULL iff `max==0`; `find` returns 0 unless READY; name/folder return `""` (never NULL) for any invalid index" — and add guards in `mapsearch.c` for `mode`/`out` if absent.

### [F2] Threading, state-gating, and returned-pointer lifetime are unspecified despite a background fetch — Severity: Low; Category: concurrency / lifetime contract; Location: lines 25-26, 35-44
Evidence: "fetched once in the background" (25-26), "Never blocks" (35); no statement of which thread may call what, whether `find`/`name`/`folder` may be called while LOADING/FAILED, or how long `const char*` results stay valid.
Why wrong: A background fetch implies another thread mutates the catalog and `state` while the UI thread polls, so the guarantees belong in the header. Verified implementation mitigations (grep context): a mutex guards state/catalog access (`mapsearch.c:49,124-147,163-202`), `find` returns 0 unless READY (`mapsearch.c:169-172`), `mapsearch_request` is a no-op once LOADING/READY (`mapsearch.c:124-130`), and the published list is never freed or replaced (`mapsearch.c:109-115,191-192`). The previously hypothesised triggers — cached name/folder pointer dangling after a retry replaces the catalog, and `find` reading a half-built catalog during LOADING — are therefore disproved for the current implementation. What remains is that a caller cannot learn any of this (or result-ordering stability) from the header; the one caller gates on READY and `snprintf`-copies immediately (`hud.c:9928-9941`).
Trigger/specific case: A future implementation change (e.g. refreshing the catalog) silently breaks callers that assumed the current lifetime, or a new caller needlessly copies/defends because no guarantee is stated.
In-game/runtime effect: None with the current implementation and caller; maintenance/contract risk only.
Suggested fix: Document the existing guarantees: "Thread-safe to call; `find` returns 0 unless READY; once READY the catalog and name/folder pointers stay valid for the life of the process; result order is catalog order and stable while READY" (confirm ordering in the find loop first).

### [F3] Match semantics are only half-defined: mode case/empty/unknown, query folding scope — Severity: Low; Category: logic / feature silently not working; Location: lines 38-40
Evidence: "`query` (any case; `\"\"` is every map) and that play `mode` (`\"ctf\"`, `\"babel\"`, ...)".
Why wrong: Case-insensitivity is promised for `query` but not for `mode` (is `"CTF"` 0 results?); empty/NULL mode is undefined (all maps? none? — contrast query's explicit `""`); an unknown mode presumably returns 0 but isn't stated; "any case" doesn't say ASCII-only vs Unicode folding, nor whether whitespace is trimmed or multi-word queries match as one substring. A map whose catalog entry lists no modes can seemingly never be found through this API, also unstated.
Trigger/specific case: Mode string sourced from config/UI with different casing, or a player searching a non-ASCII map name in different case, silently gets an empty list and concludes the map doesn't exist.
In-game/runtime effect: Empty picker / unfindable maps, no error surfaced.
Suggested fix: One sentence pinning mode comparison (recommend case-insensitive exact match, `""`/NULL = any mode), folding scope (ASCII), and trimming/substring rules.

### [F4] Enum tag and function share the name `mapsearch_state`; no `extern "C"` — Severity: Low; Category: portability; Location: lines 28, 37
Evidence: `enum mapsearch_state { ... };` … `enum mapsearch_state mapsearch_state(void);`
Why wrong: Legal C (tag vs ordinary namespace) and current callers are `.c`, so this works today. But the function name hides the type name for any bare `mapsearch_state` use, and in a C++ translation unit the type is only reachable via the elaborated specifier while the unguarded declarations also get C++ linkage, causing link errors if ever included from C++ (e.g. a test harness or tool).
Trigger/specific case: Including the header from a `.cpp` file or writing `mapsearch_state s = mapsearch_state();` in C++.
In-game/runtime effect: None in the current C build; build/link breakage for future C++ consumers.
Suggested fix: Rename the getter (e.g. `mapsearch_get_state`) or the enum (e.g. `mapsearch_status`), and wrap declarations in `#ifdef __cplusplus extern "C" { ... }`.

### [F5] (promoted from SUS1) `mapsearch_request()` after FAILED retries with no throttling/backoff — Severity: Medium; Category: state machine / resource use; Location: lines 35-36
Evidence: "Starts the fetch when it has not run (or failed before). Never blocks." No throttling/backoff is promised. Implementation grep context confirms none exists: `mapsearch_request` immediately moves IDLE/FAILED to LOADING and spawns a fetch thread, with no timestamp or minimum interval (`mapsearch.c:124-140`). The sole caller invokes it unconditionally before polling state on each UI draw of the picker (`hud.c:9916-9919`).
Why wrong: After a failure, the next UI draw restarts the fetch at once. Fast failures (offline/DNS/HTTP error) therefore repeat as fast as each attempt completes — repeated thread/socket churn and log spam — and because the request runs before the state poll, the FAILED branch (`hud.c:9923-9926`) is only observable if a failure lands between `mapsearch_request()` and `mapsearch_state()` in the same draw; otherwise the UI shows LOADING (`hud.c:9920-9922`) and the error message effectively never settles. Exact redraw frequency was not verified, but the absence of any throttle and the unconditional caller request are confirmed.
Trigger/specific case: Open the singleplayer map picker with network disabled / the catalog URL blocked and leave it open.
In-game/runtime effect: Repeated network attempts and thread spawns while the picker is open; "Loading the map list..." instead of a stable failure message.
Suggested fix: Add a minimum retry interval/backoff in the implementation (or only request on picker open / explicit retry) and document it in the header, so FAILED stays observable between retries.


## Suspected issues / needs runtime test
### [SUS2] Remote-catalog strings flow to UI and server `--map` with no stated sanitization — Severity: Low (suspected); Category: untrusted input / injection; Location: lines 25-26, 42-44
Evidence: Name/folder come from a remote `maps.json`; folder is explicitly "what the server's --map takes".
Why suspected: The header gives no guarantee on length, control characters, invalid UTF-8, leading `-` (option injection if passed as an argv element), path separators/`..`, or shell metacharacters (if any launch path builds a shell string). Length is bounded in the implementation: entries hold `name[64]`/`folder[64]` (`mapsearch.c:39-42`) filled via `snprintf` (folder at `mapsearch.c:85`), and the known caller also copies into fixed buffers with `snprintf` (`hud.c:9940-9941`), so overflow is handled; but truncation could silently produce a wrong/nonexistent folder, no charset/path sanitization was visible in grep context, and downstream use was not traced.
How to test: Serve a doctored `maps.json` with folders like `-h`, `../../etc`, `a b; rm`, very long and non-UTF8 names; observe picker rendering and exactly how the singleplayer server is exec'd. Fix: validate/allowlist folder charset at parse time and document the guarantee here.

## Gameplay / physics / feel risks
No physics, input, timing, or rendering code in this header — N/A directly. Indirect feel risks only: picker emptiness from F3, and retry flicker/spam plus a never-settling failure message from F5.

## Suggestions (not bugs)
- [S1] Add `size_t mapsearch_count(void)` (0 unless READY): enables bounds-checking, enumerating all maps regardless of mode, and tests. Low effort/risk.
- [S2] Expose failure reason (e.g. `const char* mapsearch_error(void)` or a FAILED sub-state) so the UI can distinguish offline vs HTTP vs parse errors instead of one generic message. Low effort.
- [S3] Add a trailing `MAPSEARCH_STATE_COUNT` sentinel (and consider explicit values) for exhaustive-switch checks and array sizing. Trivial.
- [S4] Prefix the include guard with the project name (e.g. `KYROSPADES_MAPSEARCH_H`) to avoid collision with any other `mapsearch.h`. Trivial; churn only.
- [S5] Document result ordering (catalog order vs sorted by name) and consider sorting by display name for a picker list; benefit is predictable UX, risk is changing current list order. Needs product decision, hence suggestion not bug.

## Cross-file checks
Grep-only (no whole files read), for `mapsearch` / `MAPSEARCH` under `src/` (44 matching lines, including this header and `CMakeLists.txt:199` building `mapsearch.c`):
- `hud.c:69` include; `hud.c:9916-9941` — sole caller: requests unconditionally, polls state, gates search on READY, `mapsearch_find(..., found, 6)`, passes `mapsearch_name` to a button and `snprintf`-copies name/folder. Used to judge F1/F2/F5.
- `mapsearch.c` grep context — mutex at `:49`; catalog published once and never replaced (`:109-115`), fetch failure sets FAILED (`:116-118`); `mapsearch_request` `:124-140` (no throttle), `mapsearch_state` `:142-147`, `mapsearch_find` head `:163-172` (NULL query → 0, non-READY → 0), `mapsearch_name/folder` `:191-202` (`""` out of range, pointers stay valid); fixed `name[64]`/`folder[64]` entries `:39-42`. Bodies between grep hits were not read.
- No other callers found; no C++ includers found (relevant to F4 severity).

## Coverage statement
Read all 46 lines (1-46) of `src/mapsearch.h` from numbered output; block table tiles 1-EOF contiguously with no gaps. Cross-file evidence is limited to the grep hits listed above. Could NOT verify: the `mapsearch_find` loop body (mode comparison/case, `out==NULL` handling, result ordering), JSON parse-time sanitization between grep hits, how the copied folder string is ultimately passed to the server, and the exact picker redraw frequency — hence SUS2 remains suspected and F5's retry rate is bounded by failure latency × redraw rate rather than a measured number.

## Verification pass 1
- Source lines re-read: 46; findings checked: 7 (F1-F4, SUS1-SUS3) plus 5 suggestions (S1-S5, all concrete and retained).
- Corrections: (1) coverage table retiled to 1-46 contiguously (blank lines 24, 27, 34 were unassigned) and its finding IDs fixed (35-37 wrongly cited "F3 (suspected retry)", now F2/F5/S2; 42-44 now cites SUS2); (2) verdict and finding counts updated to match the body; (3) F1 downgraded and its stale-index/NULL-return trigger corrected using implementation grep context; (4) F2 downgraded and its dangling-pointer/half-built-catalog triggers corrected likewise; (5) SUS1 promoted to confirmed F5; (6) SUS3 removed (see below); (7) SUS2 annotated with the verified 64-byte entry bound; (8) cross-file checks, gameplay risks, and coverage statement updated with the verified implementation mitigations and the actual grep hit count.
- False positives removed/downgraded: SUS3 (stale index/ordering across reloads) removed — disproved: `find` returns 0 unless READY, request is a no-op once READY, and the published catalog is never freed/replaced, so no index can go stale or reorder. F1 and F2 downgraded Medium → Low (contract gaps remain; crash/UAF triggers disproved for current implementation/caller).
- Missed findings added: none (F5 is a promotion, not a new finding). Re-scan of all blocks found no other header-level defect beyond F1-F5/SUS2 and suggestions S1-S5.
- Coverage fixes: ranges 19-23→19-24, 25-26→25-27, 28-33→28-34 so the table tiles 1-46 with no gaps; finding-ID references corrected as above.
- Remaining unverified: `mapsearch_find` loop body (`mode`/`out` NULL handling, mode case-sensitivity for F3, result ordering), parse-time sanitization of remote strings (SUS2), downstream server `--map` exec path, exact UI redraw frequency / measured retry rate for F5, and any C++ consumer for F4.
