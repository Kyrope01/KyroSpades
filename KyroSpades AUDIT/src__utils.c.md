# Audit: src/utils.c
- Lines/bytes: 126 lines, 2862 bytes. Role: small KyroSpades utility unit with an in-place base64 decoder, `uint32_t` hash-table key compare/hash callbacks, and two hash-table iteration helpers (plain and remove-while-iterating) built on `hashtable.h` internals.
- Overall risk verdict: Low current risk, one latent Medium. `base64_decode` has no caller anywhere under `src/` (only its `utils.h:29` declaration) but contains signed-overflow UB on ordinary inputs longer than ~5 chars. The live risk is in `ht_iterate_remove`'s shrink path (S1, suspected) since chunk/font/map/ping code calls it; `int_cmp`/`int_hash` are correct for their current `uint32_t` keys.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-19 | License header | GPL notice | OK |
| 20-24 | Includes | `<assert.h>`, `utils.h` (pulls stdint/stdbool/hashtable) | OK |
| 25-38 | `base64_map` | Char to 6-bit value; unknown char returns 0 | F2 |
| 39-60 | `base64_decode` | In-place decode, returns output length | F1, F2, F3 |
| 61-66 | `int_cmp` | Returns `uint32_t` inequality (0 equal / 1 differ), ignores `key_size` | F3, S3 |
| 67-76 | `int_hash` | Wang-style integer mix of a `uint32_t`, ignores `key_size` | F3, S3 |
| 77-111 | `ht_iterate_remove` | Unlinks/destroys nodes whose callback returns true, then maybe shrinks | F3, F4, S1, S2 |
| 112-126 | `ht_iterate` | Calls callback per node; true return means callback stopped it early | F3, S2, Suggestion 1 |

## Confirmed bugs
### [F1] `base64_decode` signed-overflow UB on inputs over ~5 chars — Severity: Medium; Category: UB/memory; Location: lines 43, 48-54
Evidence: `int buffer = 0;` … `buffer <<= 6; buffer |= base64_map(data[data_index++]);` and the byte is never masked out after `data[out_index++] = (buffer >> (buffer_len - 8));`.
Why wrong: `buffer_len` cycles 0,6,4,2 (max 12 before emitting), so the guard `buffer_len + 6 < sizeof(int) * 8` at line 48 never blocks; but the actual bits in `buffer` are never cleared, so stale emitted bits keep shifting left until the shift overflows signed `int` (UB), after which line 54 also right-shifts a negative value and converts an out-of-`char`-range value (both implementation-defined). Verified by exact simulation: `TWFuTWFu` overflows at the 6th char (`324557715 << 6`), `////////` at the 6th char; output bytes still come out right on wraparound two's-complement builds, which is why this hides.
Trigger: any valid base64 string of 6+ non-`A` chars, i.e. essentially all real payloads — but currently unreachable, as no caller exists in `src/`.
Effect: UBSan trap / optimizer-dependent miscompilation if a caller is (re)added, e.g. for server-supplied data.
Suggested fix: `uint32_t buffer`, and after emitting mask off consumed bits: `buffer &= buffer_len ? ((1u << buffer_len) - 1u) : 0u;` (or track only the low `buffer_len` bits by construction).

### [F2] Invalid, whitespace, and misplaced-padding input silently corrupts or truncates — Severity: Low; Category: input validation; Location: lines 36, 47-57
Evidence: `base64_map` falls through to `return 0;` (same value as `'A'`); line 48 refuses to consume `'='`, so `data_index` sticks on the first `'='` for all remaining iterations.
Why wrong: there is no error channel and no validation. Simulation: `TWFu\nTWFu` decodes to `Man\x01 5\x85`-style garbage instead of `ManMan` (newline counts as a data char and shifts everything); `TW=u` returns 1 byte and ignores the rest; `xx==xxxx` returns 1 byte; a lone `x` (length % 4 == 1, invalid) returns 0 silently; URL-safe `-`/`_` also map to 0.
Trigger: MIME-wrapped (newline) base64, truncated/corrupt network or file data, embedded padding.
Effect: silent data corruption rather than a detectable failure; currently latent (no caller).
Suggested fix: validate each char, return -1 on invalid input / bad padding / `len % 4 == 1`; explicitly decide whether to skip whitespace. Canonical `xx==`/`xxx=` and unpadded inputs currently decode correctly and in-place safely (`out_index` never passes `data_index`, no OOB read when `len` is accurate).

