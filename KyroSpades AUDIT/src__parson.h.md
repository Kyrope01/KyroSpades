# Audit: src/parson.h
- Lines/bytes: 275 lines, 14217 bytes.
- Role: Vendored public header for Parson 1.5.1 (lines 2-25), a small C JSON library. It contains only declarations, opaque types, enums and contract comments — no executable code, macros with bodies, or inline functions. In this game it is included by discord_ipc.c, hud.c, mapsearch.c, ping.c, rpc.c, updater.c and parson.c (cross-file grep), so its contract ambiguities affect parsing of server/updater/Discord/map data and serialization, even though parser/serializer bugs proper live in parson.c (separate audit).
- Overall risk verdict: **Medium integration risk, low intrinsic risk.** The header itself cannot crash, leak or corrupt memory; every serious hazard is an underspecified contract (ownership on failure, borrowed-pointer lifetime, ambiguous error sentinels, undefined `PARSON_NUM_BUF_SIZE`, global mutable config, no length/depth-bounded parse) that callers must guess at. At least one caller already contains defensive probing that exists only because of F2. No Critical/High confirmed defect is provable from this file alone; the potentially High item (unbounded recursive parse of untrusted input, S1) needs parson.c/runtime evidence.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-25 | Blank line, MIT licence, Parson 1.5.1 attribution | Vendored-code provenance | OK; note version age, see Suggestions |
| 26-43 | Include guard, `extern "C"` open (+ xcode `#if 0` brace trick), version macros 1.5.1 | C/C++ linkage, version identity | OK |
| 44-75 | `<stddef.h>`, opaque `JSON_Object/Array/Value`, value-type enum (-1,1..6; 0 unused), status enum, allocator + number-serializer function-pointer typedefs | Core types; only include is stddef, good hygiene | F3 (buf-size macro referenced, not defined), S5 |
| 76-92 | Global config: `json_set_allocation_functions`, `json_set_escape_slashes`, `json_set_float_serialization_format`, `json_set_number_serialization_function` | Process-global allocator/escaping/number formatting | F3 |
| 93-106 | `json_parse_file[_with_comments]`, `json_parse_string[_with_comments]` | Parse first value from NUL-terminated file/string, NULL on error | S1, S2, S6 |
| 107-120 | Serialization + pretty variants: size, to-buffer, to-file, to-string, `json_free_serialized_string` | Output API | F6, F7 |
| 121-135 | `json_value_equals`, `json_validate` (+ long permissive-semantics comment) | Comparison and schema-ish validation | S6, Suggestions |
| 136-158 | Object getters and dotget getters (value/string/len/object/array/number/boolean) | Borrowed-pointer field access, dot paths | F1, F2, F4, S4 |
| 159-172 | Object count/name/value_at/wrapping_value, has_value[_of_type], dothas variants | Enumeration and presence tests | F2, F4, S5, S6 |
| 173-199 | Object set/dotset (value/string/len/number/boolean/null), remove, dotremove, clear | Mutating insertion with ownership transfer for `*_set_value` | F2, F5, S3, S4 |
| 200-212 | Array getters, count, wrapping_value | Indexed borrowed access | F1, F2, F4 |
| 213-238 | Array remove (order may change), replace_*, clear, append_* | Mutating array ops, ownership transfer for value variants | F2, F5, S3 |
| 239-251 | Value init object/array/string/len/number/boolean/null, deep_copy, free | Constructors/destructor; string init documented as copying | F2, F5, F7, S3 |
| 252-269 | Value getters (type/object/array/string/len/number/boolean/parent) and short aliases `json_type/object/array/string/string_len/number/boolean` | Typed extraction from a value | F1, F4, S5 |
| 270-275 | Close `extern "C"`, close include guard | — | OK |

