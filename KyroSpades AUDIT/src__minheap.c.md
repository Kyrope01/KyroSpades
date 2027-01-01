# Audit: src/minheap.c

- Lines/bytes: 165 lines, 4352 bytes.
- Role: A binary min-heap of `struct minheap_block { uint32_t pos; }`, ordered solely by `pos_keyy(pos)` (the low 8 bits of the packed voxel key, i.e. height Y). Its only in-tree user is the collapsing-structure flood fill in `map.c`, which extracts lowest-Y blocks first to detect connection to the ground layer. It also exports a priority-update API (`minheap_set`, fed by the pointer returned from `minheap_put`) that currently has no caller.
- Overall risk verdict: **Low for the game as shipped, Medium as an API.** The actually-used paths (`create`/`put`/`extract`/`isempty`/`destroy`) are algorithmically correct and recently hardened (NULL checks, realloc-to-temp, growth guard). The unused update path is broken in two independent ways — it corrupts the Z coordinate on every call, and the element pointer it depends on is invalidated by ordinary heap operations — so the first future caller of `minheap_set` will introduce data corruption. No Critical/High issue is reachable in current integration.

## Block-by-block coverage

| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1–19 | License header | GPL notice, leading blank line | OK |
| 20–27 | Includes | stdio/stdlib/string/float/stdint + `minheap.h` | OK; unused includes → Suggestion 6 |
| 28–34 | `nodes_swap` (static) | Swaps two heap elements by index, no bounds check | OK for internal callers; unsafe only via F2 |
| 35–42 | `minheap_create` | `index=0`, `length=256`, malloc; on failure `length=0` | Silent failure S2; NULL/double-create S1 |
| 43–55 | `minheap_clear` | `index=0`, shrink realloc to 256, keeps old buffer if shrink fails | Correct fallback; no caller; S1, S3 |
| 56–62 | `minheap_destroy` | `free`, NULLs pointer, zeroes counters | OK, double-destroy safe; `destroy(NULL)` S1 |
| 63–66 | `minheap_isempty` | Returns `index <= 0` | OK; NULL deref S1 |
| 67–94 | `minheap_extract` | NULL/empty guard returns `{0}`; moves last element to root, sifts down by Y | Sift-down correct; sentinel F5; overflow F4 |
| 95–115 | `minheap_increase` (static) | Rewrites Y to larger `value`, sifts down | **F1 (Z corrupted)**, F3, F4 |
| 116–129 | `minheap_decrease` (static) | Rewrites Y to smaller/equal `value`, sifts up | **F1 (Z corrupted)**, F3 |
| 130–136 | `minheap_set` | Dispatches to increase/decrease by comparing `value` to current Y | F1, F2, F3; no NULL/range validation |
| 137–165 | `minheap_put` | NULL guard, doubling growth with realloc-to-temp, append + sift up, returns `h->nodes + k` | Sift-up correct; returned pointer F2; overflow F4; silent failure S2 |

## Confirmed bugs

### [F1] `minheap_set` destroys the Z coordinate on every call — Severity: Medium; Category: logic / data corruption; Location: lines 97, 118

Evidence:
```c
b->pos = pos_key(pos_keyx(b->pos), value, pos_keyy(b->pos));   // line 97, and identically line 118
```
with (from `minheap.h:24-27`) `pos_key(x,y,z) (((z)<<20)|((x)<<8)|(y))`, `pos_keyy(key) ((key)&0xFF)`, `pos_keyz(key) (((key)>>20)&0xFFF)`.

Why wrong: the third argument of `pos_key` is Z, but the code passes `pos_keyy(b->pos)` — the *old Y* — instead of `pos_keyz(b->pos)`. Every priority update rewrites the block's Z to its previous height. This fires even for a no-op update: `minheap_set(h, b, pos_keyy(b->pos))` takes the decrease branch (line 132, `value >` is false) and still rewrites `pos`. X and the new Y survive; Z does not.

Trigger/specific case: block at (x=10, y=30, z=400), `minheap_set(h, b, 31)` produces (10, 31, 30) instead of (10, 31, 400). Any block with `z != old y` (essentially all of them) is moved.

