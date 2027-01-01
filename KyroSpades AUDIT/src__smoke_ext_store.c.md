# Audit: src/smoke_ext_store.c
- Lines/bytes: 457 lines, 17243 bytes.
- Role: Client-side Tower Defense store catalogue (38 wire-indexed cards), optional pak override of name/description/price from `TowerDefense/store/items.txt`, lazily loaded card-thumbnail KV6 models, and weapon "dress" models selected by highest owned tier per gun class, with a hot-reloaded per-model scale file (`scale.txt`, polled once per second). It is presentation/catalogue code only: buying is by SKU chat command elsewhere and owned/price state arrives from `smoke_ext_store()`.
- Overall risk verdict: **Low–Medium.** No remotely triggerable memory-safety hole was confirmed: indices are bounds-checked, copies are capped, and the owned-list length is validated upstream. The real defects are unvalidated local-file parsing (including `atoi` undefined behaviour on overflow), unclamped model scales, one-shot load latches that never retry, stale-scale semantics on edit, and per-second file I/O plus full model reloads in the render path. All file inputs are local/pak files, which caps severity.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-8 | Header comment | Documents items.txt format, unknown-SKU skip, field fallback, shown tiers vs wire indices | OK; contract used to judge F3/F6 |
| 9-22 | Includes | stdbool/stdio/stdlib/string/math/time + common/log/file/model/smoke_ext headers | OK |
| 23-36 | `struct store_card` + comment | Compile-time catalogue row: sku/label/desc/category/shown/price/model | S6 (sized-array fragility) |
| 37-76 | `store_cards[SMOKE_STORE_CATALOG]` | 38 entries, indices 0-37; shown rows are lines 64, 65, 67-75 (63/66 lvl1 unshown), all shown rows have a model path | Verified count/order vs dress table; S6 |
| 77-84 | `store_items`, `store_tried`, `store_thumbs`, `thumb_tried` | Mutable runtime items and lazily loaded thumbnails | F4 |
| 85-94 | `store_find` | Exact length+memcmp SKU lookup, -1 if unknown | OK (case-sensitive by design); would crash on NULL sku only under S6 |
| 95-101 | `store_trim` | Trims space/tab from both ends of a slice | OK for space/tab; F7 (no BOM/CR) |
| 102-107 | `store_copy` | Capped copy + NUL termination | OK for all actual caps (16/64/192); silent truncation F6 |
| 108-149 | `store_line` | Splits `sku \| name \| desc \| price`, applies non-empty fields to matching item | F1, F6, F9 |
| 150-203 | `store_load` | Seeds items from catalogue once, parses items.txt line by line, frees buffer | F4, F6, F7, F9 |
| 204-215 | `smoke_ext_store_count/item` | Count constant; lazy load + bounds-checked item pointer | OK; trivial load-on-invalid-index note in Suggestions |
| 216-234 | `smoke_ext_store_thumb` | Bounds check, one-shot KV6 load at fixed 0.1 scale, NULL if no voxels | F4, S1 |
| 235-263 | `struct store_dress`, `store_dresses[13]` | Wire index/gun/tier/folder/file ladder; lvl4s out of order at indices 36/37 | Manually verified indices 25-37 match catalogue rows 63-75 |
| 264-277 | `dress_models/dress_tried`, `dress_stock` | Per-dress model cache; stock model per gun, default = grenade (gun 4) | OK for internal callers; S3 |
| 278-301 | `smoke_ext_store_tier` | -1 if no store received, else highest owned tier for gun (0 if none) | OK given upstream owned_count validation; duplication note |
| 302-334 | Scale state + `dress_scale_defaults[13]` | Cache text/time, global + per-dress scale, built-in fits (0.3x-5.0x) | S6 (missing default = 0.0), S2 |
| 335-354 | `dress_scale`, `dress_reload` | Per-dress override else global*default; reload KV6 at stock scale * fit, log fit | F2, F9, S2, S3 |
| 355-429 | `dress_scale_poll` | Once/second read scale.txt, strcmp cache, parse bare/per-folder numbers, reload tried dresses on change | F2, F3, F5, F6, F7, F10, F11, S5 |
| 430-457 | `smoke_ext_store_dress` | NULL if no store, polls scale, picks highest owned dress, lazy-loads, NULL if no voxels | F4, F5; selection logic OK |