### [F3] Assert-only validation; empty input aborts in debug, null derefs in release — Severity: Low; Category: robustness; Location: lines 41, 62, 68, 78, 113
Evidence: `assert(data && len > 0);` and equivalent asserts in every other function; no runtime checks.
Why wrong: `len == 0` is a legitimate empty decode yet aborts debug builds while release builds return 0 — behaviour differs by build type. In release (`NDEBUG`) `base64_decode(NULL, n>0)`, `int_cmp(NULL, …)`, `int_hash(NULL, …)` dereference null; `ht_iterate*` dereference `ht->nodes` if `capacity > 0` but `nodes == NULL` (a zero-initialised table with `capacity == 0` is safe). Negative `len` silently returns 0 in release.
Effect: crash/DoS only if a caller passes bad args; no such caller was found.
Suggested fix: `if (!data || len < 0) return -1; if (len == 0) return 0;` and cheap null guards (or documented preconditions in `utils.h`, which currently documents nothing).

### [F4] `ht_iterate_remove` ignores shrink/resize failure — Severity: Low; Category: ignored error; Location: lines 108-109
Evidence: `if(removed && _ht_should_shrink(ht)) _ht_adjust_capacity(ht);` — return value discarded.
Why wrong: `_ht_adjust_capacity` returns `int` and the sibling path in `hashtable.c` (`ht_erase`, lines 234-237) checks it against `HT_ERROR`; here an allocation failure during shrink is silently swallowed, leaving the table in whatever state `_ht_resize` left it (body not read, see Coverage).
Effect: unknown-but-unreported table state after OOM; subsequent lookups/inserts may misbehave with no diagnostic.
Suggested fix: check the result and propagate (change return type to `bool`/`int`) or at minimum log; audit `_ht_resize` failure atomicity in its own file.

