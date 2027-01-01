# Audit: src/smoke_ext_intro.c

- Lines/bytes: 180 lines, 6286 bytes.
- Role: One-shot lazy parser for `TowerDefense/store/intro.txt`. It splits the pak text into at most `SMOKE_INTRO_MAX` (40, per header) static heading/card/words pieces for the HUD, drops a leading `TOWER DEFENSE` title block, and intercepts an exact `/tips` chat command by setting a request flag the HUD polls.
- Overall risk verdict: **Low.** No memory-safety bug found in single-threaded use: all copies are bounded, line/block/piece counts are capped, indices are checked, and the loaded buffer is freed on the only path that obtains it. The confirmed issues are presentation/data-loss edge cases (title consuming a piece slot, BOM, silent truncation, embedded NUL/control bytes). The main unknowns are lifecycle/threading assumptions around the once-only cache.

## Block-by-block coverage

| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-7 | File header comment | Documents format: `#` comments skipped, blank line separates blocks, all-uppercase single line is a heading, `Name - words` first line is a card | OK; heuristic ambiguity S3 |
| 8-16 | Includes | `stdbool/stdlib/string`, `common.h`, `log.h`, `file.h`, own header | OK |
| 17-26 | `INTRO_BLOCK_LINES 24`, statics | `tried/available/requested/piece_count`, static `pieces[SMOKE_INTRO_MAX]` | OK single-threaded; S1, S2 |
| 27-36 | `trim` | Strips leading/trailing space/tab from a `(ptr,len)` slice in place | Correct bounds; only space/tab, see F2/S4 |
| 37-48 | `piece_append` | Appends slice to `piece->text` with separator, truncating to fit NUL-terminated buffer | Bounded, no OOB; F3, F4 |
| 49-59 | `is_heading` | True iff at least one `A-Z` and no `a-z` (ASCII only) | Safe for signed/non-ASCII bytes; S3 |
| 60-101 | `flush_block` | Classifies one block card > heading > words, joins lines (`\n` words/card name-desc, space card continuations), drops empty/full | F1, F3, F4, S3, S7 |
| 102-138 | `parse_page` | Splits on `\n`, strips one trailing `\r`, skips `#` comment lines anywhere, blank line flushes, caps block at 24 stored lines, then removes exact leading title via `memmove` | F1, F2, S4, S5 |
| 139-152 | `smoke_ext_intro_load` | Sets `tried`, loads file sized, parses, frees buffer, sets `available`, logs count | No leak/double-free on shown paths; S1, S2, S5 |
| 153-157 | `smoke_ext_intro_available` | Lazy-loads once, returns cached availability | S1, S2 |
| 158-163 | `smoke_ext_intro_get` | Lazy-loads, bounds-checks index, returns pointer into static array | OK; pointer stable absent reload/reentrancy (S2) |
| 164-169 | `smoke_ext_intro_take_request` | Destructively reads/clears `requested` | OK as specified; S6 |
| 170-180 | `smoke_ext_intro_intercept_chat` | NULL-checks, space/tab-trims, exact case-sensitive `/tips`, requires availability, sets `requested` | OK per header contract; S4, S6 |

## Confirmed bugs

### [F1] Leading title consumes a piece slot, so the 40th real block is dropped — Severity: Low; Category: logic/off-by-one capacity
- Location: lines 63, 133-137.
- Evidence: `if(count <= 0 || piece_count >= SMOKE_INTRO_MAX) return;` during parsing, but title removal happens only afterwards: `if(piece_count > 0 && strcmp(pieces[0].text, "TOWER DEFENSE") == 0) { memmove(...); piece_count--; }`
- Why wrong: The exported array can hold 40 pieces after the title is removed, yet parsing caps at 40 *including* the title. The slot freed by title removal is never backfilled because parsing is already finished.
- Trigger/specific case: `intro.txt` with the `TOWER DEFENSE` title block plus 40 or more content blocks (41+ blocks total). The 41st block is discarded in `flush_block`; after title removal only 39 content pieces remain.
- In-game/runtime effect: Last block of a long tips page silently missing from HUD; log reports 39 blocks.
- Suggested fix: Drop the title before it counts against the cap, e.g. in `flush_block` after building the piece: `if(piece_count == 0 && strcmp(piece->text, "TOWER DEFENSE") == 0) return;` and delete the `memmove` block in `parse_page`. (Preserves current semantics: only a first, exact title is removed.)

