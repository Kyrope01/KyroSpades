# Audit: src/hashtable.c
- Lines/bytes: 444 lines, 10053 bytes. Role: generic byte-key/byte-value separate-chaining hash table (setup/copy/move/swap/destroy/insert/contains/lookup/erase/clear/reserve plus private hash/resize/rehash helpers); keys and values are memcpy'd into per-node heap allocations, with replaceable hash/compare function pointers. Observed callers use it for chunk work queue, font cache, map/damaged-voxel/pathfinding tables, and ping table.
- Findings: 13 confirmed (F1-F13), 3 suspected (S1, S3, S4; S2 removed in verification pass 1).
- Overall risk verdict: **Moderate-High latent risk, low apparent exploitability in observed callers.** The happy path is mostly sound (node allocation failure cleanup, resize failure restore, rehash relinking), but error/lifecycle paths are treacherous: an OOM in push-front silently destroys a whole bucket chain, lookup/erase crash on moved-from/zero-initialised tables, destroy leaves a dangling table that passes the initialised check, and several functions ignore allocation failure or report failure after succeeding. ht_copy/ht_move/ht_swap/ht_reserve/ht_is_empty have no call sites outside this file, so F6/F7 and parts of F2/F12 are latent API risk only. No gameplay/physics code, but it sits under chunk/font/map hot paths, so clustering/rehash behaviour matters.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-11 | Includes | assert/stdlib/string, unused stdio, hashtable.h | OK; Sugg.6 |
| 12-37 | ht_setup | NULL check, clamp capacity to minimum, allocate buckets, set sizes/default hash+compare, size=0 | F7, F8, F9 |
| 38-71 | ht_copy | Allocate same capacity, copy metadata, push_front every source node; on failure destroys partial copy and zeroes nodes/capacity/size | F1, F7, F11 |
| 72-84 | ht_move | Struct-assign source to dest, NULL source nodes only | F2, F3, F7, F11 |
| 85-103 | ht_swap | Field-by-field swap of all 8 struct fields (verified vs header) | F11 |
| 104-125 | ht_destroy | Free every node, free bucket array; does not reset table | F3, F11 |
| 126-156 | ht_insert | Grow check, update in place on duplicate, else push_front and size++ | F1, F5, F9, F11 |
| 157-176 | ht_contains | Hash, walk chain, FOUND/NOT_FOUND/ERROR | F11, F12 |
| 177-193 | ht_lookup | NULL table/key check only, hash, walk chain, return interior value pointer | F2 |
| 194-210 | ht_const_lookup | Const-table twin of ht_lookup | F2 |
| 211-245 | ht_erase | Unlink+free node, size--, shrink check, resize | F2, F10, F13 |
| 246-260 | ht_clear | Destroy then allocate minimum capacity, size=0, unconditional SUCCESS | F4 |
| 261-265 | ht_is_empty | ERROR for NULL, else size==0 | F3, F12 |
| 266-269 | ht_is_initialized | table != NULL && nodes != NULL | F3 (dangling passes) |
| 270-284 | ht_reserve | If minimum > threshold, resize(minimum/HT_LOAD_FACTOR) | F6, F11 |
| 285-292 | _ht_int_swap | size_t swap | OK |
| 293-298 | _ht_pointer_swap | void* swap | OK |
| 299-302 | _ht_default_compare | memcmp over key_size | OK for observed keys (font struct key is packed, font.c:76) |
| 303-317 | _ht_default_hash | djb2-xor over key_size bytes via signed char | S3 |
| 318-325 | _ht_hash | hash % capacity, or hash & (capacity-1) under HT_USING_POWER_OF_TWO | F2, S1 |
| 326-329 | _ht_equal | compare(...) == 0 | OK given valid table |
| 330-334 | _ht_should_grow | assert size<=capacity; grow iff size == capacity | F5, F6 |
| 335-339 | _ht_should_shrink | assert size<=capacity; shrink iff size <= capacity/4 | F5 |
| 340-367 | _ht_create_node | 3 mallocs (node/key/value) with correct unwind, memcpy key/value | F9; Sugg.1 |
| 368-372 | _ht_push_front | Assign create result directly over bucket head | **F1** |
| 373-380 | _ht_destroy_node | free key/value/node | OK (internal, non-NULL) |
| 381-384 | _ht_adjust_capacity | resize(size * HT_GROWTH_FACTOR=2) | F8 |
| 385-396 | _ht_allocate | malloc+memset bucket array, set capacity, threshold = capacity*5 | F8 |
| 397-425 | _ht_resize | Minimum-capacity clamp/no-op, allocate new array, restore old on failure, rehash, free old | Mostly OK; F6, F8 |
| 426-444 | _ht_rehash | Relink every node into new buckets (chain order reversed) | OK; Sugg.5 |

