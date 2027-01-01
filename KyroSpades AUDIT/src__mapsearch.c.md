# Audit: src/mapsearch.c
- Lines/bytes: 205 lines, 5994 bytes.
- Role: Fetches the singleplayer map catalog (`maps.json` from `github.com/ngspades/maps`) once on a detached background thread, parses it with parson into a fixed-size in-memory entry list, and serves case-insensitive substring search by name/folder plus mode filtering to the HUD. Published entries are deliberately never freed or replaced so handed-out `name`/`folder` pointers stay valid after the mutex is dropped.
- Overall risk verdict: **Medium.** No memory-safety bug reachable with a well-formed catalog and the current caller, and the locking/publication logic is mostly careful. The real problems are around failure/ hostile-input behaviour: unbounded retry with no backoff (compounded by the per-frame caller), an 8 MiB body cap enforced only *after* the whole body is downloaded and buffered, and large allocation/CPU amplification from a still-legal 8 MiB body. Several silent-failure paths can leave the feature dead or flickering with no diagnostic.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1–18 | License header | GPL notice | OK |
| 19–37 | Includes, URL/mode/body-cap defines | Pulls httpclient/parson/log; `MAPSEARCH_MAX_BODY` 8 MiB with rationale comment | F2 (comment's claim not achieved) |
| 38–49 | `struct entry`, globals, mutex | Fixed 64/64/8×12-char fields; `entries`/`entry_count`/`state` under one mutex | F3, F6 |
| 50–122 | `fetch_thread` | HTTP GET, size check, copy+NUL-terminate, JSON parse, build entry list, publish under lock | F2, F3, F4, F5, F6, F8, S1, S2, S6 |
| 123–140 | `mapsearch_request` | Single-flight gate: only IDLE/FAILED → LOADING, spawns detached thread, create-failure → FAILED | F1, S2 |
| 141–147 | `mapsearch_state` | Locked state read | OK |
| 148–161 | `contains_nocase` | ASCII case-insensitive substring; empty needle matches | S4, S5 (perf) |
| 162–189 | `mapsearch_find` | Locked scan: mode exact-match, name/folder substring, fills `out[]` up to `max`, returns total | F6, F7, S4, S5 |
| 190–198 | `mapsearch_name` | Bounds-checked pointer into never-freed list, `""` out of range | OK given never-free invariant; S3 |
| 199–205 | `mapsearch_folder` | Same for folder | OK given invariant; S3 |

## Confirmed bugs

### [F1] Failed fetch retries with zero backoff; caller re-requests every frame — Severity: Medium; Category: logic / network abuse / UI state
- Location: lines 124–130 (gate), 116–118 (→ FAILED).
- Evidence: `if(state != MAPSEARCH_IDLE && state != MAPSEARCH_FAILED) return;` then immediately `state = MAPSEARCH_LOADING;` — no timestamp, attempt count, or cooldown anywhere in the file. The sole caller (`hud.c:9916`, immediate-mode HUD redrawn per frame) calls `mapsearch_request()` whenever the singleplayer panel is drawn and `!hud_sp_starting` (`hud.c:9915`), immediately before reading state (`hud.c:9919`).
- Why wrong: The instant a fetch fails, the next HUD frame starts another detached thread + HTTPS request. Retry rate is bounded only by failure latency. Fast failures (DNS error, connection refused/reset, TLS failure, instant 404/malformed JSON, oversized body) can repeat many times per second indefinitely while the panel is open.
- Trigger/specific case: Open singleplayer panel while offline, or after `maps.json` is moved/renamed (404), or GitHub rate-limits (403).
- In-game/runtime effect: Continuous thread spawn/TLS churn, bandwidth and battery burn, self-perpetuating GitHub rate-limiting; the red "Could not load the map list" label (`hud.c:9923-9927`) is normally never displayed at all: the next frame's request flips FAILED→LOADING before `mapsearch_state()` is read in that same frame (exceptions: a `pthread_create` failure sets FAILED after the request, and the label can show while `hud_sp_starting` suppresses the request), so the failure state is effectively unreadable. Oversized-body failures additionally spam `log_warn` (line 66) once per attempt.
- Suggested fix: Record `last_attempt` (monotonic) under the lock; in `mapsearch_request`, refuse FAILED→LOADING until e.g. 5 s after the last failure, doubling to a 60 s cap, reset on success. That also makes FAILED persist long enough to read.

### [F2] 8 MiB cap is checked only after the entire body is downloaded/buffered — Severity: Medium; Category: untrusted input / memory
- Location: lines 34–37 (comment), 53–55 (options), 63–65 (check).
- Evidence: Comment claims an oversized body "is refused before anything is allocated for it", but the check `if(res.body_size > MAPSEARCH_MAX_BODY)` runs after `httpclient_get` returns; only `opts.user_agent` is set — neither `opts.progress` nor `opts.should_abort` (`httpclient.h:50,55`) is used. `httpclient_get` is the in-memory variant ("stores the body in the response", `httpclient.h:84-86`; `body` is "Body of a memory request", `httpclient.h:66-68`) and its sink grows by unbounded doubling `realloc` (`httpclient.c:1013-1025`) — note `httpclient.h:28-29`'s "always buffers" line describes the other client, `src/http.h`, not this one, and redirects are followed by default (`max_redirects` default 5, `httpclient.h:43-44`), so the final body need not even come from GitHub.
- Why wrong: A broken/hostile endpoint (or redirect target) can stream an arbitrarily large body and the client will allocate all of it before line 65 ever runs. The cap only saves the extra copy+parse, not the download allocation the comment promises to prevent.
- Trigger/specific case: Endpoint/redirect serves e.g. a 2 GiB body (slowly or quickly); process OOMs or swaps during `httpclient_get`, state stuck at LOADING meanwhile.
- In-game/runtime effect: Memory exhaustion/crash from remote data, despite the apparent guard.
- Suggested fix: Wire both callbacks with a shared counter: `progress` records `transferred` and sets a flag past `MAPSEARCH_MAX_BODY`; `should_abort` returns that flag (it is asked before each piece is stored, `httpclient.h:52-54`), bounding overshoot to one chunk. Also consider lowering the cap (see F3).

### [F3] Legal 8 MiB body amplifies into hundreds of MB and a huge per-frame scan — Severity: Medium; Category: memory/CPU amplification, hot path
- Location: lines 65–94 (no entry-count cap), 174–186 (scan under lock); caller calls `mapsearch_find` every frame (`hud.c:9930`).
- Evidence: `list = calloc(n ? n : 1, sizeof *list);` with `n` = raw JSON array length and `sizeof(struct entry)` = 228 bytes (64+64+8×12+4). Nothing caps `n`, and parson has already built a node tree for every element before this.
- Why wrong (arithmetic): Within the allowed 8 MiB: `{},` repeats give ~2.80M elements → `calloc` request ≈ 637 MB (plus parson's per-object allocations during parse, themselves far larger than the body); minimal valid `{"name":"","folder":""},` (24 B) gives ~349k entries ≈ 80 MB published list; fully-populated 63-char entries (~150 B JSON) give ~55k entries whose name+folder substring scan (for entries passing the mode filter, which the HUD always applies) is ~7M char comparisons — repeated every HUD frame, under the mutex.
- Trigger/specific case: Compromised/buggy `maps.json` (or redirect target per F2) containing a giant array of tiny objects. If the giant `calloc`/parse fails instead, state → FAILED and F1 retries the whole expensive parse continuously.
- In-game/runtime effect: OOM, multi-second parse stall on the fetch thread, or a permanently huge catalog making every frame's search (and every `mapsearch_state`/`name` lock acquisition) hitch. The comment at line 34 says the real list is "a few hundred entries", so headroom is ~100×.
- Suggested fix: Cap entries (e.g. refuse/truncate past 4096, log it) *and* shrink `MAPSEARCH_MAX_BODY` toward reality (e.g. 1 MiB still allows thousands of maps); entry cap alone doesn't stop parson-tree amplification, body cap alone doesn't stop the 637 MB `calloc` at 8 MiB — do both.

### [F4] Empty/all-invalid catalog becomes permanently READY; empty name/folder accepted — Severity: Low; Category: logic / silently dead feature
- Location: lines 79–83, 94, 105–112; gate at 126.
- Evidence: Entries are skipped only when `!name || !folder` (NULL), so `""` passes; `ok = list != NULL;` regardless of `count`. `[]`, `[{},{}]`, or `[{"name":"","folder":""}]` therefore publish READY with zero usable maps, and READY blocks all future requests for the process lifetime.
- Why wrong: A truncated/temporarily-empty/wrong-shape-but-array response is indistinguishable from success and is never retried, unlike a non-array root which goes FAILED and retries (F1). An empty-folder entry is additionally a trap: clicking it sets `hud_sp_map` to `""` (`hud.c:9940`), which the HUD interprets as "Random" (`hud.c:9914`), so the selection silently does nothing.
- Trigger/specific case: Repo briefly serves `[]` during a reorganisation; player opens panel once, search shows "No map matches" until game restart.
- Suggested fix: Treat `count == 0` as failure (`ok = list && count > 0`), and skip entries with `!*name || !*folder`.

### [F5] All fetch failures except oversize are silent; `err` never read — Severity: Low; Category: ignored errors / observability
- Location: lines 58, 63, 68–69, 72–76, 94, 116–118.
- Evidence: `char err[256];` is passed to `httpclient_get` and never read or logged; network error, non-200 (including a hypothetical 201/204 that passes `httpclient_get` but fails `res.status_code == 200`), `malloc`/`calloc` failure, and JSON parse failure all collapse into FAILED with no log line. Only oversize logs (line 66) — and per F1, repeatedly.
- Why wrong: Undiagnosable in the field: "Could not load the map list" with nothing in the log distinguishing offline vs 404 vs rate-limit vs corrupt JSON vs OOM.
- Suggested fix: `err[0] = 0;` before the call, then one `log_warn` per failure with reason/status (rate-limited naturally once F1 backoff lands).

### [F6] Fixed-size fields silently truncate; mode list silently drops/crowds out modes — Severity: Low; Category: data loss / silently not working
- Location: lines 40–43, 84–91, 177–178.
- Evidence: `snprintf(e->name, 64, ...)`, `folder` 64, each mode 12, max 8 modes; return values ignored. Mode filter is exact `strcmp(e->modes[k], mode)`.
- Why wrong: A folder ≥64 chars is truncated into a *different* folder string handed to the server's `--map` (`mapsearch.h:42`), so the map fails to load or loads the wrong thing, with no signal. A mode name ≥12 chars can never match the full mode string, so that map is invisible under mode filtering. A 9th mode is dropped (if `ctf`/`babel` is listed 9th, the map never appears in the HUD, which only queries those two), and duplicate/empty mode strings waste the 8 slots and can crowd out real modes the same way. Duplicate catalog entries likewise waste the caller's 6 result slots.
- Trigger/specific case: Any catalog entry exceeding these undocumented limits; limits are not stated in `mapsearch.h`.
- Suggested fix: Skip (and log once) entries whose name/folder doesn't fit instead of truncating identity fields; dedupe modes and skip empty ones before counting toward 8; document limits in the header.

### [F7] `mapsearch_find` dereferences `out` without a NULL check — Severity: Low; Category: API robustness / crash (latent)
- Location: lines 163–165, 183–184.
- Evidence: `query` NULL is checked and `mode` NULL is explicitly handled (line 176), but `if(total < max) out[total] = i;` has no `out` check. `mapsearch.h:38-41` doesn't state whether `out` may be NULL for count-only queries.
- Why wrong: The natural count-only call `mapsearch_find(q, m, NULL, max)` with any `max > 0` segfaults on first match; `NULL, 0` happens to be safe, making the contract a trap. Current caller passes `found[6]` (`hud.c:9929-9930`), so not reachable today.
- Suggested fix: `if(out && total < max)` and document count-only usage in the header.

### [F8] Uninitialised `err` buffer is read by httpclient on connect failure — Severity: Low; Category: untrusted/uninitialised memory (latent)
- Location: lines 58, 63.
- Evidence: `char err[256];` is passed to `httpclient_get` without initialisation (contrast `hud.c:6379`, `char err[256] = {0};`). Nothing in `httpclient.c` zero-initialises it, and the connect path reads it: `if(sock == HTTPCLIENT_INVALID_SOCKET && err && !err[0])` (`httpclient.c:571`) to decide whether an error message is already set.
- Why wrong: On a connect failure (all addresses refused/unreachable) this reads uninitialised stack memory — technically UB and a sanitizer/MSan failure; a non-zero garbage byte also suppresses the "cannot connect" message. Practical impact today is nil only because this caller never reads `err` either (F5), which is why this is Low, not higher.
- Trigger/specific case: Open the singleplayer panel while offline / DNS resolves but every connect fails.
- Suggested fix: `char err[256] = {0};` (also the prerequisite for logging `err` per F5).

## Suspected issues / needs runtime test

### [S1] Publish branch mishandles the "already have a list" case it was written for — Severity: Low; Category: latent state-machine bug
- Location: lines 104–119. If `ok` and `entries` already set, the new list is freed but `state` is never set to READY (stays LOADING → `mapsearch_request` and `mapsearch_find` blocked forever). If `!ok` while a valid list exists, `state = MAPSEARCH_FAILED` makes `find` return 0 even though `name`/`folder` still serve the old list. The comment (106–108) explicitly anticipates "a later fetch", yet both outcomes are broken.
- Why only suspected: Currently unreachable — READY blocks new requests and LOADING is single-flight, so a second fetch can only start after FAILED, when `entries` is still NULL. It becomes live the moment anyone adds catalog refresh.
- How to test: Temporarily allow request from READY (or unit-test `fetch_thread` twice), succeed once, then succeed/fail again and observe state. Fix pre-emptively: on `ok && entries` set `state = MAPSEARCH_READY`; on failure only set FAILED if `!entries`.

### [S2] Detached thread has no shutdown/abort path — Severity: Low; Category: thread lifecycle
- Location: lines 51–122, 133–134; no `should_abort` set (contrast updater, which sets it so transfers "give up when the game is closing"). Default timeouts are 15 s connect / 30 s I/O (`httpclient.h:45`), per redirect hop.
- Concern: Quitting during a fetch leaves the thread running into process teardown, potentially calling `log_warn`/httpclient internals while other modules free globals; or, if exit waits on something the thread holds, a hang. Not verifiable from this file.
- How to test: Point the URL at a black-hole server (accept, never reply), open panel, quit immediately; repeat under ASan/TSan and check exit time/cleanliness.

### [S3] Remote `name`/`folder` strings are unsanitised — Severity: Low; Category: untrusted input
- Location: lines 84–85; consumed as HUD button label (`hud.c:9939`) and copied to `hud_sp_map` as the server's `--map` value (`hud.c:9940`, `mapsearch.h:42`).
- Concern: JSON strings may contain newlines/control/escape bytes (display corruption in the button) or a folder like `../../something` (meaning depends on downstream `--map` handling, not verified here). TLS to GitHub is the only integrity check; no signature/sha256 (`want_sha256` unused), and redirects may leave github.com (F2).
- How to test: Serve a fixture catalog with control chars in `name` and `../` in `folder`; observe HUD rendering and what the local server does with the folder.

### [S4] Search matching is ASCII-only, untrimmed, and mode match is case-sensitive — Severity: Low; Category: UX / silently no results
- Location: lines 149–161 (`tolower` per byte), 178 (`strcmp` for mode).
- Concern: Accented/UTF-8 map names won't case-fold (bytes ≥128 pass through `tolower` unchanged in the C locale; behaviour is locale-dependent generally). A query with leading/trailing space (`" dust "`, textbox is 48 chars, `hud.c:9838`) matches nothing. If the catalog ever writes `"CTF"`/`"Babel"`, mode filtering returns zero results while name search still looks case-insensitive — header examples (`mapsearch.h:39`) imply lowercase, but nothing enforces it.
- How to test: Fixture catalog with `"modes":["CTF"]` and an accented name; search from HUD.

### [S5] Whole scan runs under the mutex; `strlen(needle)` recomputed per entry — Severity: Low; Category: hot-path performance
- Location: lines 150, 168–187. `contains_nocase` is called up to twice per entry and re-`strlen`s the query each time; the lock is held for the entire scan, blocking `mapsearch_state`/`name`/`folder` and fetch publication.
- Concern: Negligible at the real catalog size (few hundred entries, ≤47-char query from HUD), but it is the mechanism that turns F3's giant catalog into per-frame hitches. Also `find` has no early exit once `total` exceeds `max` because it must return the full count — by design, but worth knowing.
- How to test: Fixture with 50k populated entries; profile frame time with panel open. Fix if needed: hoist needle length, or snapshot `entries`/`entry_count` under lock and scan unlocked (safe under the never-free invariant).

### [S6] Deeply nested JSON recurses in parson, capped at 2048 levels — Severity: Low; Category: untrusted input
- Location: lines 68–73. An 8 MiB body of `[[[[...]]]]` is handed to `json_parse_string`. Parson does cap nesting (`MAX_NESTING 2048`, `parson.c:65`, enforced at `parson.c:903-905`), so unbounded stack exhaustion is disproved; but parsing (`parse_value`/`parse_array_value`) and freeing (`json_value_free`/`json_array_free`, `parson.c:743-746,1579`) are recursive, so a ~2048-deep body still means thousands of nested frames on the detached fetch thread, whose stack size is the platform default. Embedded NUL bytes truncate the parse (fail-safe to FAILED, but silently per F5).
- Concern: Whether 2048 levels fit the smallest supported thread stack is unverified from this file.
- How to test: Local stub serving nested-array bodies up to ~2048 deep on each platform; watch for crash vs clean FAILED.

## Gameplay / physics / feel risks
No gameplay/physics code in this file. Feel/UX risks are the F1 loading/failed flicker (error message never readable, perpetual "Loading..."), F4's session-long dead search after an empty catalog, F6/S4's maps silently missing from results, and F3/S5 frame hitches with an oversized catalog. Result ordering is raw catalog order with no exact/prefix relevance ranking, and only the first 6 matches are reachable from the HUD ("keep typing", `hud.c:9945-9949`) — a broad query's 7th+ matches are undiscoverable except by guessing a narrower query.

## Suggestions (not bugs)
1. **Relevance order in `find`**: exact match, then prefix, then substring (stable within tier) so the 6 shown results are the likeliest. Benefit: search feels correct; risk: two-pass scan, still trivial at real sizes.
2. **Trim/collapse query whitespace** in `find` or the HUD textbox. Benefit: kills the S4 no-results trap; risk: minimal.
3. **Catalog refresh**: allow re-fetch after a TTL (e.g. panel reopen + 10 min) once S1's publish logic is fixed; currently the catalog is frozen for the process lifetime. Benefit: newly added maps appear; risk: needs the never-free invariant preserved (leak old list or refcount).
4. **Drop the body copy if the contract allows**: `httpclient.c` NUL-terminates `res.body` and updater parses it in place, but `httpclient.h` doesn't promise termination — either document the guarantee and parse in place (saves an 8 MiB copy at cap), or keep the copy and fix the line-64 comment. Risk: relying on an undocumented guarantee if only the comment changes.
5. **Shorter timeouts for this fetch** (e.g. 5 s/10 s like `hud.c:6375-6376`): a map list isn't worth 15 s+30 s×redirects of LOADING. Benefit: faster failure feedback (with F1 backoff); risk: slow connections fail where they'd have succeeded.
6. **Fixture-based tests** for `fetch_thread` parsing: empty array, all-invalid, oversized, truncated fields, duplicate modes, nested JSON (F3/F4/F6/S6). Benefit: locks in the edge-case behaviour; risk: needs a URL seam or parser extraction.

## Cross-file checks
- `mapsearch.h:20-46` — API contract: states, "fetched once", mode examples `"ctf", "babel"`, folder is "what the server's --map takes"; no documented field limits or `out==NULL` contract (F6, F7).
- `hud.c:9895-9955` — sole caller: `mapsearch_request()` per HUD frame (F1), `found[6]`, modes `"babel"`/`"ctf"`, name as button label, folder copied to `hud_sp_map`; `hud.c:9838-9840` buffer sizes (search 48, map/name 64).
- `httpclient.h:39-94` — options struct: `progress`/`should_abort` callbacks exist but unused here (F2, S2); default timeouts 15 s/30 s, redirects followed; `body_size` is `size_t` (so line 65 comparison and `body_size + 1` at line 68 are overflow-safe after the cap). `httpclient.c` snippets confirmed the memory sink's unbounded doubling `realloc` (`:1013-1025`), NUL termination of `res.body` (`:1635`), non-2xx failing the call (`:1545-1546`), and the `err[0]` read at `:571` (F2, F5, F8, suggestion 4).
- `parson.h:102,211` — `json_parse_string` / `json_array_get_count` signatures (`size_t` count); `parson.c:65,903-905` nesting cap (2048) and recursive parse/free checked for S6, other parser internals not audited.
- Arithmetic (entry size 228 B; 2.80M×228 ≈ 637 MB; 349k×228 ≈ 80 MB) computed from lines 39–44 and the 8 MiB cap.

## Coverage statement
Read all 205 lines of `src/mapsearch.c` (numbered output, single chunk). Cross-file consultation was limited to the snippets listed above; no other file was read in full. Not verified: parson parser robustness beyond its 2048 nesting cap, httpclient internals beyond the grepped lines (TLS verification, redirect policy details, chunk sizes), downstream handling of `hud_sp_map`/`--map` (S3), actual contents/size of the live `maps.json`, and any runtime behaviour (no execution; S1–S6 need the stated tests). The never-freed/never-replaced invariant that `mapsearch_name`/`folder` rely on was verified within this file only.

## Verification pass 1
- Source lines re-read: 205; findings checked: 13 (F1-F7, S1-S6), plus block-by-block hunt for missed issues.
- Corrections: 4 — (1) F1: caller is conditional on `!hud_sp_starting` (`hud.c:9915`), not unconditional, and the FAILED label is normally never shown (request precedes the same-frame state read), not merely shown for one frame; (2) F2: `httpclient.h:28-29` "always buffers" describes `src/http.h`, not httpclient — evidence re-cited to `httpclient.h:66-68,84-86` and the sink's unbounded doubling `realloc` (`httpclient.c:1013-1025`), core finding stands, cross-file bullet updated to match; (3) F3: ~7M-comparison scan qualified to entries passing the mode filter; (4) S6: parson caps nesting at 2048 (`parson.c:65,903-905`), so the "no depth limit" premise was wrong — section rewritten around the capped-but-recursive parse/free, cross-file/coverage statements updated.
- False positives removed/downgraded: none removed; S6 downgraded in premise/severity wording (Low, potentially crash → Low) as above. All other confirmed findings (F1-F7) verified for line numbers, reachability, and severity; F3 arithmetic re-checked (228 B/entry; ~2.80M×228 ≈ 637 MB; ~349k×228 ≈ 80 MB).
- Missed findings added: F8 (uninitialised `err[256]` read at `httpclient.c:571` on connect failure; Low/latent because `err` is ignored here).
- Coverage fixes: none needed — table tiles 1-205 contiguously; only added F8 to the 50-122 row's finding IDs.
- Remaining unverified: S1-S6 runtime behaviour as stated (incl. whether 2048-deep parson recursion fits every platform's default thread stack), downstream `--map` handling (S3), live `maps.json` contents, httpclient TLS/redirect internals beyond the grepped lines.