### [F2] UTF-8 BOM is not stripped — duplicate title and/or first comment shown as content — Severity: Low; Category: malformed/untrusted file input, portability
- Location: lines 105-120, 133; `trim` lines 29-36 strips only space/tab.
- Evidence: No BOM handling anywhere; title test is `strcmp(pieces[0].text, "TOWER DEFENSE") == 0`.
- Why wrong: A BOM (`EF BB BF`, commonly written by Windows editors) prefixes the first line. If line 1 is the title, its text becomes `"\xEF\xBB\xBFTOWER DEFENSE"`: `is_heading` still passes (has `A-Z`, no `a-z`), but the exact `strcmp` fails, so the title is kept. If line 1 is a `#` comment, `ts[0] == '#'` fails, so the comment becomes visible content: if blank-separated it is the first block and the real title, now second, is also not removed; if not blank-separated it merges with the following line(s) into one block, so the title is likewise not removed as a separate first piece.
- Trigger/specific case: Any BOM-prefixed `intro.txt` from a pak/mod author.
- In-game/runtime effect: Duplicated title under the window title and/or stray BOM glyphs/comment text at top of the tips page.
- Suggested fix: At `parse_page` entry: `if(size >= 3 && memcmp(bytes, "\xEF\xBB\xBF", 3) == 0) { bytes += 3; size -= 3; }` (guard `bytes` non-NULL as today; caller guarantees it).

### [F3] Silent truncation can leave a dangling separator, split UTF-8, and drop a card's whole description — Severity: Low; Category: buffer truncation / presentation
- Location: lines 40-48 (`piece_append`), used at 79-85, 89, 96.
- Evidence: `if(used + 1 >= sizeof(piece->text)) return; if(used > 0) piece->text[used++] = sep; if(len > sizeof(piece->text) - 1 - used) len = sizeof(piece->text) - 1 - used;`
- Why wrong: (a) When `used == sizeof(text)-2`, the separator is written and `len` truncates to 0, leaving a trailing `'\n'`/`' '` with no content. (b) Truncation is purely by bytes, so it can cut a multi-byte UTF-8 sequence in half, handing an invalid sequence to the HUD renderer. (c) No ellipsis/log: a card whose name (first line before ` - `, unbounded length) fills the buffer loses its description and all continuation lines with no indication; likewise words blocks lose their tail mid-word.
- Trigger/specific case: Any block whose joined text exceeds `SMOKE_INTRO_TEXT_MAX-1` bytes (`SMOKE_INTRO_TEXT_MAX` is 640 per header line 19, so 639 usable bytes), especially a long first line containing ` - ` late.
- In-game/runtime effect: Card showing only a name, text ending in a stray blank line/space or replacement glyph; authors get no signal their text was cut.
- Suggested fix: Reserve room for separator plus at least one byte: `if(used > 0 && used + 2 >= sizeof(piece->text)) return;` before writing `sep`; back the truncation point off UTF-8 continuation bytes (save the original length first; only if truncation shortened the slice, check whether `src[len]`, the first omitted byte, is a continuation byte via `(src[len] & 0xC0) == 0x80` and back off — never read `src[len]` when `len` equals the original slice length); optionally overwrite last 3 bytes with `...` and/or cap card name length in `flush_block` so the description survives.

### [F4] Embedded NUL/control bytes corrupt or drop blocks instead of being sanitized — Severity: Low; Category: malformed file input
- Location: lines 42 (`strlen(piece->text)`), 46-47 (`memcpy` of raw slice), 99 (`piece->text[0] == '\0'` empty test), 111-128 (no byte validation).
- Evidence: Raw file slices are copied verbatim; emptiness and append offset are computed with C-string functions.
- Why wrong: A NUL byte inside a line is copied into `text`, after which `strlen` in the next `piece_append` sees the string as ending there; the next separator/slice overwrites from that point, silently discarding the tail of the earlier slice after the NUL. If a block's first byte is NUL, a single-line block is dropped by the `text[0]=='\0'` test; in a multi-line words block the next line instead overwrites from offset 0 (first line and separator lost, later lines kept), and in a card the description overwrites a NUL-leading name, leaving card text with no name/description separator. Other control bytes (`0x01`-`0x1F` except the `\n` separator the code itself adds, `0x7F`, stray `\r`, interior tabs) are passed through to the HUD verbatim.
- Trigger/specific case: Binary/corrupted or mis-encoded `intro.txt` (e.g. UTF-16 saved by an editor, which interleaves NULs — such a file yields an empty/garbled page rather than a clean "unavailable").
- In-game/runtime effect: Missing/garbled blocks; possible unknown-glyph rendering depending on HUD font handling (not verified).
- Suggested fix: Sanitize in `piece_append`'s copy loop: replace bytes `< 0x20` (and `0x7F`) from `src` with a space; this also removes the embedded-NUL/`strlen` interaction. Alternatively reject the file in `parse_page` if it contains NUL.