## Confirmed bugs
### [F1] _ht_push_front OOM destroys the existing bucket chain — Severity: High; Category: memory/data loss
- Location: 368-372 (callers 61, 149)
- Evidence: `table->nodes[index] = _ht_create_node(table, key, value, table->nodes[index]);`
- Why wrong: if any of the three mallocs in _ht_create_node fails it returns NULL, and that NULL is written over the bucket head. The previous chain becomes unreachable: leaked, and its entries silently vanish while table->size still counts them.
- Trigger: allocation failure on insert into a non-empty bucket, or mid-ht_copy (copy's cleanup ht_destroy then cannot free the orphaned chain).
- In-game/runtime effect: entries disappear under memory pressure (e.g. chunk/font/map lookups start missing), size-based grow/shrink/empty logic is thereafter wrong, plus a leak per occurrence.
- Suggested fix: `HTNode* n = _ht_create_node(table,key,value,table->nodes[index]); if(!n) return HT_ERROR; table->nodes[index]=n; return HT_SUCCESS;`

### [F2] ht_lookup/ht_const_lookup/ht_erase crash on uninitialised, moved-from, or failed-copy tables — Severity: High; Category: null deref / div-by-zero
- Location: 177-245; states produced at 62-65, 80-81, 255-259
- Evidence: lookup checks only `if (table == NULL) return NULL; if (key == NULL) return NULL;` then `index = _ht_hash(table, key); for (node = table->nodes[index]; ...)`; _ht_hash does `table->hash(key, table->key_size) % table->capacity` (323).
- Why wrong: no ht_is_initialized/capacity/hash check, unlike ht_insert/ht_contains. Zero-initialised table (HT_INITIALIZER): call through NULL hash pointer. Moved-from table: hash/capacity retained but nodes==NULL, so nodes[index] dereferences NULL. Failed ht_copy destination: capacity reset to 0, so modulo-by-zero. Table after failed ht_clear (F4): nodes==NULL, same crash.
- Trigger: lookup/erase on a table that was never set up, was moved from, failed copy, or failed clear — all states this API itself produces (copy/move currently have no callers, so the reachable producer today is unchecked ht_setup failure on a zero-initialised table).
- In-game/runtime effect: hard crash instead of NULL/HT_ERROR; inconsistent with sibling functions that do check.
- Suggested fix: in all three, `if (!ht_is_initialized(table) || table->capacity == 0 || table->hash == NULL) return NULL/HT_ERROR;` before hashing.

### [F3] ht_destroy/ht_move leave stale state; double-destroy is a double-free and use-after-destroy passes validation — Severity: Medium; Category: UAF/double-free, lifecycle
- Location: 104-125, 72-84, 261-269
- Evidence: ht_destroy ends `free(table->nodes); return HT_SUCCESS;` with no reset; ht_is_initialized is `table != NULL && table->nodes != NULL`; ht_move sets only `second->nodes = NULL;`
- Why wrong: after destroy, nodes is dangling non-NULL, so ht_is_initialized still returns true: a second ht_destroy double-frees every node and the array, ht_insert/ht_contains walk freed memory. After move, source size/capacity/threshold/key_size remain, so ht_is_empty(moved-from) reports its old occupancy and ht_is_initialized/ht_destroy/ht_clear disagree about its state.
- Trigger: double destroy (common on shared error/cleanup paths), any use after destroy, is_empty after move.
- In-game/runtime effect: heap corruption/crash, or wrong emptiness decisions.
- Suggested fix: ht_destroy: after freeing, `table->nodes=NULL; table->size=table->capacity=table->threshold=0;` ht_move: zero the whole source struct after copying. (ht_copy's failure path at 62-64 already half-does this, showing the intent.)

### [F4] ht_clear ignores allocation failure and reports success on a dead table — Severity: Medium; Category: ignored error
- Location: 246-260
- Evidence: `ht_destroy(table); _ht_allocate(table, HT_MINIMUM_CAPACITY); table->size = 0; return HT_SUCCESS;`
- Why wrong: _ht_allocate's HT_ERROR is discarded. On failure nodes==NULL (malloc assignment) while capacity keeps its old value; clear still returns HT_SUCCESS. Also ht_destroy's return is ignored (harmless today given the nodes check, but brittle).
- Trigger: OOM during clear — observed callers clear map snapshot/work-pending tables periodically (map.c:258, 792) and both ignore the return value, so propagating the error also needs a caller check.
- In-game/runtime effect: caller believes table is usable; next lookup/erase crashes (F2), insert/contains return ERROR, table silently unusable until re-setup.
- Suggested fix: propagate: `if (_ht_allocate(...) == HT_ERROR) return HT_ERROR;` Better, avoid reallocating at all (Sugg.4).

### [F5] ht_insert ignores grow failure, permanently breaking the size<=capacity invariant — Severity: Medium; Category: ignored error / invariant
- Location: 137-139, 330-339
- Evidence: `if (_ht_should_grow(table)) { _ht_adjust_capacity(table); }` (return discarded; contrast ht_erase 235 which checks) and grow predicate `return table->size == table->capacity;`
- Why wrong: continuing the insert after a failed grow is itself graceful, but if the key is new size then becomes capacity+1 (a duplicate update returns before size++ and the next insert retries the grow). Next insert: assert(size<=capacity) aborts in debug; in release size==capacity is false forever after, so the table never grows again (until an erase-driven shrink). Chains lengthen unboundedly.
- Trigger: OOM exactly when size==capacity, then further inserts.
- In-game/runtime effect: debug-build abort, or silent permanent O(n) degradation of a hot table.
- Suggested fix: check the result and return HT_ERROR (or keep inserting but change predicate to `size >= capacity` so growth is retried). Do both.

### [F6] Load-factor/threshold/reserve contract is incoherent — Severity: Low; Category: logic/performance
- Location: 270-284, 330-334, 392-393; header HT_LOAD_FACTOR=5, HT_GROWTH_FACTOR=2, HT_MINIMUM_CAPACITY=8
- Evidence: `table->threshold = capacity * HT_LOAD_FACTOR;` (x5) but grow fires at `size == capacity` (load 1.0); reserve does `_ht_resize(table, minimum_capacity / HT_LOAD_FACTOR)`.
- Why wrong: threshold implies 5 elements/bucket are tolerated, yet insert rehashes at 1/bucket, so ht_reserve cannot prevent rehashes: reserve(1000) on a fresh table gives capacity 200/threshold 1000, then inserts still rehash at 200, 400, 800. Reserve also under-delivers at the margin: fresh table threshold=40, reserve(41) resizes to 41/5=8 buckets (same capacity, pointless full rehash) leaving threshold 40 < 41; any minimum not divisible by 5 ends with threshold = floor(min/5)*5 < min.
- Trigger: any ht_reserve call (no call sites outside this file today; latent), or relying on threshold semantics.
- In-game/runtime effect: wasted rehash hitches (frame spikes if on a hot path); no correctness loss.
- Suggested fix: pick one model: either grow at size==threshold (load 5, longer chains) or set HT_LOAD_FACTOR semantics to buckets-per-element consistently and make reserve round up: `(minimum + HT_LOAD_FACTOR - 1) / HT_LOAD_FACTOR`, skipping resize if capacity unchanged.

### [F7] Self-copy/self-move and overwriting an initialised destination leak or destroy data — Severity: Low; Category: leak/data loss, aliasing
- Location: 12-37, 38-71, 72-84
- Evidence: ht_copy `_ht_allocate(first, second->capacity)` overwrites first->nodes unconditionally; ht_move `*first = *second; second->nodes = NULL;`; ht_setup likewise overwrites table->nodes.
- Why wrong: ht_copy(&t,&t): allocate replaces t.nodes (old array+all nodes leaked), loop then iterates the new empty array, size is copied across — returns SUCCESS with size>0 but zero entries. ht_move(&t,&t): struct self-assign then nodes=NULL — table destroyed, everything leaked, size stale. Setup/copy/move onto an already-initialised destination leaks its entire contents with no warning.
- Trigger: aliasing (generic code, swap-like shuffles) or re-setup of a live table; ht_copy/ht_move have no callers today and no re-setup of a live table was observed, hence Low.
- In-game/runtime effect: silent total data loss for that table plus leak; subsequent size-driven logic wrong.
- Suggested fix: `if (first == second) return HT_SUCCESS;` in copy/move; document or enforce that setup/copy/move destinations must be uninitialised (return HT_ERROR if ht_is_initialized(dest)).

### [F8] Unchecked multiplication overflow in allocation sizing — Severity: Medium; Category: integer overflow
- Location: 386-393, 381-384, 416
- Evidence: `malloc(capacity * sizeof(HTNode*))`, `memset(table->nodes, 0, capacity * sizeof(HTNode*))`, `table->threshold = capacity * HT_LOAD_FACTOR;`, `_ht_resize(table, table->size * HT_GROWTH_FACTOR)`.
- Why wrong: no overflow check. E.g. on 64-bit, ht_setup capacity 2^61+1 wraps the byte count to 8: malloc/memset succeed tiny, but table->capacity stays huge, so _ht_hash can return an index far beyond the allocation — OOB read/write on first insert/lookup. threshold x5 wraps similarly.
- Trigger: huge capacity argument to ht_setup/ht_reserve. Observed call sites pass small literals (8/16/64/256), so this is latent/API-level, not currently attacker-reachable from the snippets seen.
- In-game/runtime effect: heap corruption if a future caller derives capacity from file/network/save data.
- Suggested fix: in _ht_allocate, `if (capacity > SIZE_MAX/sizeof(HTNode*) || capacity > SIZE_MAX/HT_LOAD_FACTOR) return HT_ERROR;` and guard size*2 in _ht_adjust_capacity.

### [F9] ht_insert accepts NULL value; zero key/value sizes are not rejected — Severity: Low; Category: input validation
- Location: 127-145, 340-364, 12-15
- Evidence: key is NULL-checked (135) but value never is; duplicate path `memcpy(node->value, value, table->value_size);`, creation path same at 363 (only an assert at 347, gone in release).
- Why wrong: insert(table,key,NULL) with value_size>0 is a NULL memcpy crash/UB. ht_setup with key_size==0 makes every key compare equal (memcmp 0) and hash constant — a silently degenerate one-entry table; value_size==0/key_size==0 also make malloc(0) implementation-defined (may return NULL, turning every insert into HT_ERROR).
- Trigger: caller bug or computed sizes reaching zero.
- In-game/runtime effect: crash, or a table that quietly holds only one entry.
- Suggested fix: `if (value == NULL) return HT_ERROR;` in ht_insert; reject key_size==0 in ht_setup (allow value_size==0 only deliberately, with malloc(max(1,size))).

### [F10] ht_erase reports HT_ERROR after the erase already succeeded — Severity: Low; Category: error semantics
- Location: 231-240
- Evidence: node unlinked, `_ht_destroy_node(node); --table->size;` then shrink resize failure `return HT_ERROR;`
- Why wrong: the entry is gone and the table is valid (resize restores old array on failure, 413-418), yet caller is told it failed. A caller that retries gets HT_NOT_FOUND, which equals HT_SUCCESS (0) anyway (F13); a caller that rolls back or logs corruption is misled. Shrink failure is non-fatal and should not fail the erase.
- Trigger: OOM during post-erase shrink.
- In-game/runtime effect: spurious error handling for a successful removal.
- Suggested fix: ignore shrink failure (retry next erase) and return HT_SUCCESS; optionally note it via a separate mechanism.

### [F11] Assert-before-runtime-check makes debug builds abort where release returns HT_ERROR — Severity: Low; Category: inconsistent contract
- Location: 43-47, 74-78, 87-91, 110-111, 131-135, 162-166, 272-273
- Evidence: e.g. `assert(ht_is_initialized(second)); ... if (!ht_is_initialized(second)) return HT_ERROR;`
- Why wrong: the file's own comments (16-19, 248-251) explain this idiom was removed from ht_setup/ht_clear because the assert fires first; the same pattern remains in copy/move/swap/destroy/insert/contains/reserve. So NULL/uninitialised input aborts in debug, returns HT_ERROR in release — error paths cannot be tested in debug builds, and behaviour differs by build type.
- Trigger: passing NULL/uninitialised table in a debug build.
- In-game/runtime effect: dev-build crashes on paths designed to be handled; masks F2-style testing.
- Suggested fix: drop the asserts where a runtime check follows (keep asserts for purely internal invariants like _ht_destroy_node).

### [F12] HT_ERROR (-1) is truthy where callers may boolean-test — Severity: Low; Category: API trap
- Location: 158-176, 262-265; header HT_ERROR=-1, HT_FOUND=01, HT_NOT_FOUND=0, HT_SUCCESS=0, HT_INSERTED=0, HT_UPDATED=1
- Evidence: ht_is_empty(NULL) returns HT_ERROR; ht_contains on bad input returns HT_ERROR.
- Why wrong: `if (ht_is_empty(t))` and `if (ht_contains(t,k))` both take the true branch on error — treating a broken table as empty/present. Only exact comparison against the constants is safe, which the int-returning, bool-adjacent naming does not signal.
- Trigger: boolean-style call sites: all 8 ht_contains call sites outside this file use `!ht_contains(...)` (map.c:359-384, 477, 669), so on HT_ERROR they take the 'present' branch; ht_is_empty has no callers.
- In-game/runtime effect: wrong branch on exactly the error path.
- Suggested fix: document compare-against-constants, or return HT_NOT_FOUND/0-style falsy errors from predicate-like functions.

### [F13] HT_SUCCESS == HT_NOT_FOUND == HT_INSERTED (all 0), so ht_erase success and absence are indistinguishable — Severity: Low; Category: API/error semantics
- Location: 212-245 (returns at 240, 244); header hashtable.h:20,23,25
- Evidence: ht_erase returns HT_SUCCESS on erasing and HT_NOT_FOUND when the key is absent; both macros are 0 (HT_INSERTED is also 0, HT_UPDATED/HT_FOUND are 1).
- Why wrong: no caller can distinguish 'erased' from 'was not there' by the return value, unlike ht_contains (FOUND=1/NOT_FOUND=0) and ht_insert (INSERTED=0/UPDATED=1). This also nullifies the retry signal discussed in F10.
- Trigger: any caller that needs to know whether an erase removed anything; all 4 current ht_erase callers ignore the return, so impact today is nil.
- In-game/runtime effect: none currently; latent trap for future callers (e.g. refcount/free-on-erase logic would silently misfire).
- Suggested fix: give HT_NOT_FOUND a distinct value (e.g. 2) after auditing ht_contains/ht_erase comparisons, or document that ht_erase's return only signals HT_ERROR vs not-error.

## Suspected issues / needs runtime test
### [S1] HT_USING_POWER_OF_TWO mask is wrong for non-power-of-two capacities — Severity: Low (suspected, conditional)
- Location: 319-325. Evidence: `return table->hash(key, table->key_size) & (table->capacity - 1);` but capacities are arbitrary: ht_setup accepts any value, ht_reserve produces e.g. 9/20/41, shrink produces size*2 for any size.
- Why suspected: grep shows the macro is defined nowhere in src, so the modulo path is what builds today. If enabled, masking is still in-bounds (result <= capacity-1) but most buckets become unreachable — capacity 10 reaches only buckets {0,1,8,9} — causing severe clustering, not corruption.
- How to test: build with -DHT_USING_POWER_OF_TWO, insert into capacity-10 table, dump bucket occupancy. Fix: round capacities up to powers of two in _ht_allocate when the macro is set, or delete the branch.

### [S3] Predictable djb2 + signed-char sign extension — Severity: Low (suspected)
- Location: 304-317. Evidence: `char* key = raw_key; hash = ((hash << 5) + hash) ^ key[byte];`
- Why suspected: where char is signed, bytes >= 0x80 sign-extend into size_t before the XOR — still deterministic within a process, so no correctness bug, but hash values differ across platforms (bad only if ever persisted/shared) and distribution for high-byte keys is skewed. djb2 is also trivially hash-floodable if any key material is attacker-influenced (ping table keys are uint64 and use the default hash; map tables install int_hash instead; key provenance not verified); with grow-at-load-1.0, a flooded bucket degrades linearly.
- How to test: bucket-occupancy histogram with real key sets; confirm whether any key derives from network input. Fix: `unsigned char*`, and a stronger mixer if keys are untrusted.

### [S4] Interior value pointers and HT_LOOKUP_AS dereference — Severity: Low (suspected)
- Location: 188, 205 return node->value; header:78-79 HT_LOOKUP_AS dereferences ht_lookup's result unconditionally.
- Why suspected: returned pointer is invalidated by erasing that key, ht_clear, ht_destroy, ht_copy/move over the table (but survives insert/rehash, since nodes are individually allocated). HT_LOOKUP_AS on a missing key is a NULL deref. The macro has no call sites outside hashtable.h:78-79 today; whether ht_lookup callers (6 outside this file) retain pointers across mutation was not verified.
- How to test: grep ht_lookup call sites for retention across erase/clear (HT_LOOKUP_AS itself is unused). Fix: document invalidation; prefer checked lookup at call sites.

## Gameplay / physics / feel risks
N/A directly — no gameplay, physics, dt, or rendering logic in this file. Indirect feel risk only: rehash/clustering hitches on chunk/font/map paths via F6/S1/S3, and missing-entry gameplay glitches (unloaded chunk work, font cache misses, damaged-voxel loss) if F1/F7 ever trigger. Cross-referenced, not duplicated.

## Suggestions (not bugs)
1. Single-allocation nodes: _ht_create_node does 3 mallocs per entry (hot for chunk/map inserts). One block for node+key+value (with alignment padding) cuts allocator traffic and failure modes; medium effort, touches destroy/copy.
2. Use calloc in _ht_allocate instead of malloc+memset (387-390); same semantics, possibly mmap-zero-page fast path for large tables. Trivial.
3. Check duplicate before growing in ht_insert (137-147): updating an existing key in a full table currently triggers a pointless full rehash. Reorder: lookup first, grow only on the insert path, recomputing index after any grow. Low effort; interacts with F5 fix.
4. ht_clear should reuse the bucket array (free nodes, memset array, size=0, keep capacity) instead of destroy+minimum-alloc (255-257): removes F4's allocation entirely and avoids shrink-to-8-then-regrow churn for the periodically cleared map tables. Low effort.
5. Preserve chain order in ht_copy/_ht_rehash if iteration order is ever observable (ht_iterate is defined in utils.c:112, not read here): push_front reverses each chain. Only fix if a caller depends on order; otherwise document unordered.
6. Hygiene: remove unused stdio.h (7), fix the mangled hash comment URL (306, "sstp://...hash.ssml"), write HT_FOUND as 1 not 01 (header), const-qualify key parameters and ht_is_initialized/ht_is_empty, use memmove for the duplicate-update memcpy (144) so self-assignment via a lookup pointer is defined. All trivial, zero behaviour change.
7. Document the contract in the header: thread-safety (none — no locking in this file; chunk/map callers appear to hold their own locks), destination-must-be-uninitialised, pointer invalidation (S4), compare-against-constants (F12). Zero code risk.

## Cross-file checks
- hashtable.h:10-28 (constants/enum): HT_MINIMUM_CAPACITY=8, HT_LOAD_FACTOR=5, HT_GROWTH_FACTOR=2, HT_SHRINK_THRESHOLD=4, HT_ERROR=-1/HT_SUCCESS=0/HT_UPDATED=1/HT_INSERTED=0/HT_NOT_FOUND=0/HT_FOUND=01, HT_INITIALIZER all-zero — basis for F2, F6, F12 arithmetic.
- hashtable.h:35-55 (HTNode/HashTable fields): 8 HashTable fields, confirming ht_swap (93-100) swaps all of them and HT_INITIALIZER arity matches.
- hashtable.h:78-79 HT_LOOKUP_AS macro — basis for S4.
- HT_USING_POWER_OF_TWO grep across src: only occurrence is hashtable.c:320 — basis for S1 (branch currently dead).
- ht_setup call sites: chunk.c:174 (pointer key, cap 64), font.c:114 (struct font_backed_id key, cap 8 — S2), map.c:441/743/747/754 (uint32 keys, all four tables install custom int_hash/int_cmp: 442-443, 744-745, 749-750, 756-757), ping.c:185 (uint64 key, cap 64, return checked). Several sites do not check ht_setup's return (chunk/font/map:441/743), which combined with F2 means a failed setup can crash at first lookup rather than degrade.
- ht_clear call sites: map.c:258, 792 — basis for F4/Sugg.4 relevance.
- Call counts outside hashtable.c/h (definitions/declarations excluded): ht_setup 7, ht_destroy 8, ht_insert 8, ht_contains 8, ht_lookup 6, ht_const_lookup 1, ht_erase 4, ht_clear 2, ht_iterate 5, ht_iterate_remove 4 (both defined in utils.c:112/77, not read); ht_copy/ht_move/ht_swap/ht_is_empty/ht_is_initialized/ht_reserve 0. All 4 ht_erase callers ignore its return value.

## Coverage statement
Read in full: src/hashtable.c lines 1-444 (all of it, one numbered dump). Cross-file evidence limited to the grepped snippets listed above; no other file was read in full. Not verified: ht_iterate/ht_iterate_remove implementations (located at utils.c:112/77, not read), whether any key material is network/file-derived (S3, F8 reachability), pointer-retention patterns (S4), and actual OOM behaviour (F1/F4/F5/F10 are code-reading certainties about the paths, but no fault-injection test was run). No build or runtime test was performed.

## Verification pass 1
- Source lines re-read: 444; findings checked: 16 (F1-F12, S1-S4, plus suggestions); corrections: 10, namely (1) coverage-table rows for ht_erase/_ht_default_compare/_ht_default_hash updated for F13/S2-removal, ranges already tiled 1-444 contiguously with no gaps/overlaps; (2) S2 removed as disproved (below); (3) cross-file call counts corrected - declarations/definitions had been counted as call sites (actual outside hashtable.c/h: setup 7, destroy/insert/contains 8 each, lookup 6, const_lookup 1, erase 4, clear 2, iterate 5, iterate_remove 4, copy/move/swap/is_empty/is_initialized/reserve 0) and all four map tables shown to install int_hash/int_cmp; (4) F6 trigger corrected, ht_reserve has no caller; (5) F7 severity Medium->Low, ht_copy/ht_move have no callers; (6) F12 verified: all 8 ht_contains sites use !ht_contains(...), ht_is_empty has no caller; (7) F5 clarified, invariant breaks only on inserting a new key after failed grow; (8) F10 retry wording corrected, HT_NOT_FOUND==HT_SUCCESS; (9) S3 corrected (map tables use int_hash, not djb2) and S4 narrowed (HT_LOOKUP_AS unused outside the header); (10) F2/F4 reachability notes added (unchecked ht_setup is the reachable F2 producer today; both ht_clear callers ignore its return), Suggestion 3 now notes recomputing index after grow, Suggestion 5 locates ht_iterate at utils.c:112, header finding counts added.
- False positives removed/downgraded: S2 removed - struct font_backed_id is __attribute__((packed)) { enum font_type type; float size; } (font.c:76-79), so there is no padding to feed memcmp/djb2, and its construction at font.c:197 is a designated initializer; F7 downgraded Medium->Low (see above).
- Missed findings added: F13 (HT_SUCCESS==HT_NOT_FOUND==HT_INSERTED==0 makes ht_erase erased-vs-absent indistinguishable; Low, no current caller checks).
- Coverage fixes: none to ranges (already contiguous 1-444); finding-ID cells updated as in correction (1).
- Remaining unverified: ht_iterate/ht_iterate_remove bodies (utils.c:112/77, located not read) and whether iteration order is depended on; ht_lookup pointer retention across erase/clear; key provenance/hash-flooding exposure for default-hash tables (chunk/font/ping); OOM fault-injection for F1/F4/F5/F10; whether any ht_destroy call site can double-destroy; float bit-pattern keying of the packed font key (-0.0/NaN size values at font.c:197) - lead only, no evidence h can take those values.