In-game/runtime effect: none today — grep shows `minheap_set` has no caller in `src/` (only declaration `minheap.h:51` and this definition), which is why this is Medium rather than High. The first caller (e.g. an A*/pathfinding open-list, which this API shape clearly anticipates) would silently teleport nodes in Z, corrupting whatever map lookup consumes the extracted position, with no crash to point at the cause.

Suggested fix:
```c
b->pos = pos_key(pos_keyx(b->pos), value, pos_keyz(b->pos));
```
in both `minheap_increase` and `minheap_decrease` (better: one shared helper, Suggestion 1, so the two copies cannot diverge again).

### [F2] Pointer returned by `minheap_put` is invalidated by normal heap use, but is the only handle `minheap_set` accepts — Severity: Medium; Category: API design / use-after-free + wrong-element; Location: lines 99, 120, 131–136, 164

Evidence:
```c
return h->nodes + k;              // line 164: address of element inside the heap array
int k = b - h->nodes;             // lines 99, 120: set() recovers index from that address
```

Why wrong: the returned pointer identifies a *slot*, not an *element*, and slots change occupants constantly. (a) Any later `minheap_put` that sifts up swaps elements (lines 156–158), so the saved pointer now addresses a different block; `minheap_extract` likewise moves the last element to the root and swaps down (lines 73, 89). (b) Any later `put` that grows the heap `realloc`s `h->nodes` (line 145), leaving the saved pointer dangling — `minheap_set` then writes `b->pos` into freed memory and computes `k` from a stale base. (c) `minheap_set`/`increase`/`decrease` never validate that `b` lies in `[h->nodes, h->nodes + h->index)`: a pointer to an already-extracted slot (`k >= index`, still inside the allocation) is silently mutated with no heap effect; a pointer outside the allocation yields negative/huge `k` and out-of-bounds reads/writes in the sift loops (e.g. `h->nodes[k]`, line 122) and in `nodes_swap`.

Trigger/specific case: `p = minheap_put(h, &a); minheap_put(h, &b /* smaller Y */); minheap_set(h, p, v);` — the second put swaps `b` into `a`'s slot, so `set` updates `b`, not `a`. If the heap is exactly full before the second put (e.g. `index == length == 256` with the initial capacity), the second put instead reallocs and `p` dangles (use-after-free write at line 97/118 if the block moves).

In-game/runtime effect: none today — both call sites (`map.c:451`, `map.c:479`) ignore the return value and nothing calls `minheap_set`. But the `put`-returns-pointer + `set`-takes-pointer pairing advertises exactly this usage, so this is a trap for the next feature; combined with F1 the update API is unusable as-is.

Suggested fix: do not expose interior pointers. Either return an index and have `set` take `(h, index, value)` with a bounds check (still subject to slot-vs-element confusion after swaps — document it), or, properly, store a stable ID in `minheap_block` and maintain an ID→index map updated in `nodes_swap`. Minimum stopgap: validate in `minheap_set`:
```c
if(!h || !b || b < h->nodes || b >= h->nodes + h->index) return;
```
and document that the pointer is valid only until the next heap mutation.

### [F3] `minheap_set` value outside [0,255] wraps into X and breaks the heap invariant — Severity: Low; Category: edge case / input validation; Location: lines 97, 118, 131–135

Evidence: `value` is an unrestricted `int` fed straight into `pos_key(x, value, …)`, whose macro (`minheap.h:24`) does no masking: `(((z)<<20)|((x)<<8)|(y))`.

Why wrong: Y occupies only the low 8 bits. `value = 256` sets bit 8, i.e. sets the low bit of the X field (changing X only if it was even) and makes Y 0; `value = -1` ORs in all-ones, yielding `pos = 0xFFFFFFFF` (Y=255, X=Z=0xFFF). The dispatch at line 132 compares the *unwrapped* value against current Y, so direction and reality disagree: a negative value takes the decrease/sift-up path but actually becomes the maximum Y (255), and a value of 256 takes increase/sift-down but becomes Y=0. In both cases the node ends up on the wrong side of its parent/children — heap invariant broken, subsequent extracts out of order — plus X/Z coordinate corruption layered on F1.

Trigger/specific case: `minheap_set(h, b, 256)` or `minheap_set(h, b, -1)`; also any caller computing a priority that can exceed map height (e.g. a pathfinding cost mistaken for a Y). No current caller, hence Low.