## Suspected issues / needs runtime test
### [S1] Removing all/few entries shrinks table to capacity 0/2/4/6 — Severity: High (suspected); Category: state corruption; Location: lines 99, 108-109
Evidence: `ht->size--;` then shrink when `_ht_should_shrink` (`hashtable.c:336-338`: `size <= capacity / 4`), and `_ht_adjust_capacity` (`hashtable.c:382-384`) is `_ht_resize(table, table->size * HT_GROWTH_FACTOR)` with no visible floor — so emptying a table requests `_ht_resize(ht, 0)`, size 1 requests capacity 2, below `HT_MINIMUM_CAPACITY` 8 (`hashtable.h:10`).
Why suspected: whether `_ht_resize(0)` frees `nodes`, sets capacity 0 (later hash modulo-by-zero / stuck grow loop: insert's grow check is `size == capacity`, and adjusting again still yields 0), or internally clamps, could not be verified — its body was outside the consulted snippets.
Trigger: `font_reset` (`font.c:366`) removing all fonts, or ping/chunk/map removals emptying their tables, then reusing the table.
Test: unit-test insert N, `ht_iterate_remove` all, then insert/lookup/erase under ASan/UBSan and print `capacity`/`nodes`; also read `_ht_resize`.
Suggested fix: floor the target, e.g. `max(HT_MINIMUM_CAPACITY, size * 2)`, in `_ht_adjust_capacity`, or skip shrink when `size == 0` here.

### [S2] Callback mutation of the same table during iteration is unguarded and undocumented — Severity: Medium (suspected); Category: UAF/reentrancy; Location: lines 86-104, 118-122
Evidence: `ht_iterate` does `node = node->next;` after the callback (line 121); `ht_iterate_remove` keeps raw `node`/`prev` and re-reads `ht->nodes[chain]` per chain.
Why wrong if triggered: a callback that inserts/erases/clears/destroys the same table can free the current node (UAF at line 121), free/reallocate `ht->nodes`, or relink chains (skipped/revisited nodes, possible loop, `prev` pointing at a freed node, double-destroy). Nothing in `utils.h:33-34` forbids it, and the two callbacks have opposite polarity (see Suggestion 1), inviting exactly such misuse. Callback bodies at the call sites were not read, so no current trigger is claimed: `chunk.c:1644`, `font.c:366`, `map.c:259/297/499/514/607/622`, `ping.c:242`. Note `font.c:367` comment says the remove-callback frees entries — if it freed the node's key/value allocation itself, line 97 `_ht_destroy_node` would double-free; more likely it frees resources inside the value, but this needs checking.
Test: inspect each callback for same-table mutation; ASan test with an inserting callback.
Suggested fix: document "callback must not mutate `ht`" in `utils.h`; optionally snapshot `next` before the callback (fixes current-node removal only, not resize).

### [S3] `int_cmp`/`int_hash` ignore `key_size` and assume aligned `uint32_t` keys — Severity: Low (suspected); Category: contract/type-punning; Location: lines 61-74
Evidence: both cast `void*` to `uint32_t*` and never use `key_size`.
Why suspected: all current registrations use `sizeof(uint32_t)` keys (`map.c:441-443, 743-745, 747-750, 754-757`), so no live trigger; but a future wider key would compare/hash only 4 bytes (false equality, lost entries), a narrower key would read out of bounds, and an unaligned/packed key pointer is UB via the cast. The hash mix itself (lines 70-74) is a sound unsigned mixer; `0` hashes to `0`, harmless.
Test: grep future `ht_setup` key sizes paired with these callbacks.
Suggested fix: `assert(key_size == sizeof(uint32_t));` plus `memcpy` load into a local `uint32_t` to kill alignment/aliasing UB at no cost.

## Gameplay / physics / feel risks
No direct physics code. Indirect: S1/S2 sit under falling-block collision/meshing (`map.c:607` uses `ht_iterate`'s early-stop as the collision result, `map.c:514` meshes from it), damaged-voxel expiry (`map.c:259/297`), the chunk update queue (`chunk.c:1644`), font reset (`font.c:366`), and ping retry (`ping.c:242`) — a shrink-to-zero or mutation bug there presents as crashes, stuck falling blocks, or missing chunk/font updates rather than subtle feel issues. `base64_decode` is dead code, so F1/F2 have no current gameplay effect.

## Suggestions (not bugs)
1. Document/rename `ht_iterate` polarity: callback `true` = continue, function returns `true` only when stopped early (line 120), while `ht_iterate_remove`'s callback `true` = delete. `map.c:607` relies on the current semantics, so document in `utils.h` rather than flip. Low effort, removes a real trap.
2. Modernise `base64_decode` API before reviving it: `ptrdiff_t`/`size_t` length (current `int` truncates >2GiB inputs at the call boundary), error return, and document that output is not NUL-terminated and the tail beyond the returned length holds stale input. Add test vectors (`TQ==`, `TWE=`, `TWFu`, long, invalid).
3. Skip the shrink call when capacity is already at/below `HT_MINIMUM_CAPACITY` (lines 108-109) to avoid shrink/grow thrash on small tables; complements the S1 floor.
4. `ht_iterate*` scan all `capacity` buckets even when `size` is tiny; if capacity grows large and shrinks rarely, the per-frame falling-block collision scan (`map.c:607`) pays for empty buckets. Only optimise if profiling shows it; risk is touching shared table invariants.

## Cross-file checks
- `utils.h:29-34` — declarations; no documented contracts. `base64_decode`: no caller found in `src/` search.
- `map.c:439-443, 741-760` — `int_cmp`/`int_hash` registered only with `sizeof(uint32_t)` keys (S3).
- `chunk.c:1644`, `font.c:365-369`, `map.c:256-260, 294-299, 498-502, 514, 607-622`, `ping.c:242` — `ht_iterate*` call sites and return-value use (S1, S2, Suggestion 1); callback bodies not read.
- `hashtable.h:10-15, 35-55, 100-109` — `HTNode`/`HashTable` layout, minimum capacity, helper declarations.
- `hashtable.c:225-240` (erase checks `_ht_adjust_capacity` result, F4), `330-339` (grow/shrink predicates, S1), `374-384` (`_ht_destroy_node` frees key/value/node; `_ht_adjust_capacity` = resize to `size*2`, S1).
- Arithmetic simulation of `base64_decode` (exact reimplementation) for F1/F2 examples above.

## Coverage statement
Read all of `src/utils.c` lines 1-126 with line numbers; every block in the table was checked. Not verified: bodies of `_ht_resize`, `_ht_equal`, `_ht_hash` (so S1's resize-to-0 outcome and compare-polarity contract are inferred from declarations/call sites only), the iteration callbacks' bodies (S2), build flags (`NDEBUG`/UBSan), and any callers outside `src/`.