## Suspected issues / needs runtime test

### [S1] Once-only cache: page never appears if first probe precedes pak availability — Severity: Medium (suspected); Category: state lifecycle / feature silently not working
- Location: lines 22-23, 140-151, 154-161, 177.
- Evidence: `tried = true;` is set before loading and never reset; there is no invalidate/reload entry point in this file or its header declarations.
- Why suspected: If `smoke_ext_intro_available()`/`get()`/`intercept_chat()` is first called before the TowerDefense pak is mounted (e.g. HUD polling in a menu, or `/tips` typed in a vanilla server before joining TD), a missing file is cached forever: `available` stays false, `/tips` is never intercepted (it goes to chat), and the page stays down for the process lifetime even after the pak arrives. Whether that ordering can occur depends on pak/HUD lifecycle outside this file.
- Trigger/test: Launch without TD pak reachable, trigger HUD/`/tips`, then join/mount TD content without restarting; check whether page/`/tips` works. Also test pak switch between two TD variants with different `intro.txt`.
- Suggested fix if confirmed: Add `smoke_ext_intro_reset()` called on pak/map/mode change (reset `tried/available/piece_count/requested`), or only cache success and retry failure at most once per mode entry (avoid per-frame IO/log spam that `tried` currently prevents).

### [S2] No thread/reentrancy guard around lazy load and request flag — Severity: Medium (suspected); Category: data race
- Location: lines 22-26, 140-152, 154-169.
- Evidence: Plain static `bool/int`/array; `tried` is set true *before* `file_load_sized`/`parse_page` complete.
- Why suspected: If HUD (`available/get/take_request`) and network chat (`intercept_chat`, seen at `network.c:2134`) ever run on different threads, a concurrent caller sees `tried==true` with `available==false` and/or a partially filled `pieces`/`piece_count`, and races on `requested`. Even single-threaded, re-entry from within `file_load_sized`/`log_info` (unlikely) would observe the partial state.
- Trigger/test: Confirm threading model of HUD vs network chat handling; if distinct, run TSan build and spam `/tips` during first HUD draw.
- Suggested fix if confirmed: Load eagerly on the main thread at mode entry, or guard with a mutex/atomic state (`unloaded/loading/ready`); set `tried` only after parse completes.

