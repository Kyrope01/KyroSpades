# Audit: src/parson.c
- Lines/bytes: 2466 lines, 82730 bytes. Vendored Parson 1.5.1 (MIT, lines 2-25), a single-file JSON parser/serializer: DOM values/objects (open-addressing hash)/arrays, recursive-descent parser, recursive serializer, dot-path accessors, validation/equality/deep-copy, and global allocator/format hooks.
- Integration found by cross-file grep: `json_parse_string` is used on network/server data (hud.c server-list and tower-defense co-op responses, updater.c response bodies, ping.c, discord_ipc.c, mapsearch.c), so parser strictness/DoS findings are live. No in-game callers were found for the global setters, `json_parse_file*`, `*_with_comments`, serialize-to-buffer/file, dot APIs, remove/clear, deep-copy/validate/equals (only parson.h declarations); `json_object_set_value` is used in discord_ipc.c/rpc.c. Latent-API findings are severity-discounted accordingly.
- Overall risk verdict: **Medium**. No Critical/High in current integration; the parser is generally careful about allocation-failure cleanup, but it silently accepts trailing/invalid data, rejects some valid data, passes invalid UTF-8 through, has no breadth/size cap for untrusted payloads, and several latent API paths can crash or corrupt memory if ever wired up.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-63 | License, version check, includes, sscanf/strcpy poison macros | Vendored header, compile-time version match | OK |
| 64-149 | Constants, globals, JSON_String/Value/Object/Array types | STARTING_CAPACITY 16, MAX_NESTING 2048, allocator/format globals | F12, F20, S3 |
| 150-202 | Forward declarations | Internal prototypes | OK |
| 203-270 | read_file, remove_comments | Whole-file read; blank /* */ and // comments outside strings | F7, F8, F9 |
| 271-327 | parson_strndup/strdup, hex_char_to_int, parse_utf16_hex, num_bytes_in_utf8_sequence | Duplication, hex, UTF-8 lead-byte classification | F7, F16 |
| 328-416 | verify_utf8_sequence, is_valid_utf8, is_decimal, hash_string | UTF-8 validation, number pre-check, djb2 hash | F3, F5, F10 |
| 417-474 | json_object_make, json_object_init | Allocate object + 5 parallel arrays, item_capacity=0.7*cell_capacity | F16, S5 |
| 475-563 | json_object_deinit, grow_and_rehash, get_cell_ix | Free/rehash (doubling), linear-probe lookup | F10, F16, S4 |
| 564-617 | json_object_add, json_object_getn_value | Insert (rejects duplicates), lookup | F6, F10 |
| 618-697 | json_object_remove_internal, dotremove_internal, json_object_free | Backward-shift deletion, swap-last compaction, recursive dot-remove | F7, F19, S4 |
| 698-750 | json_array_make/add/resize/free | Grow-by-doubling array | F14, F16 |
| 751-784 | json_value_init_string_no_copy, skip_quotes | String value ctor, scan quoted span | OK (see F4) |
| 785-901 | parse_utf16, process_string, get_quoted_string | \u/surrogate decoding, escape processing into malloc'd copy | F4 |
| 902-999 | parse_value, parse_object_value | Dispatch, nesting cap, object grammar | F2, F6, F20, S1 |
| 1000-1100 | parse_array/string/boolean/number/null_value | Array grammar (trims capacity), literals, strtod numbers | F2, F3, F20 |
| 1101-1268 | APPEND_STRING/INDENT macros, json_serialize_to_buffer_r | Recursive serializer, counting mode when buf==NULL | F11, F12, S1, S6 |
| 1269-1339 | json_serialize_string | Escapes controls/quotes/slashes, raw bytes otherwise | F4, F11 |
| 1340-1386 | json_parse_file(_with_comments), json_parse_string(_with_comments) | Parser entry points, BOM skip attempt | F1, F2, F7, F8 |
| 1387-1496 | Object getters, dotget, has_value family | NULL-tolerant getters except dot-name | F7 |
| 1497-1539 | Array getters | Bounds-checked accessors | OK |
| 1540-1595 | Value getters, json_value_free | Type/parent/string/number/bool access, recursive free | S1 |
| 1596-1688 | json_value_init_object/array/string(_with_len)/number/boolean/null | Ctors; string validates UTF-8, number rejects NaN/Inf | F5 |
| 1689-1778 | json_value_deep_copy | Recursive copy with cleanup | S1 |
| 1779-1902 | Serialization size/to_buffer/to_file/to_string (+pretty), free_serialized_string | Size-then-write, file output | F11, F12, F13, F17 |
| 1903-2063 | Array remove/replace/clear/append (+typed wrappers) | Mutation, parent!=NULL ownership guard | F14 |
| 2064-2151 | json_object_set_value + typed wrappers | Insert-or-replace | F14 |
| 2152-2289 | dotset_value + wrappers, object remove/dotremove/clear | Creates intermediate objects, error rollback | F7, F15, F19 |
| 2290-2414 | json_validate, json_value_equals | Schema-ish validation, epsilon equality | F18, S1 |
| 2415-2466 | Short aliases, json_set_allocation/escape/float_format/number_function | Global configuration | F7, F12, S3 |

