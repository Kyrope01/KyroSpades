# Audit: src/smoke_ext_intro.h

- Lines: 40; bytes: 1411.
- Role: Public interface for the Tower Defense intro page. It defines the parsed-block kind enum, fixed caps (40 pieces, 640-byte text), the piece struct, and four functions: lazy availability/load, indexed piece access, a destructive "page requested" flag read, and `/tips` chat interception. All parsing, storage, and state live in the corresponding `.c` file; this header contains no executable code.
- Overall risk verdict: **Low.** The header is self-contained, guarded, and its contracts are mostly honoured by the implementation (verified by targeted cross-file greps). No confirmed bug was found in these 40 lines. The residual risks are contract underspecification (including the documented `Store/intro.txt` path differing from the implementation's `TowerDefense/store/intro.txt`, S5) and one design gap: the page is parsed once with no invalidation/reset entry point, so a pak change during the process lifetime may leave a stale page (S1).

## Block-by-block coverage

| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1–6 | File comment | Documents purpose: pak `Store/intro.txt` parsed once into HUD blocks; raised once per match and on `/tips`, which never reaches the wire; licence note. | OK; "parsed once" is the root of S1; documented path is S5 |
| 7–10 | Include guard + `#include <stdbool.h>` | Guard `SMOKE_INTRO_H`; pulls in `bool` for the declarations below. Self-contained. | OK; no `extern "C"` (Suggestion 2) |
| 11–16 | `enum smoke_intro_kind` | `WORDS=0`, `HEADING`, `CARD` block kinds with per-value comments. Zero value is the safe default for a zero-initialised piece. | OK |
| 17–19 | `SMOKE_INTRO_MAX 40`, `SMOKE_INTRO_TEXT_MAX 640` | Fixed caps on piece count and per-piece text bytes. | S3 (silent truncation undocumented) |
| 20–24 | `struct smoke_intro_piece` | `unsigned char kind` (commented as the enum) plus `char text[640]`, documented NUL-terminated. Approx. 641 bytes/piece, ~25.6 KB for a full static array — acceptable. | OK; S3 (text cap); kind typing is Suggestion 1 |
| 25–28 | `smoke_ext_intro_available(void)` | Comment: loads `Store/intro.txt` on first use; true iff pak ships a page with ≥1 block. | S1, S4, S5 |
| 29–31 | `smoke_ext_intro_get(int index)` | Returns parsed piece in file order; `NULL` past the end. `const` return prevents mutation through the API. | S2 (negative index, lifetime unstated) |
| 32–34 | `smoke_ext_intro_take_request(void)` | Reads back the flag set by `/tips`. Name implies destructive read; comment does not state that it clears. | S2 |
| 35–38 | `smoke_ext_intro_intercept_chat(const char* text)` | True when text is the `/tips` command (surrounding spaces forgiven) and a page exists; caller then keeps it off the wire. | S2, S4 |
| 39–40 | Blank line + `#endif` | Closes the include guard. | OK |

## Confirmed bugs

None found. Confidence basis: the file is declarations-only (no logic, allocation, arithmetic, or I/O to fault); the guard, `bool` include, enum values, and struct layout are all well-formed C; and targeted greps of the implementation and callers showed the stated contracts being honoured — `smoke_ext_intro_get` bounds-checks both ends, `smoke_ext_intro_intercept_chat` NULL-checks its argument, the parser respects both caps and NUL-termination, and the HUD NULL-checks each returned piece. Everything questionable about this header is about what it *fails to specify* or *fails to offer* (below), not behaviour it gets wrong.

## Suspected issues / needs runtime test

### [S1] Page parsed once, no invalidation API — stale intro after pak/server change — Severity: Medium (suspected); Category: state lifecycle / stale cache; Location: lines 2, 26–28 (whole API surface)
- Evidence: `* once into blocks the HUD draws.` and `/* Loads Store/intro.txt on first use. ... */` — and no reset/reload declaration anywhere in the header.
- Why wrong: If the active pak can change within one process run (disconnect from one Tower Defense server, join another shipping a different `Store/intro.txt`, or no intro at all), the cached pieces and the cached availability answer describe the *first* pak forever. The HUD already anticipates fresh matches (it resets its "shown" flag when the store disappears), but this API gives it no way to force a re-parse.
- Trigger: Join TD server A (has intro), disconnect, join TD server B (different or no intro), then wait for the match-start page or type `/tips`; or, if the TD pak mounts only on joining, type an exact `/tips` before joining (interception then calls `available()` and caches the result), then join a TD server.
- In-game/runtime effect: Wrong mode instructions shown; or `/tips` swallowed off the wire while raising server A's page on server B; or, if A had no page and B does, `/tips` leaks to chat as a normal message and no page ever appears. If the pak is fixed per launch, this is unreachable and severity drops to nil — hence suspected.
- How to test: Two local paks differing only in `Store/intro.txt` (one absent), switch between them without restarting the client, check page content and `/tips` behaviour in both orders.
- Suggested fix: Add `void smoke_ext_intro_reset(void);` clearing the loaded/available/requested state, called wherever the store/pak is torn down; or key the cache to a pak identity/version passed to `available()`.

### [S2] Several contract points callers must guess — Severity: Low (suspected); Category: API contract underspecification; Location: lines 30–38
- Evidence: `/* The parsed page, in the file's own order; NULL past the end. */`, `/* The page wants raising: /tips sets the flag, the HUD reads it back. */`, `/* True when text is the /tips command, spaces around it forgiven, and the pak ships a page; ... */`
- Why wrong: Unstated: (a) `get()` with a negative index (implementation returns `NULL`, header only promises that "past the end"); (b) lifetime/ownership of the returned pointer (in fact a static array, valid indefinitely, must not be freed — a caller cannot know this); (c) whether `take_request()` clears the flag (it does — and the sole current caller evaluates it before its exit-dialog check, `smoke_ext_intro_take_request() && !show_exit` in `hud.c:2615`, so a poll while `show_exit` is true definitively consumes and discards the request if that state can coincide with a pending `/tips`); (d) `intercept_chat(NULL)` (handled, unstated), case sensitivity (`/TIPS`), tabs vs spaces (implementation forgives tabs too), and trailing arguments (`/tips foo`). Each guess that diverges from the implementation is a latent bug in a future caller, and (c) is already load-bearing: exactly one consumer may poll, exactly when it is prepared to act.
- Trigger: Any new caller, or the existing HUD polling while an exit dialog suppresses opening.
- In-game/runtime effect: Lost `/tips` request (page never opens), `/TIPS` unexpectedly sent to chat, or an invalid free (and subsequent stale-pointer use) if a caller assumed heap ownership.
- How to test: Mostly documentation review; runtime-check `/TIPS`, `/tips extra`, and `/tips` while the exit dialog is up.
- Suggested fix: Extend the three comments to state: negative index → `NULL`; pointer owned by the module, valid until reset (see S1); `take_request` clears the flag and has a single intended consumer; `intercept_chat` accepts `NULL`, is case-sensitive (or not), and define the exact accepted syntax.

### [S3] Caps silently truncate content; 640 includes the NUL — Severity: Low (suspected); Category: edge case / silent data loss; Location: lines 18–19, 23
- Evidence: `#define SMOKE_INTRO_MAX 40`, `#define SMOKE_INTRO_TEXT_MAX 640`, `char text[SMOKE_INTRO_TEXT_MAX]; /* NUL-terminated */`
- Why wrong: Nothing in the header says what happens to a 41st block or to text beyond 639 visible characters (the parser drops/clips them), nor that `TEXT_MAX` counts the terminator, so the usable length is 639 — an off-by-one trap for anyone sizing content or a copy buffer from the macro name. A pak author exceeding either cap gets a page that silently ends mid-instructions.
- Trigger: `intro.txt` with >40 blocks or a >639-char block (plausible for a card list).
- In-game/runtime effect: Missing tower cards / cut-off sentences on the intro page, no diagnostic.
- How to test: Feed a synthetic intro with 41 blocks and one 700-char block; observe what renders and whether anything is logged.
- Suggested fix: Document "extra blocks/text are dropped" at the macros, rename or comment `TEXT_MAX` as including the NUL, and ideally log once in the parser when truncation occurs.

### [S4] Lazy-load side effects and threading/reentrancy unspecified — Severity: Low (suspected); Category: ignored-error / concurrency contract; Location: lines 26–28, 36–38
- Evidence: `/* Loads Store/intro.txt on first use. */` on `available()`; `intercept_chat`'s comment does not mention that it also triggers that load (via the availability check, reached only for an exact `/tips`) on the chat-send path.
- Why wrong: First call from either the HUD draw path or the chat-send path performs file I/O and parsing inline; a load failure is indistinguishable from "pak has no page" (both just yield false, so `/tips` then goes to the wire). No statement of thread affinity: if chat interception and HUD polling ever run on different threads, the unsynchronised loaded/requested flags are a data race by contract omission.
- Trigger: First `/tips` or first TD frame after launch (I/O hitch, likely tiny); any future threading change.
- In-game/runtime effect: Minor first-use hitch; `/tips` leaking to chat when the file exists but failed to parse; theoretical race if threading changes.
- How to test: Profile first `available()` call; corrupt `intro.txt` and check `/tips` behaviour/logging; confirm both call sites are main-thread today.
- Suggested fix: Note "main thread only; first call may do file I/O" in the header, and consider an explicit preload at match start so the chat path never loads.

### [S5] Documented intro path differs from the path actually loaded — Severity: Low (suspected); Category: documentation / contract mismatch; Location: lines 1–2, 26
- Evidence: Header says `the pak's Store/intro.txt` and `Loads Store/intro.txt on first use`, while the implementation loads and logs `TowerDefense/store/intro.txt` (`smoke_ext_intro.c:143, 151`).
- Why wrong: If this header is taken as the pak-authoring contract, the documented path omits the `TowerDefense/` prefix and capitalises `Store`; on a case-sensitive pak/loose-file lookup, a file placed only at the documented path would not be found. If `Store/intro.txt` is intended shorthand for a known `TowerDefense/store/` directory, or the virtual filesystem resolves case-insensitively, this is harmless — hence suspected.
- Trigger: A pak author or maintainer creates/searches for `Store/intro.txt` exactly as documented, with no file at `TowerDefense/store/intro.txt`.
- In-game/runtime effect: `available()` stays false, no intro page is raised, and `/tips` is not intercepted (it reaches the wire as ordinary chat).
- How to test: Check the shipped pak layout and whether `file_load_sized` resolution is case-sensitive / prefix-aware; place `intro.txt` only at the documented path and check `available()` and `/tips`.
- Suggested fix: State the exact loaded path `TowerDefense/store/intro.txt` in both comments, or explicitly mark `Store/intro.txt` as shorthand for it.

## Gameplay / physics / feel risks

No physics, timing, input-mapping, or rendering code exists in this header, so frame-rate dependence, collision, and interpolation risks are N/A. The UI/feel-adjacent risks are S1 (wrong or missing instructions page), S2(c) (a `/tips` request consumed without the page opening), and S3 (silently truncated instructions) — cross-referenced, not duplicated.

## Suggestions (not bugs)

1. **Type `kind` as the enum** (line 22): `enum smoke_intro_kind kind;` instead of `unsigned char` plus a comment. Benefit: compiler catches invalid assignments and switch statements gain exhaustiveness warnings; cost is ~3 bytes/piece after padding (~120 bytes total), no ABI concern within one binary. Risk/effort: trivial.
2. **Add `extern "C"` guards** around the declarations. Benefit: header becomes includable from any future C++ translation unit without linkage errors. Risk/effort: trivial, zero effect on current C callers.
3. **Parenthesise the macro values** (lines 18–19): `#define SMOKE_INTRO_MAX (40)`. Benefit: safe in any expression context a future caller writes. Risk/effort: none.
4. **Add a count accessor** (`int smoke_ext_intro_count(void);`). Benefit: future scrollbar/layout code could size the page without probing `get(k)` until `NULL` (the current HUD only probes while drawing); a count is clearer and O(1). Risk/effort: small; only worth it if layout code grows.

## Cross-file checks

One batched grep over `src/` for all symbols declared here; snippets consulted (not whole files):

- `src/smoke_ext_intro.c:26, 40–43, 63–91` — static `pieces[SMOKE_INTRO_MAX]`, append respects `sizeof(piece->text)`, parser stops at the cap, assigns only the three enum kinds. Why: verify caps/NUL/kind contracts (S3, Suggestion 1).
- `src/smoke_ext_intro.c:154–180` — `available`/`get` lazy-load and bounds-check (`index < 0 || index >= piece_count` → `NULL`); `take_request` clears the flag; `intercept_chat` NULL-checks, skips spaces/tabs, and calls `available()` (hence loads). Why: verify S2/S4 contract gaps against real behaviour.
- `src/smoke_ext_intro.c:143, 151` — load and log use the exact path `TowerDefense/store/intro.txt`, not the header's `Store/intro.txt`. Why: S5 documentation mismatch.
- `src/hud.c:2545–2599, 2615–2672` — piece consumer branches on `CARD`/`HEADING`, polls `take_request()` *before* checking `!show_exit` (`take_request() && !show_exit`, so the request is consumed even when the exit dialog suppresses opening), iterates `get(k)` until `NULL`, resets its shown-flag when the store vanishes. Why: check single-consumer assumption (S2c) and fresh-match handling vs the missing reset (S1).
- `src/network.c:2134` — `if(smoke_ext_intro_intercept_chat(text)) return;` before chat packet construction. Why: confirm the "never reaches the wire" contract and that interception sits on the send path (S4).

## Coverage statement

Read lines 1–40 of 40 (1411 bytes) in full, numbered, in one pass; the block table tiles 1–EOF contiguously. Cross-file verification was limited to the grep snippets listed above — the full parser, HUD page rendering, and pak-loading lifecycle were not audited here, so whether the pak can actually change mid-process (decisive for S1), whether `file_load_sized` treats the documented path as shorthand/case-insensitive (S5), and actual first-load cost could not be verified from this file and remain for runtime test / the `.c` file's own audit.

## Verification pass 1
- Source lines re-read: 40; findings checked: 8 (0 confirmed, S1–S4, 4 suggestions); corrections: (1) S2(c) and cross-file hud note — `take_request()` is evaluated before `!show_exit` (`hud.c:2615`), not gated by it, so the request is consumed/discarded if `show_exit` is true at poll time; (2) S2 effect corrected from use-after-free to invalid free/stale-pointer use for assumed heap ownership; (3) S4 clarified the chat-path load is reached only for an exact `/tips`; (4) Suggestion 4 justification corrected — current HUD probes `get(k)` while drawing, no separate sizing probe was found; (5) S1 trigger clarified with the conditional pre-join exact-`/tips` caching variant.
- False positives removed/downgraded: None. No finding promoted (S1 pak-change reachability and S2(c) pending-request/`show_exit` coincidence remain unproven) or downgraded.
- Missed findings added: S5 (documented `Store/intro.txt` vs loaded `TowerDefense/store/intro.txt`, Low suspected).
- Coverage fixes: Block ranges already tiled 1–40 contiguously with no gaps/overlaps; added S3 tag to the struct row and S5 tags to the file-comment and `available()` rows. No range changes.
- Remaining unverified: Whether the pak can change or mount mid-process (S1); whether a pending `/tips` can coincide with `show_exit` at HUD poll time (S2c reachability); `file_load_sized` path/case resolution and shipped pak layout (S5); threading affinity and first-load cost (S4); truncation diagnostics in the parser (S3).