### [S3] Card/heading heuristics misclassify plausible prose — Severity: Low (suspected); Category: gameplay/presentation logic
- Location: lines 52-59, 70-98.
- Evidence: Any first line containing the first occurrence of `" - "` makes the whole block a card (checked before heading); heading requires a single line with some `A-Z` and no `a-z`.
- Why suspected: A heading containing a dash (`WAVES - OVERVIEW`) becomes a card named `WAVES`; a prose block whose first line uses a dash (`Build - then defend the lane` plus continuations) becomes a card, with continuation lines space-joined (line breaks/list structure lost, unlike words blocks which keep `\n`). Conversely a heading immediately followed by body text without a blank line, or a multi-line all-caps block, renders as plain words; a one-line all-caps warning renders as a heading. Non-ASCII uppercase (e.g. `ÄÖÜ` alone) is not a heading since only ASCII letters count, while a non-ASCII lowercase letter does not disqualify one (e.g. `CAFé` still passes, as `é`'s UTF-8 bytes are neither `A-Z` nor `a-z`). This may match the reference implementation named in the header comment, so it is suspected, not confirmed.
- Trigger/test: Diff rendering against XRspades' `ModeIntroWindow` on the real `intro.txt` plus variants above; check whether the shipped file contains dash-headings or dash-first prose.
- Suggested fix if confirmed: Require card name to be short/no sentence punctuation, or check heading before card for single-line blocks.

### [S4] Line-ending/whitespace variants beyond LF/CRLF and space/tab — Severity: Low (suspected); Category: input robustness
- Location: lines 29-36, 116, 171-176.
- Evidence: Exactly one trailing `\r` is stripped per `\n` line; `trim`/chat trim handle only space/tab; `/tips` match is case-sensitive exact length 5.
- Why suspected: A CR-only (old-Mac) file parses as one giant line with embedded `\r`s (one block, likely truncated, title not removed). `text\r\r\n` leaves a `\r` in the text and breaks the title `strcmp`. Blank lines containing other whitespace (`\v`, `\f`, NBSP) start blocks. Chat text with trailing `\n`/`\r` (if the caller ever passes it) or `/TIPS`/`/Tips` is not intercepted and is sent to the server instead.
- Trigger/test: Feed CR-only and double-CR variants; type `/TIPS`, `/tips ` (trailing space is handled), and check what `network.c` passes (already-trimmed?).
- Suggested fix if confirmed: Treat `\r` as a line separator or strip all trailing `\r` in `trim`; add `\r\n` to chat trim; decide explicitly on case-insensitivity.

### [S5] No size cap on the loaded file; parsing continues after all caps are hit — Severity: Low (suspected); Category: resource use / untrusted pak input
- Location: lines 105-130, 143-149.
- Evidence: Whole file is loaded via `file_load_sized` and scanned line by line; after 40 pieces (and within a block after 24 lines) lines are still scanned/trimmed (though `flush_block` then early-returns at line 63 without scanning for a dash); before the piece cap is hit, `flush_block` scans the entire first line for `" - "` (line 71) however long it is.
- Why suspected: Work/memory are linear in file size with no cap in this file; a corrupt/hostile pak shipping a multi-hundred-MB `intro.txt` would allocate and scan it all on first HUD/`/tips` use (one-time hitch/OOM risk), even though at most 40x24 lines can ever be shown. Whether `file_load_sized` itself caps size was not verified.
- Trigger/test: Point the loader at a 500MB text file and measure first-frame hitch/memory; check `file.c` implementation for caps.
- Suggested fix if confirmed: Bail out of `parse_page` once `piece_count == SMOKE_INTRO_MAX` and title handling is accounted for; reject/ignore files above a sane size (e.g. 1MiB) with a log line.

### [S6] Request flag can go stale or be consumed without opening — Severity: Low (suspected); Category: UI state
- Location: lines 24, 165-179.
- Evidence: `requested` is a bare bool with no timestamp/context; `take_request` clears it unconditionally. Cross-file grep shows the consumer as `hud.c:2615: if(smoke_ext_intro_take_request() && !show_exit) td_intro_open = true;` — due to short-circuit order, the request is consumed even when `show_exit` prevents opening.
- Why suspected: `/tips` typed just before disconnect/mode change/exit-screen could either vanish (consumed while `show_exit`) or pop the page open later in an unrelated context, since nothing clears `requested` on state changes. Consumer behaviour beyond that one grep line was not read.
- Trigger/test: Type `/tips` with exit dialog up; type `/tips` then disconnect/reconnect before next HUD poll; observe.
- Suggested fix if confirmed: Reorder consumer check (`!show_exit && smoke_ext_intro_take_request()`, in `hud.c`), and/or clear the flag on disconnect/mode change via a reset entry point (see S1).


### [S7] Card delimiter whitespace is exact and name/description slices are not trimmed — Severity: Low (suspected); Category: presentation / input format strictness
- Location: lines 70-80.
- Evidence: Only the exact three bytes `" - "` are searched for, and the name slice `first[0..dash-first)` and description slice `dash+3..` are appended without `trim` (continuation lines at 81-86 are trimmed).
- Why suspected: `Name  -  desc` (two spaces each side) yields piece text `"Name \n desc"` with a trailing space on the name and a leading space on the description, while tab-delimited or tight forms (`Name<TAB>-<TAB>desc`, `Name -desc`, `Name- desc`) are not cards at all. Whether the HUD trims card fields when rendering, and whether the pak format intends to allow those variants, was not verified.
- Trigger/test: Feed the variants above and inspect HUD card rendering/alignment; compare with the shipped `intro.txt` spacing.
- Suggested fix if confirmed: `trim` the name and description slices before appending, and decide/document whether whitespace other than single spaces may surround the dash.

## Gameplay / physics / feel risks

No physics, collision, timing/dt, or GL state in this file — N/A for those. Presentation/feel risks are exactly F1-F4 (missing/garbled/duplicated text) and S1/S3/S4/S6/S7 (`/tips` silently broadcast to chat instead of opening the page when unavailable/unrecognised, mis-styled blocks, stale/vanishing open request). One further feel note, by design per header: when no page is available, `/tips` is deliberately not intercepted, so it is sent on the wire as ordinary chat.

## Suggestions (not bugs)

1. **Log truncation/drops once** (blocks beyond 24 lines, pieces beyond 40, text truncation): authors currently get no feedback; a single `log_info` counter summary in `smoke_ext_intro_load` aids pak authoring. Low risk/effort.
2. **Early-exit parsing** when piece cap is reached (after F1 fix): avoids scanning the tail of large files (see S5). Low effort; ensure title-removal accounting stays correct.
3. **Parser unit tests/fuzzing**: `parse_page`/`flush_block` are pure given bytes but static; exposing a test hook or compiling the file into a harness with crafted inputs (BOM, CR-only, NUL, 41 blocks, 25-line block, unterminated last line — the last is already handled correctly) would lock in F1-F4 fixes. Medium effort, no runtime risk if test-only.
4. **Document the exact format contract** in the header (blank-line seams required around headings, first-line dash means card, ASCII heading rule, caps): the heuristics in S3 are only safe if pak authors know them. Low effort.

## Cross-file checks

One batched grep over `src/` (definitions/callers only; no other file read in full):

- `smoke_ext_intro.h:13-15` — kind enum `WORDS=0, HEADING, CARD`; matches `flush_block` assignments.
- `smoke_ext_intro.h:18-19` — `#define SMOKE_INTRO_MAX 40` and `#define SMOKE_INTRO_TEXT_MAX 640` (639 usable text bytes); used for F1/F3/S5.
- `smoke_ext_intro.h:21-24` — `struct smoke_intro_piece { unsigned char kind; char text[SMOKE_INTRO_TEXT_MAX]; }`; kind values fit easily.
- `smoke_ext_intro.h:26-38` — API contracts: load-on-first-use, `/tips` interception semantics; used to judge S1 and the not-intercepted fallback as by-design.
- `hud.c:2545, 2549, 2596` — HUD consumes pieces and branches on card/heading (bodies not read).
- `hud.c:2615` — `take_request` consumer line quoted in S6; `hud.c:2624` `available`, `hud.c:2669` `get(k)` call sites.
- `network.c:2134` — `if(smoke_ext_intro_intercept_chat(text)) return;` caller; its text preparation/thread not read (S2/S4).
- `file.h:36` — `file_load_sized` declaration only; size/ownership/cap contract of the implementation not verified (assumed malloc'd buffer + byte size from this file's `free(bytes)` usage; S5).

## Coverage statement

Read every line of `src/smoke_ext_intro.c`, lines 1-180 of 180 (6286 bytes), in one numbered dump, plus the single batched cross-file grep listed above. Not verified: `file_load_sized` implementation contract (allocation ownership, size accuracy, caps), HUD rendering of piece text (UTF-8/control handling, card name/description split), network chat text preparation and threading model, pak mount lifecycle relative to first HUD/chat probe, and the actual shipped `intro.txt` contents. Findings depending on those are labelled suspected with tests.

## Verification pass 1
- Source lines re-read: 180; findings checked: 10 (F1-F4, S1-S6); corrections: 6 — (1) F4 NUL semantics corrected: a NUL-leading multi-line block is not dropped whole, the next append overwrites from offset 0 (single-line blocks are dropped; a card description overwrites a NUL-leading name, losing the separator); (2) `SMOKE_INTRO_TEXT_MAX` verified as 640 (`smoke_ext_intro.h:19`, 639 usable bytes) and F3/cross-file/coverage updated from symbolic/unverified; (3) F2 qualified: a BOM-prefixed comment merges with following lines if not blank-separated, rather than always becoming a separate first block; (4) F3 UTF-8 backoff suggestion guarded so it never reads `src[len]` when no truncation occurred; (5) S3 extended: non-ASCII lowercase (e.g. `CAFé`) does not disqualify a heading; (6) S5 clarified: after the piece cap `flush_block` early-returns without the dash scan, which only runs on a huge first line before the cap is hit.
- False positives removed/downgraded: None (F4 retained as confirmed; only its overstated sub-claim was corrected).
- Missed findings added: S7 (exact `" - "` card delimiter; untrimmed name/description slices, e.g. `"Name \n desc"`; tab/tight dash forms not cards) — suspected/low pending HUD trimming behaviour.
- Coverage fixes: None to ranges (table already tiles 1-180 contiguously with matching blocks); only the S7 ID was added to the 60-101 row and gameplay-risk list.
- Remaining unverified: `file_load_sized` implementation contract (caps/ownership/size accuracy), HUD rendering/trimming and UTF-8/control-byte handling (including the original report's `hud.c:2545,2549,2596` branch lines, not re-grepped), network chat text preparation and threading model, pak-mount lifecycle relative to first probe, and the shipped `intro.txt` contents.