In-game/runtime effect: latent only; if triggered, wrong extraction order (collapse/path search visits blocks out of height order) and a corrupted position.

Suggested fix: clamp or reject at the top of `minheap_set`: `if(value < 0) value = 0; if(value > 255) value = 255;` (or `assert` in debug + clamp in release). Masking inside `pos_key` itself would be broader but changes semantics for `map.c` callers — out of scope here.

### [F4] Signed overflow in growth doubling and child-index arithmetic happens before the guard — Severity: Low; Category: integer overflow / UB; Location: lines 79–86, 102–109, 141–144

Evidence:
```c
int grown = h->length > 0 ? h->length * 2 : 256;
if(grown <= h->length)
    return NULL;
```

Why wrong: the `grown <= h->length` check (line 143) is clearly meant to catch overflow, but if `h->length > INT_MAX/2`, `h->length * 2` is signed overflow — undefined behaviour that has already occurred before the check runs; an optimising compiler may assume it cannot happen and fold the guard away. Same pattern in the sift-down loops: `k * 2 + 1` / `k * 2 + 2` (lines 79, 83, 102, 106) overflow if `k` approaches `INT_MAX/2`. Relatedly, `int k = b - h->nodes;` (lines 99, 120) truncates a `ptrdiff_t` to `int`.

Trigger/specific case: requires `length` reaching 2^30 elements (a 4 GiB array of 4-byte blocks) for the doubling overflow, or a comparably large `k` for the child-index overflow — the preceding `realloc` would have to succeed at that size first. Not reachable from voxel-map workloads (map is at most 4096×256×4096 keys, and the open list holds a connected component). Hence Low despite being genuine UB.

In-game/runtime effect: practically none; theoretical miscompilation/UBSan failure only.

Suggested fix: `if(h->length > INT_MAX/2) return NULL; int grown = h->length ? h->length*2 : 256;` and/or switch `index`/`length`/`k` to `size_t`/`ptrdiff_t` throughout (Suggestion 2).

### [F5] `minheap_extract` on empty heap returns a value indistinguishable from a real block at (0,0,0) — Severity: Low; Category: API / sentinel ambiguity; Location: lines 68–70

Evidence:
```c
if(!h || h->index <= 0)
    return (struct minheap_block) {0};
```

Why wrong: `pos = 0` is the legitimate packed key for voxel (0,0,0). A caller that extracts without checking `minheap_isempty` first cannot tell "empty" from that block. The sole caller does check first (`map.c:455` `while(!minheap_isempty(&openlist))`), and even if it didn't, `pos_keyy(0) == 0 <= 1` hits the ground-layer exit at `map.c:458` — so current impact is nil, hence Low.

Trigger/specific case: any future caller extracting unconditionally in a loop and treating the result as a real position; it would process (0,0,0) repeatedly/once spuriously.

In-game/runtime effect: none currently.

Suggested fix: change signature to `int minheap_extract(struct minheap* h, struct minheap_block* out)` returning success, or document "must check `minheap_isempty` first; empty returns pos 0".

## Suspected issues / needs runtime test

### [S1] Inconsistent NULL/state tolerance: half the API guards, half dereferences blindly — Severity: Low (suspected); Category: null deref / lifecycle; Location: lines 36–66, 131–135 vs 69, 139

Evidence: `minheap_extract` checks `!h` (line 69) and `minheap_put` checks `!h || !b` (line 139), but `minheap_create` (line 37), `minheap_clear` (line 45), `minheap_destroy` (line 58), `minheap_isempty` (line 65) and `minheap_set` (line 132) dereference `h` (and `b`) unchecked. Likewise `minheap_create` on an already-created heap overwrites `h->nodes` (line 39) leaking the old allocation, and `extract`/`put` trust `index`/`length` consistency with `nodes` (e.g. `index > 0` with `nodes == NULL` dereferences NULL at line 71; negative `index` with positive `length` makes `put` write `h->nodes[h->index++]` out of bounds at line 152).

Why suspected, not confirmed: no in-tree path reaches these states — `map.c` passes `&openlist` (stack object), creates once (line 438), destroys on both exits (lines 459, 487), and internal transitions keep `index`/`length`/`nodes` consistent (failed create ⇒ `index=0,length=0,nodes=NULL`, from which `put` self-heals via `realloc(NULL,…)` and `extract` returns the sentinel; double-destroy is safe). Whether non-NULL/fresh-heap is the documented contract is unknowable from this file; the guards in `extract`/`put` suggest tolerance was intended but applied unevenly.