## Confirmed bugs
### [F1] Error sentinels collide with valid data; several getters document no failure value at all — Severity: Medium; Category: API contract / silent wrong data
- Location: lines 141-146, 153-158, 205-210 (object/dot/array getters); 253-269 (value getters and aliases).
- Evidence: `double json_object_get_number(...); /* returns 0 on fail */`, `int json_object_get_boolean(...); /* returns -1 on fail */`, while `json_value_get_number`, `json_value_get_boolean`, `json_number`, `json_boolean` (258-259, 268-269) have no failure comment at all. `*_get_string_len`, `json_object_get_count`/`json_array_get_count`, and the pointer getters by index (`json_object_get_name`/`get_value_at` 162-163, array getters 204-208) document no failure value at all for missing/wrong-type/NULL/out-of-range index; if (as is conventional) they return 0/NULL, 0 also collides with `""`/empty.
- Why wrong: missing field, wrong JSON type and a genuine `0`/`false`-adjacent value are indistinguishable without a separate `has_value_of_type` probe, which the header never tells callers to do. Boolean `-1` is at least out-of-band; number `0` is not.
- Trigger/specific case: server/config JSON omits or retypes a numeric field. Cross-file: hud.c:6444/6447 assign `json_object_get_number(s,"tilesize")` / `"color"` directly, hud.c:7823 casts `json_object_get_number(g,"players")` to int, hud.c:6234 reads a generic number — an absent/mistyped field silently becomes 0 rather than an error path.
- In-game/runtime effect: silently wrong tile size/colour/player count (0-sized or invisible elements, wrong lobby state) instead of a detectable load failure; debugging is hard because parse "succeeded".
- Suggested fix: in game code wrap with a checked getter, e.g. `int json_get_number_checked(obj,name,double*out)` using `json_object_has_value_of_type(...,JSONNumber)` first; document failure returns for the value-level getters in the header. Do not change sentinel values (would break other callers).