## Confirmed bugs
### [F1] UTF-8 BOM check fails on signed-char platforms; with_comments has no BOM handling — Severity: Medium; Category: portability/logic
- Location: 1367-1369, 1373-1386. Evidence: `if (string[0] == '\xEF' && string[1] == '\xBB' && string[2] == '\xBF')`
- Why wrong: `'\xEF'` is an int constant 239; where plain char is signed (x86/x86-64 Linux/Windows) `string[0]` promotes to -17, never equal. The BOM skip is dead code there; on unsigned-char (many ARM) it works. `json_parse_string_with_comments` never attempts BOM removal at all.
- Trigger: server/file sends EF BB BF + `{"a":1}` to any current `json_parse_string` caller on x86. Effect: parse_value sees 0xEF, returns NULL; whole server-list/update payload rejected. Fix: compare `(unsigned char)string[0] == 0xEF` etc., and apply in both entry points (before comment stripping).

### [F2] Trailing garbage after top-level value silently accepted — Severity: Medium; Category: parser strictness/untrusted input
- Location: 1363-1371, 1382-1385; prefix literals 1065-1100. Evidence: `return parse_value((const char**)&string, 0);` with no EOF check.
- Why wrong/trigger: `{} garbage`, `[1] [2]`, `123abc`, `truefalse`, `nullx`, `1e` (strtod leaves `e`) all parse successfully as the first value. Concatenated/truncated-then-appended network responses, or a proxy error page appended to JSON, are silently accepted; integrity checks downstream see a "valid" prefix. Fix: after parse_value, SKIP_WHITESPACES and require `*string=='\0'`, else free value and return NULL.

### [F3] Number grammar: valid 0e1 rejected, invalid -, -.5, 1., 0. accepted, underflow to 0 — Severity: Medium; Category: logic/edge cases
- Location: 383-396 (is_decimal), 1078-1091 (parse_number_value). Evidence: `if (length > 1 && string[0] == '0' && string[1] != '.') return PARSON_FALSE;` and no `end == *string` check after strtod.
- Why wrong/trigger: (a) `0e1`/`-0e1` are valid JSON but rejected (next char `e`, not `.`) — a server emitting `0e0` breaks the whole document. (b) `-` alone: strtod converts nothing, is_decimal(ptr,0) passes, returns number 0 without consuming input (top-level `json_parse_string("-")` yields 0; inside containers it then fails confusingly). (c) `-.5`, `1.`, `0.`, `1.e5` accepted via strtod's wider grammar. (d) `1e-400` sets ERANGE but only overflow (HUGE_VAL) is rejected, so it silently becomes 0. Overflow `1e999` is rejected (arguably fine).
- Effect: valid payloads dropped; malformed payloads coerced to numbers. Fix: hand-validate JSON number grammar `-?(0|[1-9]\d*)(\.\d+)?([eE][+-]?\d+)?` before strtod, require full consumption, decide/document underflow policy.