## Confirmed bugs
### [F1] Price override parsed with unchecked `atoi` and narrowing cast — Severity: Medium; Category: untrusted file input / UB / logic
- Location: lines 142-146.
- Evidence: `store_copy(price, sizeof(price), fields[3], flen[3]); it->price = (short)atoi(price);`
- Why wrong: No validation at all. Non-numeric text (`abc`, `+`, `--5`) becomes 0; trailing junk is accepted (`12abc` -> 12); negatives are accepted (`-5`); values above `SHRT_MAX` wrap implementation-definedly (`70000` -> 4464 on two's-complement); and a 10-15 digit field that fits the 16-byte buffer but exceeds `INT_MAX` (e.g. `9999999999`) makes `atoi` undefined behaviour per the C standard. The scale parser in the same file (lines 408, 417) shows the author knew to validate numbers; this path does not.
- Trigger: pak `items.txt` line `rifle_lvl2 | Ballista | desc | 9999999999` (or `-50`, or `70000`).
- In-game/runtime effect: UB on overflow (in practice garbage price); otherwise wrong/negative/free price displayed on the card whenever the server has not sent its own price (HUD falls back to `it->price`, see Cross-file). Purchase itself is `/buy <sku>`, so this is display/integrity, not a proven economy exploit — hence Medium, not High.
- Suggested fix: `char* end; long v = strtol(price, &end, 10); if(end != price && *end == '\0' && v >= 0 && v <= SHRT_MAX) it->price = (short)v;` and log/ignore otherwise.

### [F2] Model scale has no practical clamp: `1e30` and `1e-30` accepted — Severity: Low; Category: malformed file input / rendering
- Location: lines 404-409 (bare number) and 412-418 (per-folder); applied lines 336-348.
- Evidence: only checks are `isfinite(read) && read > 0.0F` / `!isfinite(value) || value <= 0.0F`. The comment at 414-416 claims "a size the eye cannot see is no size at all", yet `1e-30` (invisible) and `1e30` (finite) both pass; `sscanf("%f")` also accepts hex floats (`0x1p20`).
- Trigger: `scale.txt` containing `1000000`, `1e30`, `0.0000001`, or a stray bare year-like number `2024` on its own line (applies to every dress).
- Effect: `kv6_reload(..., stock->scale * fit)` with an astronomical/tiny scale: weapon model fills the screen / vertex coordinates explode downstream, or vanishes. Also a bare number with trailing words (`2 RifleLvl3`) is silently applied globally because `%f` stops at the space — an easy authoring mistake with global effect. Local, hot-reloadable file only and no crash proven, so Low.
- Suggested fix: clamp/reject outside a sane band, e.g. `value >= 0.01F && value <= 100.0F`, and require end-of-line (after optional comment) for bare numbers via `%f %c` trailing check.

### [F3] Scale-edit semantics: global fit can never be removed; invalid per-dress line resets instead of "leaving the fit it had" — Severity: Low; Category: logic / feature silently not working
- Location: lines 360, 381, 408-418, 423-425.
- Evidence: `float all = dress_scale_all;` (seeded from previous) but `memset(one, 0, sizeof(one));` (per-dress rebuilt from scratch); invalid per-dress values `continue` leaving `one[k]==0`.
- Why wrong: (a) Deleting the bare-number line while keeping any other line leaves the old global multiplier in force forever — there is no edit that returns it to 1.0 short of writing `1` explicitly or restarting; emptying the file would likewise clear per-dress fits but not the global one if `file_load_sized` returns non-NULL for zero bytes (unverified; if it returns NULL, neither clears). (b) Editing `RifleLvl3 2` to `RifleLvl3 0`/`-1`/`nan` resets that dress to `all * default`, contradicting the lines 414-416 comment "it leaves the fit the dress had" (true only for the bare-number path, which is seeded from previous). The two paths are asymmetric and neither matches the documented "a file taken away leaves the last fit standing" model consistently.
- Trigger: live-tuning session editing scale.txt as described.
- Effect: artist believes a fit was removed/rejected; game keeps showing the old size; confusing, restart-only recovery for (a).
- Suggested fix: decide one model and implement it: either rebuild both from defaults (`all = 1.0F; one[] = 0`) on every accepted file version, or seed `one` from `dress_scale_one` like `all`. Document which.

### [F4] One-shot load latches never retry: missing pak file at first access is permanent — Severity: Low; Category: stuck state / lifecycle
- Location: lines 79, 161 (`store_tried`), 224-225 (`thumb_tried`), 452-454 (`dress_tried`); ignored `kv6_reload` returns at 230 and 347.
- Evidence: latch is set before/regardless of load success; `kv6_reload` result is discarded everywhere.
- Why wrong: If `items.txt` or a WeaponMods KV6 is absent/unreadable at first HUD/dress access — pak mounted late, file added while running, transient read failure — the catalogue defaults / NULL thumbnail / stock dress are kept for the whole process. Dresses get an accidental retry only if scale.txt text later changes (lines 426-428 reload tried dresses); the same applies to a failed reload during a scale change, since lines 423-425 commit the cache text/fits before lines 426-428 reload, so unchanged text will not retry it; thumbnails and items.txt have no retry path at all, unlike scale.txt which was explicitly made hot-reloadable.
- Effect: store cards keep default names/prices, card squares stay empty, or a bought tier keeps the stock weapon shape until restart, with no log explaining why (thumb/dress failure is silent).
- Suggested fix: only set the latch on success (`kv6_reload(...) == 0`), or retry on a slow timer / when the store is (re)opened; log failures with path.

### [F5] Hot path: file read once per second while dresses are drawn; any text change reloads every tried dress model — Severity: Low; Category: performance / frame hitch
- Location: lines 356-378, 423-428; called from `smoke_ext_store_dress` line 435 (render path via player.c).
- Evidence: poll is gated only by `time(NULL)` changing; it then calls `file_load_sized` (open+alloc+read+free) and `strcmp` even if the file is absent or unchanged, once per wall-clock second on frames that call `smoke_ext_store_dress` after a store has been received. On any byte change — including comment/whitespace-only edits — it `kv6_reload`s all tried dresses (file I/O + voxel parse + realloc) synchronously in that frame.
- Effect: perpetual once-per-second filesystem/pak search (cost depends on `file_load_sized` search path, not verified) and a multi-model reload hitch on each scale.txt save, doubled if the editor writes non-atomically (partial file parsed/applied, then corrected next second).
- Suggested fix: check mtime/size via a stat-style API if available before reading; diff parsed values and reload only dresses whose effective fit changed; skip reload when parsed fits are unchanged.

### [F6] Silent truncation can change meaning, not just shorten text — Severity: Low; Category: malformed/oversized input
- Location: lines 103-107, 138-145, 190-199 (511-char items line), 372-375 (4095-char scale file), 395-398 (79-char scale line).
- Evidence: `if(len >= sizeof(line)) len = sizeof(line) - 1;` then the truncated line is still parsed as if complete; same pattern for scale.txt.
- Why wrong: A long description pushing the price past column 511 drops the price (fallback, benign) or cuts it mid-digits (`| 1000` -> `| 10`, wrong price applied). Name/desc silently cut at 63/191 chars (possibly mid-UTF-8-sequence, producing invalid text for the renderer). Scale file past 4095 bytes: tail lines ignored and later edits beyond the cut are invisible to the strcmp cache; a line cut at 79 chars can truncate the number. No warning is logged in any case.
- Effect: wrong displayed price/scale or mojibake card text from an over-long but otherwise valid pak file.
- Suggested fix: if a line/file exceeds the buffer, skip that line (or grow dynamically) and `log_info` the truncation; never parse a knowingly truncated numeric field.

### [F7] UTF-8 BOM breaks the first line of both pak text files — Severity: Low; Category: portability / parsing
- Location: lines 96-101, 194-199 (items.txt); lines 399-412 (scale.txt).
- Evidence: trim/skip logic handles only space/tab (and `#`); a leading `EF BB BF` becomes part of the first SKU / first word / bare number.
- Trigger: items.txt or scale.txt saved with BOM by a Windows editor — plausible for a pak-authored file, and these files are explicitly meant to be hand-edited.
- Effect: first card override silently ignored (unknown SKU), or first scale line silently ignored; rest of file works, making it hard to spot.
- Suggested fix: strip a UTF-8 BOM once at the start of each file buffer before line parsing.


### [F10] Embedded NUL in scale.txt makes later edits invisible to the cache — Severity: Low; Category: malformed file input / stale state
- Location: lines 372-378, 382-398, 423.
- Evidence: parsing is size-aware (`end = text + size`, line loop to `end`), but the change cache is C-string based: `strcmp(text, dress_scale_text)` and `memcpy(dress_scale_text, text, strlen(text) + 1)`.
- Why wrong: With e.g. `RifleLvl3 2\0\nRifleLvl2 2\n`, lines after the NUL are parsed on first read, but the cache stores only up to the NUL; a later edit changing only the `RifleLvl2` value compares equal under `strcmp` and returns early, so it is never applied until text before the NUL also changes.
- Trigger: scale.txt containing a NUL byte (binary/corrupt save) followed by an edit after it.
- Effect: hot-reload silently stops applying part of the file; no log.
- Suggested fix: store the cached length and `memcmp` that many bytes (plus length equality), or reject a buffer containing NUL with a log.

### [F11] Bare scale with leading `+` is silently ignored — Severity: Low; Category: parsing inconsistency
- Location: lines 404-412.
- Evidence: bare-number dispatch accepts only `-`, `.`, or a digit; `+2`/`+0.5` fall through to the word branch, where `sscanf(q, "%63s %f", word, &value)` returns 1 and the line is skipped. Per-dress `RifleLvl3 +2` and bare `.5` are accepted.
- Trigger: scale.txt containing `+0.5` on its own line.
- Effect: the global fit the author wrote is not applied and nothing is logged, while the equivalent per-dress line works.
- Suggested fix: add `*q == '+'` to the line-404 dispatch; the existing `sscanf`/`isfinite`/`> 0` checks still reject `+inf`/`+abc`.

## Suspected issues / needs runtime test
### [S1] Thumbnail scale ignores the dress fit defaults, so card previews are probably inconsistently sized — Severity: Low (suspected); Category: UI/visual
- Location: line 230 `kv6_reload(&store_thumbs[index], path, 0.1F)` vs defaults lines 320-334 (0.3x-5.0x).
- Why suspected: defaults that large imply the raw models are authored at wildly different sizes relative to stock (RifleLvl3 needs 5x, ShotgunLvl2 0.3x — a ~16x spread). Thumbnails use one fixed scale and never consult `dress_scale`, so unless the HUD normalises by bounding box when drawing the square (not verified — hud.c draw code around line 2901 was not read beyond the call), some card models will appear tiny and others overflow/clip.
- How to test: open the store shelf with the real pak; compare RifleLvl3 vs ShotgunLvl2 card squares; check hud.c thumb drawing for normalisation.

### [S2] Bare + per-dress scale interaction contradicts "scales every one of them together" — Severity: Low (suspected); Category: logic/intent
- Location: lines 316-319 (comment) vs 336-340 (`if(dress_scale_one[dress] > 0) return dress_scale_one[dress];`).
- Why suspected: A per-dress line replaces both the default and the global multiplier: with `2` (global) plus `RifleLvl3 5`, RifleLvl3 wears 5, not 10, and changing the global line does not move it — contrary to the comment that a bare number "scales every one of them together". It is also ambiguous whether a per-dress number is absolute (current behaviour: writing `RifleLvl3 1.15` shrinks it from its 5.0 default to 1.15) or relative to the default. May be intended; the comment and code disagree either way.
- How to test: confirm intent with the scale.txt author; try global+per-dress lines live and observe.

### [S3] Dress fit is computed from stock model scale at first-use time and then latched — Severity: Low (suspected); Category: lifecycle/ordering
- Location: lines 342-348, 452-455.
- Why suspected: `dress_stock(gun)->scale` is read inside `dress_reload`. If a dress is first requested before the stock models are loaded (scale 0/default) or the stock model is later reloaded at a different scale (skins system), the dress keeps the stale product until a scale.txt change forces reload. Ordering relative to model loading was not verified.
- How to test: log stock scale at first dress load vs after full init; swap weapon skin/scale and see whether the dress follows.

### [S4] All state is unsynchronised mutable statics; returned pointers are mutable/stable-by-accident — Severity: Low (suspected); Category: threading/API contract
- Location: lines 78-84, 209-215, 233, 311-314, 456.
- Why suspected: `store_tried`/`thumb_tried`/`dress_tried`/scale cache have no locking or atomics, and `smoke_ext_store_thumb/dress` return writable `kv6_t*` into static arrays (a caller freeing/mutating voxels would corrupt every later user). Fine if strictly main-thread render/HUD only, which the seen callers suggest, but nothing in this file enforces or documents it.
- How to test: grep/confirm all callers run on the main thread; consider `const` return if the renderer allows.

### [S5] `time(NULL)` failure or clock steps can freeze scale polling — Severity: Low (suspected); Category: edge case
- Location: lines 312, 362-368.
- Why suspected: If `time()` persistently returns the same failing value, e.g. `(time_t)-1`, it is stored in `dress_scale_at` and every later poll compares equal and returns — hot-reload dead for the process; a single transient `-1` only delays polling until time next differs. A backward clock step similarly delays the next poll until wall time passes the stored value. Extremely unlikely on target platforms; a monotonic clock would remove the class.
- How to test: code inspection only / fault-inject time; low priority.

### [S6] Sized catalogue/default arrays turn a future size bump into NULL-deref or zero scale — Severity: Low (suspected/latent); Category: latent crash / maintainability
- Location: line 37 `store_cards[SMOKE_STORE_CATALOG]`, lines 314/320 `dress_scale_one/defaults[sizeof(store_dresses)/...]`.
- Evidence: arrays are declared with the target size rather than unsized with a count assert. Today counts match exactly (38 catalogue rows = `SMOKE_STORE_CATALOG 38`; 13 defaults = 13 dresses, verified).
- Why suspected, not a current bug: counts match today; if the macro is bumped (new wire item) without adding a row, the trailing card is zero-initialised with `sku == NULL`, and `store_find` line 90 `strlen(known)` / `store_load` line 167 `strlen(store_cards[i].label)` dereference NULL. If a dress is added without a default, its default is `0.0F`, so `dress_scale` returns 0 and the model loads at scale 0 (invisible) with no diagnostic. Likewise dress wire indices (25-37) are magic numbers with no check tying them to catalogue SKUs, so inserting a catalogue row silently re-points every dress.
- Effect: crash or invisible weapon after an otherwise routine content addition; nothing fails at build time.
- Suggested fix: declare arrays unsized and add `_Static_assert(sizeof(store_cards)/sizeof(*store_cards) == SMOKE_STORE_CATALOG, ...)` and the same for defaults vs dresses; optionally assert `strcmp(store_cards[dress.index].sku, expected)==0` in a debug init.

### [F9] Misleading logs: "cards read" counts no-ops/duplicates; "dress wears X" logged even if reload failed — Severity: Low; Category: diagnostics
- Location: lines 131-148, 199-202; lines 347-353.
- Evidence: `store_line` returns 1 for a known SKU even with no fields (`rifle` alone changes nothing, despite the lines 109-110 comment "the line reworded its card") and duplicates each count; log prints that as "%d cards read". `dress_reload` ignores `kv6_reload`'s return and logs `dress wears %.2f` whenever fit != 1 — including when the model failed to load and the old model/scale (per model.h, reload preserves the old model on failure) is still standing.
- Effect: pak debugging is actively misled in exactly the failure cases F4/F6 create.
- Suggested fix: count distinct SKUs actually changed; log the fit only on `kv6_reload(...) == 0`, log the failure otherwise.

## Gameplay / physics / feel risks
No physics, movement, collision, or dt-dependent code exists in this file. Gameplay-adjacent risks are presentational/economic-display only: wrong displayed price (F1/F6), wrong/invisible/oversized weapon dress model (F2/F3/S6/S1/S3), bought tier keeping stock appearance (F4), and a possible once-per-second or on-save frame hitch while in a match (F5). Tier selection itself (`smoke_ext_store_tier`/`smoke_ext_store_dress`) was checked: highest owned tier wins, level 0 ignored, no-store returns -1/NULL so stock behaviour stands, shotgun/spade correctly have no tier-1 dress and grenade has the single RPG rung.

## Suggestions (not bugs)
1. De-duplicate the owned-tier scan shared by `smoke_ext_store_tier` (289-299) and `smoke_ext_store_dress` (437-449) into one helper returning best dress index; removes drift risk between weapon numbers and visuals. Low effort/risk.
2. Guard `store_copy` against `cap == 0` (currently `cap - 1` would underflow `size_t`); unreachable today, one line, prevents a future-caller crash.
3. In `smoke_ext_store_item`, bounds-check before triggering `store_load` (thumb already does), so an invalid index has no file-I/O side effect. Trivial.
4. Log unknown SKU / unknown scale folder once per file version; today typos in pak files are completely silent, which combined with F7 makes authoring errors invisible. Small effort, high debugging value.
5. Make duplicate SKU lines and >4-field lines (extra `|` fields silently ignored, so a `|` inside a description shifts the price field) either documented behaviour or a logged warning. Format decision, no code risk.
6. Move the 4 KB `text` buffer in `dress_scale_poll` off the render call stack (static scratch) if stack headroom on any target is tight; note this trades against S4 reentrancy. Optional.
7. Free thumbnail/dress voxel models on shutdown if a clean-exit/valgrind-clean goal exists; currently process-lifetime statics, harmless in normal play.

## Cross-file checks
- `smoke_ext_store.h:10` — `#define SMOKE_STORE_CATALOG 38`: matches the 38 rows at lines 38-75 (S6 baseline). Categories GUNS/PERKS/CORE = 0/1/2 (lines 13-15).
- `smoke_ext_store.h:19-26` — `struct smoke_store_item { const char* sku; char name[64]; char desc[192]; unsigned char category; short price; unsigned char shown; }`: confirms copy caps and that price is `short` (F1 narrowing). Header lines 38-48 confirm gun numbering 0-4 and tier API contract.
- `smoke_ext.h:136-149` — `struct smoke_store` with `uint8_t owned_count` and `owned[SMOKE_STORE_ITEMS]`; `smoke_ext.c:260-262` validates `owned_count > SMOKE_STORE_ITEMS` and packet length before storing, and `smoke_ext.c:519-521` returns NULL until received. Therefore the owned scans at lines 293/441 cannot overrun via the wire as long as that is the only writer — not counted as a bug in this file.
- `hud.c:2709-2715` — displayed price prefers server-sent price, falls back to `smoke_ext_store_item(index)->price` (bounds F1's impact to display). `hud.c:2764-2769` — buying sends `/buy <sku>`; `hud.c:2873-2878,2901` — shelf skips unshown/owned, calls thumb. `player.c:2584-2621` — dress requested per gun 0-4. `weapon.c:61,162,208,263,302,314` and `hud.c:4932`/`main.c:1318` — tier queried for weapon numbers and RPG check.
- `model.h:102-104` — `kv6_reload` returns int and "preserves the old model on failure": basis for F4/F9 (return ignored here). `file.h:36` — `file_load_sized` signature only; its search-path cost and empty-file behaviour were not verified (F5 caveat).

## Coverage statement
Read in full: lines 1-457 (entire file, 17243 bytes) from numbered output; block table tiles 1-457 contiguously. Cross-file evidence limited to the grep snippets listed above (headers, call sites, upstream validation); no other file was read in full. Could NOT verify: `kv6_reload` internals (scale application, failure modes beyond model.h's comment), `file_load_sized` search cost/empty-file return, HUD thumbnail drawing/normalisation (S1), stock-model load ordering (S3), server-side catalogue parity with these 38 SKUs/prices, thread affinity of all callers (S4), and actual pak contents (items.txt/scale.txt/model presence). No runtime testing was performed; suspected items state how to test.

## Verification pass 1
- Source lines re-read: 457; findings checked: 14 (F1-F9, S1-S5); corrections: 7 — (1) coverage shown-rows wording (lines 64,65,67-75; 63/66 unshown); (2) F2 severity Medium->Low (local hot-reloadable file, no crash proven); (3) F3 empty-file claim made conditional on unverified `file_load_sized` zero-byte return; (4) F4 extended: scale cache/fits committed at lines 423-425 before reloads, so a failed scale-change reload does not retry on unchanged text; (5) F5 qualified to frames calling `smoke_ext_store_dress` after store received, not literally forever; (6) F8 moved to suspected S6 and references updated; (7) S5 corrected: a single transient `time()==-1` only delays polling, persistent same-value failure is required to freeze it.
- False positives removed/downgraded: F8 downgraded to S6 (counts match today: 38 catalogue rows, 13 defaults; future-edit hazard only, not a current confirmed bug).
- Missed findings added: F10 (embedded NUL in scale.txt defeats strcmp/strlen cache, later edits after NUL ignored), F11 (bare `+`-signed scale silently ignored).
- Coverage fixes: shown-rows wording above; scale-poll row now lists F10/F11; F8 references changed to S6. Block table otherwise tiles 1-457 contiguously with correct ranges.
- Remaining unverified: `kv6_reload` internals beyond its int return/old-model-preservation comment, `file_load_sized` search cost and zero-byte return, HUD thumbnail normalisation (S1), stock-model load ordering (S3), thread affinity (S4), server catalogue parity, and actual pak contents; no runtime testing.