### [F2] Ownership transfer on failure and borrowed-pointer lifetime are unspecified — Severity: Medium; Category: memory safety (double-free/UAF/leak by contract ambiguity)
- Location: lines 174-176, 183-185, 218-221, 231-233 (transfer); 140-164, 204-212, 254-260 (borrowed returns); 192-199, 214-229 (freeing mutators); 120, 250-251.
- Evidence: `json_object_set_value does not copy passed value so it shouldn't be freed afterwards` (and dotset/append/replace equivalents). Nothing states who owns `value` when the call returns `JSONFailure` (NULL object/name, OOM, bad dot path), whether `set_string`/`append_string` copy (only `json_value_init_string` at 245 says `copies passed string`), or that pointers from `get_value/get_string/get_object/get_array/get_name/get_parent/get_wrapping_value` are borrowed and invalidated by `set_*` replacement, `remove`, `clear`, `array_remove/replace`, or freeing the root.
- Why wrong: the two plausible caller behaviours on failure (free it / don't free it) are respectively a double-free if the library took ownership before failing, and a leak if it did not. Borrowed strings/children held across a mutation are UAF with no warning in the header.
- Trigger/specific case: OOM or invalid argument during `json_object_set_value`. Cross-file proof the ambiguity is real: discord_ipc.c:653-657 probes `json_object_get_value(cmd,"args") != args_val` before freeing on failure, and 694-696 does an `attached` identity check before `json_value_free(activity)` — correct-looking, but invented per-call-site because the header does not define it; any call site that guesses differently leaks or double-frees.
- In-game/runtime effect: crash/heap corruption on allocation-failure or bad-input paths (exactly the paths rarely tested), or slow leak in repeated Discord/server-list updates.
- Suggested fix: state in header (after verifying against parson.c, its audit) one rule, e.g. "on JSONFailure the caller retains ownership; on success the container owns it; all get_* returns are borrowed until the parent is mutated/freed; set/append/replace_string copy their input". Then simplify discord_ipc.c probing to match. Add `json_free_serialized_string(NULL)` safety note (line 120) either way.

### [F3] `PARSON_NUM_BUF_SIZE` is required by the contract but not defined in the header; global config is thread-unsafe and the float format is a format-string hazard — Severity: Medium; Category: contract/portability/security of API surface
- Location: lines 71-75, 77-92.
- Evidence: custom serializer `should return number of bytes that would've been written (but not more than PARSON_NUM_BUF_SIZE)` and float format `Make sure it can't serialize to a string longer than PARSON_NUM_BUF_SIZE` — but no such macro is defined anywhere in lines 1-275 (cross-file grep finds it only in parson.c:71-72, value 64). Only `json_set_escape_slashes` admits `not thread safe` (82); allocator (77-79, "call only once, before any other function"), float format and number function carry no thread-safety/reentrancy statement despite plainly being the same kind of global. The float-format comment also never says the format must be a trusted literal containing exactly one double conversion.
- Why wrong: a user literally cannot obey the documented limit from the public header; guessing too large risks overflowing the implementation's stack buffer, too small truncates numbers. A format such as `"%s"`/`"%n"` or one with no conversion is UB/crash/write primitive if ever fed non-literal data. Changing allocator after allocations exist pairs alloc/free from different allocators.
- Trigger/specific case: implementing a custom number serializer, or calling any `json_set_*` from a worker thread while hud/updater code parses/serializes on another. Mitigating fact: cross-file grep shows no game caller of any `json_set_*` (only the parson.c definitions), so today this is latent, not live.
- In-game/runtime effect: none currently; future use for e.g. locale-independent float output could corrupt memory or make serialization nondeterministic across threads.
- Suggested fix: `#define PARSON_NUM_BUF_SIZE 64` in the header (kept in sync with parson.c, which already `#ifndef`-guards it), document all four setters as "call once at startup, single-threaded, before other parson calls; format must be a string literal with one `%g`-family conversion", or forbid game code from using them via a project wrapper.

### [F4] Const-correctness escape: mutable children returned from const parents — Severity: Low; Category: API contract / aliasing
- Location: lines 140, 143-144, 152, 155-156, 163-164, 204, 207-208, 212, 254-255, 260, 264-265.
- Evidence: `JSON_Object * json_object_get_object(const JSON_Object *object, ...);` `JSON_Value * json_object_get_value_at(const JSON_Object *object, size_t index);` `JSON_Object * json_object(const JSON_Value *value);`
- Why wrong: any holder of a `const JSON_Value*` (e.g. a parsed config treated as read-only) can obtain mutable `JSON_Object*`/`JSON_Array*`/`JSON_Value*` and mutate or `json_value_free` a child, invalidating the parent's other borrowed pointers (F2) with no cast and no compiler warning.
- Trigger/specific case: helper taking `const JSON_Value*` "just to read" passes a child to a setter/remover.
- In-game/runtime effect: surprising mutation of shared parsed data; UAF if a child is freed while siblings/parent remain in use.
- Suggested fix: cannot fix upstream signatures without breaking callers; document "returned pointers are mutable aliases — treat as const unless you own the root", and in game code prefer `const`-returning wrappers. Upstream-style fix would add const variants.

### [F5] Numbers are double-only and NaN/Inf handling is unspecified — Severity: Low; Category: numeric correctness
- Location: lines 145, 157, 179, 188, 209, 224, 236, 247, 258, 268 (all `double`); no integer API anywhere.
- Evidence: `JSON_Value * json_value_init_number(double number);` with no restriction stated; same for set/append/replace_number.
- Why wrong: integers above 2^53 (ids, timestamps, seeds, packed colours/counts) lose precision silently; JSON itself has no NaN/Infinity, yet the header does not say whether creating/serializing such a value fails, emits invalid JSON (`nan`/`inf`, rejected by strict peers), or emits `null`/0. `-0.0` and very large exponents are likewise unaddressed.
- Trigger/specific case: cross-file discord_ipc.c:668 stores `(double)ipc_get_pid()` (safe for pids, but shows the pattern); any future 64-bit id/seed through this API, or a physics value that became NaN being serialized into a save/server payload.
- In-game/runtime effect: subtly wrong ids/counts, or a payload the receiving server/Discord rejects, with `JSONSuccess` reported locally.
- Suggested fix: document/test NaN/Inf serialization (see S6 test), reject non-finite at game call sites (`isfinite` check before set_number), transport 64-bit integers as strings.

### [F6] Serialization size/buffer contract omits the NUL terminator and failure behaviour — Severity: Low; Category: buffer-size ambiguity
- Location: lines 109-118.
- Evidence: `size_t json_serialization_size(const JSON_Value *value); /* returns 0 on fail */` and `json_serialize_to_buffer(value, buf, buf_size_in_bytes)` — neither says whether the size includes the terminating NUL, whether too-small buffers are left untouched/truncated/NUL-terminated, or whether `buf==NULL` is legal.
- Why wrong: the natural caller pattern `n=size(v); buf=malloc(n); serialize_to_buffer(v,buf,n)` is off-by-one if size excludes NUL, and a caller that ignores the `JSON_Status` may read an unterminated buffer. (Implementation likely includes NUL — parson.c's own to-string path uses this size — but the header, the contract callers read, does not say so; not verified here.)
- Trigger/specific case: hand-rolled serialization into a fixed network/save buffer instead of `json_serialize_to_string`.
- In-game/runtime effect: truncated/invalid payload or 1-byte heap over-read at string use; currently mitigated — the game serializations found are discord_ipc.c:678/686 and rpc.c:147/152, both `json_serialize_to_string` + `json_free_serialized_string`, the safe pairing.
- Suggested fix: one comment line: "size includes terminating NUL; on failure buffer contents are unspecified and must not be used; always check status". Prefer to-string in game code.

### [F7] Allocating constructors and to-string serializers document no NULL-on-failure return — Severity: Low; Category: API contract / null deref
- Location: lines 112, 118 (`json_serialize_to_string[_pretty]`); 243-250 (`json_value_init_*`, `json_value_deep_copy`).
- Evidence: parse functions explicitly say `returns NULL in case of error` (94-106) and serialization-size says `returns 0 on fail` (109, 115), but the allocating `init_*`/`deep_copy`/`serialize_to_string*` declarations carry no failure comment at all (only `copies passed string` at 245-246).
- Why wrong: these must allocate (object/array/string copies, serialized buffer), so OOM — and for `init_string(NULL)`/`deep_copy(NULL)`, invalid input (see S3) — needs a defined result; a caller reading only the header cannot know to NULL-check, unlike for parse. This is distinct from S3 (NULL arguments) and F6 (buffer sizing).
- Trigger/specific case: allocation failure while building a payload; cross-file callers do use these (`json_value_init_object` discord_ipc.c:646/653, rpc.c:69/83/104; `json_serialize_to_string` discord_ipc.c:678, rpc.c:147), so the check-or-not decision is live at every such site.
- In-game/runtime effect: NULL deref on the OOM path if a site assumes success, or needless defensive checks if it does not.
- Suggested fix: add `/* returns NULL on failure/OOM; free with json_value_free / json_free_serialized_string */` to lines 112, 118, 243-250 (after confirming against parson.c), and NULL-check every init/serialize result in game code.

## Suspected issues / needs runtime test
### [S1] No depth/size limit API for parsing untrusted input — Severity: High if recursive (suspected); Category: stack exhaustion / DoS
- Location: lines 94-106 (whole parse API); no limit parameter or setter in 76-92.
- Evidence: parse entry points take only filename/string. Cross-file callers feed network data: hud.c:7427 server list, hud.c:7809 tower-defense co-op, updater.c:359/430/518 response body, mapsearch.c:72, ping.c:252.
- Why suspected: recursive-descent parsers typically recurse per nesting level; this header offers no `max_depth`/input-size guard, so protection, if any, is entirely inside parson.c (not read in this audit) or absent.
- How to test: feed `json_parse_string` strings of 10k/100k/1M nested `[` (and nested objects) under ASan/stack limits; also a multi-MB flat array for memory/time. If it crashes, enforce a pre-scan depth/length cap in game wrappers before parsing server data.

### [S2] No length-bounded parse: network buffers must be NUL-terminated, embedded NULs truncate — Severity: Medium (suspected); Category: OOB read / truncation
- Location: lines 101-106; contrast `*_with_len` string constructors at 178, 187, 223, 235, 246, which prove length-aware strings exist elsewhere but not for parsing or for object names (140-199 all `const char *name`, no name-length variant; `json_object_get_name` 162 has no `_len` twin).
- Evidence: `JSON_Value * json_parse_string(const char *string);` Cross-file: hud.c:7427/7809 pass `response_data`, updater.c passes `(const char*)response.body` — termination guarantee is in those callers/HTTP layer, not visible from this header or the grep snippets.
- Why suspected: a non-terminated body is an OOB read inside the parser; an embedded NUL silently parses a prefix. Keys containing embedded NUL (constructible via `\u0000` in parsed JSON, if accepted) would be unreachable/truncated through name-based getters.
- How to test: audit each response buffer's allocation for a guaranteed terminator (callers' audits); runtime-test parse of `"{\"a\":\"x\\u0000y\"}"` plus `get_string_len` vs `strlen(get_string)`, and a key with `\u0000`. Long-term: add/wrap a length-bounded parse (copy to terminated buffer with size cap).

### [S3] NULL-argument behaviour undocumented for almost every function — Severity: Medium (suspected); Category: null deref
- Location: throughout 79-269. Only parse (NULL return on error) and number/boolean getters imply any NULL tolerance.
- Evidence: nothing states whether `json_value_free(NULL)`, `json_free_serialized_string(NULL)`, `json_object_set_string(obj,name,NULL)` (vs `set_null`), `json_value_init_string(NULL)`, `json_deep_copy(NULL)`, `json_validate(NULL,NULL)`, `json_value_equals(NULL,NULL)`, setters/removers on NULL container/name, or `json_set_allocation_functions(NULL,NULL)` are safe, fail cleanly, or crash. Game code already defensively ternary-guards some (hud.c:6315 `data ? json_parse_string(...) : NULL`, 6316 `js ? json_value_get_object(js) : NULL`), suggesting callers do not trust NULL tolerance.
- How to test: table-driven unit test calling every entry point with NULL in each pointer slot under ASan; then write the resulting matrix into the header comments. Until then keep caller-side guards.

### [S4] Dot-path edge semantics unspecified — Severity: Low (suspected); Category: logic / silent failure
- Location: lines 148-158, 171-172, 183-190, 195-196.
- Evidence: only caveat given is keys containing dots are inaccessible (150-151) and dotremove removes "only on exact match" (195, exact match of what is not defined). Empty path, leading/trailing/doubled dots (`""`, `".a"`, `"a."`, `"a..b"`), and dotset through an existing non-object intermediate (e.g. `a` is a number, dotset `a.b`) — overwrite, fail, or leak the old value — are all unspecified.
- How to test: small harness over those paths checking status, resulting serialized tree, and leaks (ASan/LSan), especially dotset-over-scalar. Avoid dot APIs for untrusted key names meanwhile.

### [S5] Boolean/type enum are plain `int` with gaps; normalization and invalid values unspecified — Severity: Low (suspected); Category: type safety
- Location: lines 51-66, 146, 158, 169, 172, 180, 189, 210, 225, 237, 248, 259, 269.
- Evidence: `typedef int JSON_Value_Type;` / `typedef int JSON_Status;` (not the enum types), value 0 is unused, `JSONError=-1`. Nothing says `json_value_init_boolean(2)`/`set_boolean(-1)` normalize to 1/0 (so a stored boolean could later read back as the `-1` error sentinel, F1), what `has_value_of_type` does with type 0/99, or that `json_value_get_type(NULL)==JSONError`.
- How to test: init/set boolean with 2, -1, INT_MIN and read back + serialize; `get_type(NULL)`; `has_value_of_type` with 0/99. In game code pass only 0/1 and compare types against named constants.

### [S6] Parse/validate/equality edge semantics unspecified — Severity: Low (suspected); Category: malformed-input handling
- Location: lines 94-106 ("parses first JSON value"), 122-135.
- Evidence: trailing garbage after first value, empty/whitespace-only input, BOM, duplicate keys (first or last wins), invalid UTF-8, lone `\u` surrogates, number overflow (`1e999`), and comment placement in the `_with_comments` variants are unaddressed. `json_validate` is documented as very permissive (extra fields OK, empty schema matches anything, null matches everything, only first array element checked, 125-134) — fine as documented, dangerous if anyone treats it as schema/security validation of server data. `json_value_equals` says nothing about NaN, `-0.0` vs `0.0`, object key order, or duplicates.
- How to test: corpus of the above inputs, record accept/reject + serialized round-trip; decide per-caller whether trailing data/duplicate keys must be rejected by a wrapper. Do not use `json_validate` alone to trust updater/server payloads.

## Gameplay / physics / feel risks
N/A directly: no dt, physics, collision, input or rendering code in this header. Indirect risks only: F1 (zeroed numeric config/server fields), F5 (non-finite/precision loss in serialized state), S1/S2 (malformed server-list/co-op/updater payloads hanging or crashing the client), and parse/serialize cost if ever called per-frame (see Suggestions). `json_array_remove` reordering (214-215, documented) would matter if used for ordered entity/waypoint lists — swap-remove changes iteration order; not observed in grep snippets.

## Suggestions (not bugs)
1. Checked-accessor wrapper header for game code (number/bool/string with status out-param, using `has_value_of_type`): kills F1 class at call sites. Benefit high, effort low, risk low.
2. Document the F2/F6/S3 contracts in-header after verifying against parson.c; add `PARSON_NUM_BUF_SIZE` definition (F3). Benefit high for future callers, effort trivial, risk: comment/impl drift if parson is upgraded — note version macros 38-42 and parson.c's existing version-mismatch `#error` (parson.c:41 per grep) help here.
3. Prefer `json_serialize_to_string`+`json_free_serialized_string` (already the discord_ipc.c pattern) and forbid manual size/buffer serialization in game code. Effort low.
4. Add `[[nodiscard]]`/`__attribute__((warn_unused_result))` equivalents via a wrapper or local patch for parse/init/serialize/set functions whose ignored failure means NULL deref or lost ownership. Risk: warning noise at existing call sites until fixed.
5. Parse hardening wrapper: input length cap, nesting pre-scan, guaranteed NUL termination, reject trailing non-whitespace for network payloads (S1/S2/S6). Effort moderate; test against real server payloads to avoid rejecting valid data.
6. Error diagnostics: parse failure currently returns bare NULL (no position/reason), making bad server data undebuggable in the field; log a truncated payload prefix at call sites. Effort low.
7. Performance: header is opaque-type/no-inline, so no hot-path cost itself; but `json_serialization_size` + `json_serialize_to_buffer` traverses twice, and dotget/dotset presumably allocate/split per call — keep all parson use out of per-frame/per-entity loops, cache extracted values. Verify with profiler before optimizing.
8. Vendored-version hygiene: 1.5.1 (2023) is old; check upstream releases/fixes before next update and diff parson.c/h as a pair (version check exists). Do not upgrade mid-audit without re-running S1/S3/S6 tests. Also note no export-visibility macro (`PARSON_API`): fine for static linking, would need work for a DLL/shared build.
9. `json_set_escape_slashes` default-escaped slashes (81-83) produce valid but non-canonical JSON; leave default alone unless a peer is picky — changing it is global (F3).

## Cross-file checks
One batched grep over `/mnt/data/game_src_audit/src` (excluding parson.h itself); no other file read in full. Snippets consulted:
- Includers of parson.h: discord_ipc.c:43, hud.c:74, mapsearch.c:29, parson.c:32, ping.c:31, rpc.c:28, updater.c:26 — establishes integration surface.
- `json_set_*`: only definitions in parson.c:2443-2464, no game caller — F3 is latent.
- Parse call sites: discord_ipc.c:636, hud.c:6315/6336/6422/7427/7809, mapsearch.c:72, ping.c:252, updater.c:359/430/518; definitions parson.c:1341-1373 — S1/S2 untrusted-input relevance, NULL-guard style for S3.
- Number getters: hud.c:6234, 6444, 6447, 7823; discord_ipc.c:668 pid-as-double — F1/F5 triggers.
- Ownership: discord_ipc.c:648-697 (failure probing, attached check, paired frees), hud.c/mapsearch.c `json_value_free` sites — F2 evidence.
- Serialization: discord_ipc.c:678/686 and rpc.c:147/152 to-string/free pairings; parson.c:1779-1839 size/buffer/to-string definitions (grep lines only) — F6 mitigation, implementation not verified.
- `PARSON_*` macros: parson.c:34-41 version check, 67-76 float format/`PARSON_NUM_BUF_SIZE 64`/indent — F3 (macro absent from header).
- Counts from grep: ~566 `json_*(` call/definition lines total across 8 files including parson.c; 17 parse, 40 serialize-related, 115 ownership-related lines (definitions included, so treat as scale, not call-site census).

## Coverage statement
Read every line of src/parson.h: lines 1-275 of 275 (single numbered dump), plus the one batched cross-file grep described above. Not verified: parson.c implementation behaviour (NULL tolerance, ownership on failure, recursion depth, serializer buffer handling, duplicate-key/trailing-data rules) — all such items are labelled Suspected with tests rather than asserted; caller-side buffer termination and full call-site correctness in hud/updater/discord_ipc/etc. (only grep snippets seen); upstream Parson changelog/CVEs for 1.5.1; runtime behaviour of any kind (no code executed). Confirmed findings are limited to what the header text itself proves.

## Verification pass 1
- Source lines re-read: 275; findings checked: 12 (F1-F6, S1-S6); corrections: 4 — (1) F1 sub-claim that `*_get_string_len`/count return 0 on NULL/missing was unproven from the header, reworded to undocumented failure value (0-collision conditional) and extended to out-of-range index pointer getters (162-163, 204-208); (2) F2 discord_ipc.c line ranges corrected to 653-657 and 694-696; (3) F6 claim that discord_ipc.c was the only game serialization was wrong — rpc.c:147/152 also uses to-string/free pairing, fixed in F6 and Cross-file checks; (4) coverage-table finding IDs updated for F7 (107-120, 239-251). Coverage table otherwise tiles 1-275 contiguously with ranges matching source; F2-F5, S1-S6 verified as stated (S1-S6 remain genuinely runtime/parson.c-dependent, none promoted).
- False positives removed/downgraded: none as whole findings (one F1 sub-claim corrected above); no severity changes — F1/F2/F3 Medium, F4-F6 Low judged sane for a header-only contract audit.
- Missed findings added: F7 (allocating constructors/serialize-to-string document no NULL-on-failure return, lines 112, 118, 243-250).
- Coverage fixes: none to ranges (already contiguous 1-275); only F7 IDs added as in (4).
- Remaining unverified: parson.c implementation behaviour (ownership on failure, NULL tolerance, recursion depth, NUL-in-size, NaN/Inf output), caller buffer termination/full call-site correctness beyond grep snippets, upstream changelog; no code executed.