How to test: call each entry point with NULL and with a double-created heap under ASan/LSan; decide the contract, then either guard everywhere or remove the two existing guards and document preconditions.

Suggested fix if tolerance is intended: `if(!h) return;` at the top of create/clear/destroy/set, `return 1` in isempty, and `free(h->nodes)` before overwriting in create (safe only if `h` is zero-initialised or previously created — document which).

### [S2] Allocation failure is silent and the caller ignores it — collapse search can silently not happen — Severity: Low (suspected); Category: ignored error; Location: lines 39–41, 145–147

Evidence: `minheap_create` returns `void`; on malloc failure it sets `length = 0` (lines 40–41) with no signal. `minheap_put` does return NULL on realloc failure (lines 143–147), but both call sites discard it (`map.c:451`, `map.c:479`).

Why suspected: behaviour under OOM is arguably graceful degradation rather than a bug — create-failure is retried by the first `put` (`realloc(NULL, 256 blocks)`), and if that also fails the heap stays empty, `minheap_isempty` is immediately true, and the flood fill exits having found no ground connection. Depending on `map.c`'s surrounding logic (out of scope), that likely means a structure that should collapse stays floating, with no log. Not a crash; whether silent float is acceptable is a design question.

How to test: fault-inject malloc/realloc failure (or run under a tight ulimit) while destroying a support block; observe whether the structure floats and whether anything is logged.

Suggested fix: have `minheap_create` return `int` success, and check `minheap_put`'s return in `map.c` at least for the start block, logging once on failure.

### [S3] `minheap_clear` shrink-to-256 realloc can thrash; function is dead code — Severity: Low (suspected); Category: performance; Location: lines 44–55

Evidence: every `clear` reallocs down to exactly 256 blocks (line 50); a workload alternating clear + refill to N≫256 pays a shrink (possible copy) plus repeated doubling reallocs each cycle. Grep shows no caller of `minheap_clear` in `src/`, so this is hypothetical. Note the failure path is correct: if the shrink realloc fails, old `nodes`/`length` are retained with `index = 0` (lines 51–54), so no leak/UAF — only retained capacity.

How to test: if a caller appears, profile clear/refill cycles with a large heap; compare against keeping capacity.

Suggested fix: make `clear` just `h->index = 0;` (keep capacity, like most container clears), or shrink only above a threshold (e.g. `length > 4096`). Or delete the function until needed.

## Gameplay / physics / feel risks

No direct physics/feel surface: this is a container, not simulation code. Indirectly, via `map.c`'s collapse flood fill: extraction order is by height Y only, ties broken by heap shape (strict `<` comparisons, lines 80–86, 156) — order among equal-Y blocks is arbitrary but that does not change the final connected set, only visit order; lowest-first is what lets the search exit early on reaching `y <= 1` (`map.c:458`). The core `put`/`extract` sift logic was verified by reading: sift-up (lines 154–162) and sift-down (lines 76–91) maintain the min-heap invariant, terminate (k strictly moves toward root/leaves), handle the single-element extract (self-copy at line 73) and equal keys (no swap, break) correctly. Real gameplay risks are the latent ones cross-referenced above: F1/F2/F3 if the update API is ever wired into gameplay code, and S2 (structure silently not collapsing under OOM). No dt/frame-rate, collision, or interpolation concerns exist in this file.

## Suggestions (not bugs)