### [F4] Parsed strings/keys are not UTF-8 validated; invalid bytes pass through to output — Severity: Medium; Category: untrusted input/encoding
- Location: 835-888 (process_string copies any byte >=0x20), 1270-1335 (serializer emits raw). Evidence: `} else { *output_ptr = *input_ptr; }`
- Why wrong: `json_value_init_string_with_len` validates UTF-8 (1639), but the parser path does not: overlong encodings, UTF-8-encoded surrogates (ED A0 80), 0xFF, truncated sequences in server strings/keys are stored and re-serialized verbatim.
- Trigger/effect: hostile/buggy server sends `{"name":"\xff\xfe"}` (raw bytes); downstream text rendering/filenames/logging assuming UTF-8 may mojibake, truncate, or in worst case mis-handle. Fix: run is_valid_utf8 (after F5 fix) on processed string/key in get_quoted_string, reject on failure.

### [F5] verify_utf8_sequence reads past end of truncated multi-byte sequence — Severity: Medium; Category: memory/OOB read (latent API)
- Location: 329-381. Evidence: `} else if (*len == 4 && IS_CONT(string[1]) && IS_CONT(string[2]) && IS_CONT(string[3])) {` with no end pointer; is_valid_utf8 only bounds the loop start.
- Why wrong/trigger: `json_value_init_string_with_len(buf,2)` where buf is an exact 2-byte allocation `{0xF0,0x9F}` reads buf[2], buf[3] out of bounds. Worse, if following heap bytes happen to be continuation bytes forming a valid code point, the truncated string is accepted and the loop jumps past string_end. With a length-delimited substring of a larger buffer it instead reads the bytes after `length` and can accept a sequence truncated at `length`; a plain NUL-terminated string is saved by the terminator failing IS_CONT.
- Effect: ASan crash / info-dependent accept-reject. Fix: pass remaining length into verify_utf8_sequence; fail if `*len > remaining` before touching continuation bytes.

### [F6] Duplicate object keys reject the entire document — Severity: Low; Category: interop/logic
- Location: 575-580, 975-981. Evidence: `if (found) { return JSONFailure; }` in json_object_add; parse_object_value frees everything on add failure.
- Trigger/effect: `{"a":1,"a":2}` (including via `\u0061` alias) from a server/producer that emits duplicates (last-wins is the common convention) yields NULL for the whole payload, not just the key. JSON leaves duplicate handling open, so this is a policy bug rather than spec violation. Fix: in parse path, replace existing value (freeing old) or keep first; at minimum document. Note json_object_set_value already implements replace.

### [F7] Inconsistent NULL handling: several public APIs dereference NULL — Severity: Low; Category: crash/API contract (mostly latent)
- Location: 1376 `parson_strdup(string)` (json_parse_string_with_comments(NULL) vs json_parse_string which checks); 205 fopen(filename) via json_parse_file(NULL); 1805/1865 fopen(filename) in serialize_to_file(_pretty)(value,NULL); 1422/682/635 strchr/strlen(name) in dotget/dotremove/remove with NULL name (object NULL is checked, name is not); 2443-2446 json_set_allocation_functions(NULL,NULL) installs null function pointers called on next allocation; 283-285 parson_strdup(NULL).
- Trigger/effect: any future caller passing a possibly-NULL path/name (e.g. failed config path lookup) crashes instead of getting JSONFailure/NULL, unlike sibling APIs. Fix: NULL-check name/filename/string at each public entry; reject NULL allocator pair (or restore defaults).