1. **Deduplicate sift-up/sift-down into `sift_up(h,k)`/`sift_down(h,k)` helpers.** The sift-down loop is copy-pasted at lines 76–91 and 100–114, sift-up at 121–128 and 155–162; F1 exists precisely because a line was duplicated in two places. Benefit: one place to fix/test. Risk/effort: low, mechanical.
2. **Use `size_t` for `index`/`length` and `ptrdiff_t` for pointer-difference indices.** Removes F4's overflow class and the truncation at lines 99/120. Effort: touches `minheap.h` struct; comparisons with `int` loop vars need care.
3. **Add `const` where applicable:** `minheap_isempty(const struct minheap*)`, `minheap_put(..., const struct minheap_block*)`. Documents intent, enables const callers. Effort: trivial, header + definition.
4. **Secondary tie-breaker in comparisons** (e.g. fall back to full `pos` comparison when Y ties) if deterministic extraction order ever matters for reproducible collapse behaviour/replays. Benefit: determinism; risk: changes current visit order (should be gameplay-neutral), tiny hot-path cost.
5. **Optional `minheap_reserve(h, n)`** so a caller that knows the component size avoids repeated doubling reallocs on big collapses; `put`/`extract` are already O(log n) with cheap macro key extraction, so this is the only plausible hot-path win. Effort: small.
6. **Trim unused includes** (`stdio.h`, `string.h`, `float.h` — lines 21, 23, 24; nothing here uses them) and make `minheap.h` self-contained (it uses `uint32_t`/`size_t` at lines 34/43–44 without including `<stdint.h>`/`<stddef.h>`; this file masks that by including `<stdint.h>` first at line 25). Benefit: faster builds, header usable standalone. Effort: trivial; check `map.c` still compiles.

## Cross-file checks

- `src/minheap.h` (full file, 54 lines): `pos_key`/`pos_keyx`/`pos_keyy`/`pos_keyz` macro definitions (lines 24–27) — required to prove F1 (third argument is Z, code passes old Y) and F3 (no masking, Y is low 8 bits); struct layouts (lines 33–41: block is a lone `uint32_t`, heap counters are `int`); exported prototypes (lines 46–52).
- `src/map.c` grep hits for `minheap`/`pos_key` (lines 38, 125, 148, 164, 265–267, 351–399, 437–487, 573–588, 664, 683): established that `map.c` is the only consumer; lifecycle is create-once/destroy-on-both-exits (438/459/487); `put` return values ignored (451, 479); `extract` guarded by `isempty` (455–456) with ground check `pos_keyy(current.pos) <= 1` (458); and that `minheap_set`/`minheap_clear` have no callers anywhere in `src/` — the basis for downgrading F1–F3/S3 severity. Whole files were not read; only grep lines.
- Arithmetic check: `INT_MAX/2 = 1073741823`, confirming the F4 overflow threshold (`length = 2^30` already exceeds it).

## Coverage statement

Read every line of `src/minheap.c`, lines 1–165 (165 lines / 4352 bytes), in one numbered pass; block table above tiles 1–165 contiguously with no gaps. Cross-file verification was limited to the grep snippets and header listed above — `map.c` was not read in full, so claims about its behaviour rest only on the cited lines. Not verified: runtime behaviour (no build/test execution), compiler-specific handling of the F4 overflow, whether `minheap_set`/`minheap_clear` are called from outside `src/` (e.g. tests or platform code not in the searched tree), and the intended API contract for NULL/fresh-heap preconditions (hence S1 is suspected, not confirmed).

## Verification pass 1
- Source lines re-read: 165; findings checked: 8 (F1-F5, S1-S3, plus suggestions/coverage/cross-file claims against `minheap.h` macros/prototypes and `map.c` minheap call sites); corrections: (1) F2 realloc trigger narrowed from "≥256 elements" to exactly-full heap (e.g. index==length==256), since larger heaps may have spare capacity; (2) F3 corrected `value=256` effect from "increments X by 1" to setting X's low bit via OR (X unchanged if already odd); (3) F4 overflow threshold corrected from >2^30 to length=2^30 (already > INT_MAX/2), in both F4 trigger and Cross-file checks.
- False positives removed/downgraded: none — F1 (pos_keyy passed as Z at lines 97/118 vs minheap.h:24-27), F2, F3, F4, F5 all confirmed with correct lines/reachability (set/clear have no src/ caller; map.c put returns ignored, extract isempty-guarded); S1-S3 remain genuinely contract/runtime-dependent.
- Missed findings added: none — block-by-block re-scan (create/clear/destroy/isempty/extract/increase/decrease/set/put, sift logic, alloc-failure and overflow paths) found no additional reachable bug beyond F1-F5/S1-S3.
- Coverage fixes: none — table tiles 1-165 contiguously with correct block ranges.
- Remaining unverified: runtime/OOM behaviour, compiler handling of F4 UB, callers outside src/, intended NULL/fresh-heap contract, and map.c behaviour beyond grep-cited lines.