### [F8] remove_comments mis-handles comment/string interplay and EOF line comments — Severity: Low; Category: logic (unused in game)
- Location: 237-270, 1380-1381 (/* pass runs before // pass).
- Why wrong/trigger: (a) `/*` inside a `//` comment is treated as a block start in pass 1: `// /*\n{"a":"*/"}` blanks through the `*/` inside the string, corrupting the document. (b) A quote inside a `//` comment toggles in_string for pass 1: `// "\n{"a":"/*x*/"}` causes the in-string `/*x*/` to be blanked, silently changing the value to "". (c) `{"a":1 //x }` with no trailing newline: strstr for "\n" fails, comment left in place, parse fails. (d) Unterminated `/*` leaves the tail unparsed-by-design but only the opener blanked. Escaped-flag also applies outside strings.
- Fix: single-pass scanner with explicit states (string/line-comment/block-comment); treat EOF as line-comment terminator.

### [F9] read_file: text mode, unchecked fseek, long size, short-read/empty conflation, no cap — Severity: Low; Category: file input/portability (unused in game)
- Location: 204-235. Evidence: `FILE *fp = fopen(filename, "r"); fseek(fp, 0L, SEEK_END); pos = ftell(fp);` fseek result ignored; `if (size_read == 0 || ferror(fp)) return NULL;`
- Why wrong/trigger: Windows text mode translates CRLF (ftell size overstates bytes; handled for NUL placement but content altered). Files >2GB break where long is 32-bit (Windows) — pos negative is caught, but legitimate large files fail. A file truncated between ftell and fread (short read, no ferror) is accepted as a shorter document, and embedded NUL bytes silently truncate it (masked further by F2). Empty file is indistinguishable from I/O error, and zero-size special files (e.g. procfs entries with ftell==0 but readable content) return NULL without ever reading the content. No size cap: a huge file forces a huge allocation. Fix: "rb", check fseek, use fstat/off_t or chunked read loop, require size_read==size_to_read, cap size.

### [F10] No breadth/total-size cap and collision-prone hash: untrusted-payload DoS amplification — Severity: Medium; Category: DoS/performance
- Location: 64-65 (only MAX_NESTING), 398-416 djb2, 534-563 linear probing, 565-599 add.
- Why wrong/trigger: Depth is capped at 2048 but node count/string bytes are unbounded; each value/object/array/key is a separate malloc, so a multi-MB server response of `[0,0,0,...]` or many-key objects amplifies memory several-fold and hitches the frame/thread parsing it. djb2 with power-of-two masking is trivially collidable: crafted keys sharing low hash bits make every insert/lookup scan the probe cluster (plus strlen per same-hash candidate, 556), giving quadratic parse time for a keys-heavy object.
- Effect: server-list/updater/co-op payload from a hostile or compromised endpoint can stall/OOM the client. Fix: enforce caller-side max input bytes and/or add node/key budget in parser; use a stronger/seeded hash; cache key lengths.

### [F11] Serialization length accumulated in int: >2GiB output overflows — Severity: Low; Category: integer overflow
- Location: 1125-1268, 1270-1335, 1779-1783. Evidence: `int written = -1, written_total = 0;` and `return res < 0 ? 0 : (size_t)(res) + 1;`
- Why wrong/trigger: A string value >~2GiB (or aggregate output) overflows written_total (signed UB); if it wraps to a small positive, json_serialization_size reports a small size, json_serialize_to_string mallocs that, and the write pass APPEND_STRING/memcpy (1108-1116, no bounds) overruns the heap buffer. Unrealistic for game payloads today, hence Low. Fix: accumulate in size_t with overflow checks, return -1 on excess.

### [F12] Custom float format / number function sprintf into fixed 64-byte buffer unbounded — Severity: Medium; Category: memory/stack overflow (latent; setters unused in game)
- Location: 67-73, 1240-1254, 2452-2466. Evidence: `written = sprintf(num_buf, parson_float_format, num);` where num_buf is `char num_buf[PARSON_NUM_BUF_SIZE]` (64) in size pass, or the destination buffer in write pass.
- Why wrong/trigger: `json_set_float_serialization_format("%.100f")` or `"%1000f"` writes >64 bytes over the stack buffer during json_serialization_size; `"%s"`/`"%d %d"` is varargs type confusion. The JSON_Number_Serialization_Function typedef (parson.h:75) likewise receives no capacity. Default "%1.17g" (~25 chars) is safe. Fix: snprintf with PARSON_NUM_BUF_SIZE and fail on truncation; validate format contains exactly one float conversion; document callback capacity. Also set_float_format silently falls back to default if strdup fails (2461).

### [F13] json_serialize_to_buffer(_pretty) with NULL buf crashes or falsely succeeds — Severity: Low; Category: API/null deref (latent)
- Location: 1785-1796, 1845-1856, 1242-1251. Evidence: only `buf_size_in_bytes < needed` is checked; write pass passes num_buf=NULL, and number case does `sprintf(num_buf,...)` when buf==NULL.
- Trigger/effect: `json_serialize_to_buffer(num_value, NULL, 100)` segfaults in sprintf(NULL); for a value containing no numbers (string/bool/null, or a container thereof) APPEND_STRING treats NULL as counting mode and returns JSONSuccess having written nothing. Fix: `if (!buf) return JSONFailure;`

### [F14] Ownership guard does not prevent cycles: ancestor can be inserted into its own descendant — Severity: Medium; Category: memory/logic (set_value is used in game)
- Location: 1915-1923, 1997-2002, 2064-2074. Evidence: checks are only `value->parent != NULL`.
- Why wrong/trigger: A root value has parent==NULL, so `json_array_append_value(json_array(root), root)`, or `json_object_set_value(child_object, "x", root)`, succeeds and creates a cycle. json_value_free/serialize/deep_copy/equals then recurse infinitely (stack overflow) or double-free. Current discord/rpc uses build fresh trees, so this needs a future caller mistake or data-driven tree assembly. Fix: walk value's would-be ancestors (via wrapping_value/parent chain of the container) and reject if value is among them; also reject container's own wrapping value.

### [F15] dotset error rollback leaves value->parent dangling — Severity: Low; Category: UAF-adjacent/state corruption (latent)
- Location: 2187-2199 with 619-677. Evidence: `json_object_dotremove_internal(new_object, dot_pos + 1, 0); json_value_free(new_value);`
- Why wrong/trigger: On name_copy/add failure after the leaf was set into freshly-created intermediate objects, rollback removes the leaf with free_value=0 but remove_internal never resets `value->parent`; the intermediates are then freed, leaving the caller's retained value with a dangling parent pointer. Typed wrappers free the value (parent unused), but a direct dotset_value caller reusing it finds append/set permanently rejecting it (parent!=NULL) and json_value_get_parent returning a freed pointer.
- Fix: in remove_internal, when !free_value, set removed value->parent=NULL before compaction.

### [F16] Unchecked allocation-size multiplications and unsigned-int loop truncation — Severity: Low; Category: integer overflow
- Location: 274 `parson_malloc(n + 1)`; 445 `(unsigned int)(capacity * 0.7f)`; 451-455, 510 `cell_capacity * 2`, 714 `capacity * 2`, 730, 837 `input_len + 1`, 221 `size_to_read + 1`; loop counters `unsigned int i` vs size_t capacities at 435/463, 477, 509, 538.
- Why wrong: None check wrap-around; on 32-bit size_t a near-SIZE_MAX request wraps to a small malloc then memcpy/memset overruns. In practice OOM or input-size limits hit first (hence Low), and item_capacity float cast loses precision at huge capacities. Fix: checked mul/add helpers (e.g. if capacity > SIZE_MAX/elem_size fail); use size_t counters; also check get_cell_ix result != OBJECT_INVALID_IX in json_object_add/set_value before writing cells[cell_ix] (590-591, 2097-2098), currently only reachable via the huge-capacity truncation above since count<=0.7*cell_capacity otherwise guarantees an empty cell.

### [F17] Serialize-to-file truncates in place, text mode, partial write leaves corrupt file — Severity: Low; Category: file integrity (latent)
- Location: 1798-1818, 1858-1878. Evidence: `fp = fopen(filename, "w"); if (fputs(...) == EOF) ...`
- Why wrong/trigger: Existing save/config is truncated before writing; crash/power loss/disk-full mid-fputs leaves a partial file with no backup. "w" translates \n to CRLF on Windows in pretty mode. fputs also cannot report partial byte counts. Fix: write to temp file in same directory + rename; "wb"; fwrite with length check.

### [F18] json_value_equals: NULL equals NULL, absolute-epsilon numbers — Severity: Low; Category: logic (latent)
- Location: 2350-2413. Evidence: `case JSONError: return PARSON_TRUE;` and `fabs(a-b) < 0.000001`.
- Why wrong/trigger: json_value_equals(NULL,NULL)==true (both JSONError), so "both failed to parse" compares equal — dangerous if used for change detection. Epsilon makes 0 vs 9e-7 equal but 1e12 vs 1e12+0.5 unequal (relative error tiny). Object comparison also does a hash lookup per key (2388-2389) instead of using value_at. Fix: JSONError compares false (or document); use exact or relative epsilon.

### [F19] json_object_remove reorders remaining keys — Severity: Low; Category: logic/serialization determinism (latent)
- Location: 649-657. Evidence: last item is swapped into the removed slot (`object->names[item_ix] = object->names[last_item_ix];`).
- Trigger/effect: Removing any non-last key moves the last key into its position, so serialized output order changes unexpectedly (diffs, signatures, golden files). Insertion order is otherwise preserved (including across rehash). Fix: if order matters to callers, memmove-shift items and fix their cell_ixs entries; otherwise document.


### [F20] Trailing commas and non-JSON whitespace (VT/FF) accepted — Severity: Low; Category: parser strictness/untrusted input
- Location: 81 (SKIP_WHITESPACES), 982-990 (object), 1030-1038 (array). Evidence: after a comma, `if (**string == '}') { break; }` / `if (**string == ']') { break; }` then the closing-bracket check succeeds; whitespace skipping is `while (isspace((unsigned char)(**str)))`.
- Why wrong/trigger: `{"a":1,}` and `[1,]` parse successfully, as do documents using vertical tab (0x0B) or form feed (0x0C) as whitespace, although JSON allows only space/tab/LF/CR and no trailing comma. Like F2 this masks producer bugs and creates a differential against strict downstream parsers/validators.
- Effect: malformed server payloads silently accepted as valid. Fix: remove the break-on-close after a comma so the next member/element parse fails on the bracket; replace isspace with an explicit JSON-whitespace check (also removes the locale part of S2 for whitespace).

## Suspected issues / needs runtime test
### [S1] Recursion depth: 2048-deep parse, then free/serialize/deep-copy/validate/equals/dot-paths recurse unboundedly — Severity: Medium (suspected); Category: stack overflow
- Location: 65, 903-926, 1579-1594, 1125, 1689, 2290, 2350, 679-692, 1421-1428, 2152-2175.
- Evidence: MAX_NESTING 2048 with parse_value->parse_object_value->parse_value frames per level; programmatically built trees and dot-names (`a.a.a...`) have no depth cap at all in free/serialize/dotget/dotset/dotremove. Pretty-serializing a 2048-deep nest also emits O(depth^2) indent bytes (~16MB from a ~4KB payload; pretty API unused in game).
- Test: parse `[[[...]]]` at depth 2048 on the smallest thread stack used in game (server-list thread), then json_value_free + serialize pretty; run under ASan/stack-usage instrumentation. Fix if tight: lower MAX_NESTING for network data (e.g. 128-256), iterative free.

### [S2] Locale dependence of strtod/sprintf/isspace — Severity: Low (suspected); Category: portability
- Location: 81, 1082, 1248-1250. In a comma-decimal locale, `1.5` parses as 1 (then F2 may mask it at top level or fail inside containers) and serialization emits invalid JSON `1,5`; isspace set also varies.
- Cross-file check found no setlocale call in src (only a comment in pie_menu_ext.c:246 claiming C locale), so currently dormant; a platform/library init could change it. Test: setlocale(LC_ALL,"de_DE.UTF-8") round-trip. Fix: locale-independent number parse/format (strtod_l with C locale / custom).

### [S3] Global state not thread-safe; allocator swap while values alive — Severity: Low (suspected); Category: concurrency (setters unused in game)
- Location: 95-102, 2443-2466. parson_malloc/free, escape_slashes, float_format, number function are unsynchronized globals; json_set_float_serialization_format frees the old string with the current parson_free (2461 area: 2453-2455) which may differ from the allocator that created it if allocation functions were swapped; swapping allocators with live DOM values makes json_value_free use the wrong free.
- Test: only relevant if setters are ever adopted; TSan with concurrent parse+set. Fix: document init-only, or thread-local/atomics.

### [S4] Backward-shift deletion / rehash correctness under heavy collisions — Severity: Low (suspected); Category: logic
- Location: 504-532, 619-677. The Knuth-R style shift condition (668-669) and swap-last compaction look correct on inspection, including updating the swapped item's cell (656), but this is exactly the code that breaks on wrap-around probe chains.
- Test: build with PARSON_FORCE_HASH_COLLISIONS (399-402), random insert/remove/lookup fuzz vs a reference map, including remove-then-reinsert and clear-then-reuse. No defect asserted without that run.

### [S5] json_object_init error state and capacity<2 edge — Severity: Low (suspected); Category: latent state
- Location: 434-474. On malloc failure the five pointers are freed but not NULLed and capacities not reset; current callers discard the object (make frees it, grow uses a throwaway local) so it is not reachable today. Separately capacity=1 would give item_capacity=0 and malloc(0) may return NULL (spurious failure); if it returns a pointer, add/set_value still grow before writing (count>=item_capacity), so no write-past follows. Internal capacities are 0 or >=16 doubling, so unreachable anyway. Fix defensively: NULL pointers on error, clamp item_capacity>=1.

### [S6] Size/write two-pass serialization assumes no mutation between/within passes — Severity: Low (suspected); Category: reentrancy (latent)
- Location: 1785-1795, 1820-1837, 1245-1246. json_serialize_to_buffer measures, then writes with unchecked APPEND_STRING; a custom number-serialization callback that mutates the tree (or another thread does) during the write pass can make output exceed the measured buffer. No callback is registered in game. Test only if callback adopted. Fix: bounds-aware append, or document no-mutation.

## Gameplay / physics / feel risks
N/A directly: this is a data-format library with no dt/physics/input. Indirect risks are F2/F3/F4/F6 (server-list, co-op, updater payloads silently misparsed or wholly rejected -> empty server browser / failed update check), F1 (BOM payload rejected), F10/S1 (parse hitch/OOM/stack crash on hostile payload, felt as freeze), and F17 if ever used for saves (corrupt save on crash).

## Suggestions (not bugs)
1. Patch the vendored copy minimally (F1 unsigned-char BOM, F2 EOF check, F3 grammar, F5 bounds, F7 NULL checks, F20 trailing-comma/whitespace) and add a JSONTestSuite-style regression corpus; benefit: fixes live network path; risk: small, but track divergence from upstream 1.5.1. Effort: low-medium.
2. Add a parse budget for network callers (max bytes before parse, lower nesting cap): rejects F10/S1 payload classes early. Effort: low (caller-side size check today).
3. Validate UTF-8 in parser (F4) and decide duplicate-key policy (F6) explicitly; log parse failures with a byte offset (currently all failures are bare NULL, painful to debug server payloads). Effort: medium.
4. Performance: serialization traverses 3x (size, size again inside to_buffer, write; 1822+1787+1791) — collapse to 2 or 1 growing-buffer pass; process_string double-allocates and copies (840+877); json_object_add/get_cell_ix recompute strlen(name) repeatedly (575/577, 556) — cache key length/hash. Benefit if serializing per-frame or parsing large lists. Effort: low-medium, low risk.
5. Replace djb2 with a seeded stronger hash or cap keys per object (F10); keep PARSON_FORCE_HASH_COLLISIONS fuzz (S4) in CI. Effort: low.
6. Use size_t for serialization totals and snprintf for numbers (F11/F12); validate float format at set time and return/report failure instead of silent fallback. Effort: low.
7. Document ownership/threading contract in parson.h usage notes: root-into-descendant ban (F14) until fixed, setters init-only (S3), remove reorders keys (F19), equals/validate semantics (F18; validate's null/empty wildcards at 2302/2310/2326 are by-design but surprising). Effort: trivial.
8. If file APIs are ever adopted: binary mode, atomic temp+rename writes, size-capped reads (F9/F17); otherwise consider deleting unused API surface (dot/remove/validate/equals/file) to shrink audit/attack surface. Effort: low.

## Cross-file checks
- Grep over /mnt/data/game_src_audit/src (excluding parson.c) for parse/set-global/serialize-buffer-file/dot/remove/append-set/deep-validate-equals/setlocale-threads/free symbols, counts + sample lines only; no other file read in full.
- Parse callers: hud.c:6315,6336,6422,7427 (serverlist response),7809 (co-op response); updater.c:359,430 (response.body) plus one more; ping.c:252; discord_ipc.c:636; mapsearch.c:72 — establishes untrusted-input exposure for F1-F6/F10.
- Setters/serialize-to-buffer/file/dot/remove/clear/deep-copy/validate/equals: only parson.h declarations (e.g. 79-92 setters, 109-117 serialize, 152-199 dot/remove, 123/135/250 equals/validate/deep-copy) — establishes latent status of F7-F9/F12/F13/F15/F17-F19.
- json_object_set_value: discord_ipc.c:655,672; rpc.c:74,88 — F14 relevance. json_value_free: hud/updater/ping/discord/mapsearch/rpc — S1 relevance.
- parson.h:38-42 version 1.5.1 matches impl check; parson.h:68/75 allocator and number-function typedefs (no capacity argument, F12).
- setlocale: no call found (pie_menu_ext.c:246 comment only); pthread_create sites exist (hud.c:6573 serverlist thread etc.) — S2/S3 context.
- Arithmetic checks batched in same call: item_capacity values (16->11, 32->22, 64->44), signed-char BOM (-17 != 239), is_decimal rejecting 0e1, num_buf 64 vs %1000f.

## Coverage statement
Read every line: 1-1600 and 1601-2466 (2466 lines total) from numbered output; block table tiles 1-2466 contiguously. Cross-file work was grep-only as listed above; parson.h was not read in full (only matched declaration lines), and caller-side guards (e.g. whether hud.c NULL/size-checks response_data before 6422/7427) were not verified. Not verified by execution: S1 stack depth on game thread stacks, S4 deletion fuzz, locale behavior (S2), actual compiler signedness of plain char in the game build (F1 assumes x86-style signed char), and whether response bodies are size-capped before reaching json_parse_string (affects F10 severity).

## Verification pass 1
- Source lines re-read: 2466; findings checked: 25 original (F1-F19, S1-S6), all line numbers/evidence/triggers re-verified against source; cross-file grep re-run for parse/setter/serialize/dot/remove/append/deep-copy/validate/equals/string_with_len/setlocale symbols, confirming the live-vs-latent split in the header.
- Corrections: 8 — (1) F5: NUL-terminated-string sentence was wrong (terminator fails IS_CONT, no read past it); replaced with the length-delimited-substring acceptance case. (2) F9: added zero-size special-file (procfs) return-NULL case. (3) F13: qualified false-success case to values containing no numbers (a number anywhere segfaults). (4) S5: capacity=1 write-past claim disproved (add/set grow first); retained only malloc(0) spurious-failure/error-state. (5) S1: added pretty-serialize O(depth^2) indent amplification. (6) F16: added unchecked OBJECT_INVALID_IX cell write in add/set_value under huge-capacity truncation. (7) Coverage table F20 tags (see below). (8) Suggestion 1 now lists F20.
- False positives removed/downgraded: none as whole findings (only the S5 sub-claim in correction 4); no severity changes, no promotions — S1-S6 remain genuinely runtime-dependent.
- Missed findings added: F20 (trailing commas and VT/FF whitespace accepted, Low).
- Coverage fixes: ranges already tiled 1-2466 contiguously with matching block names; added F20 to rows 64-149, 902-999, 1000-1100.
- Remaining unverified: S1 stack depth on game thread stacks, S4 deletion fuzz under PARSON_FORCE_HASH_COLLISIONS, S2 locale behavior, actual plain-char signedness in the game build (F1), and caller-side size caps before json_parse_string (F10 severity).
