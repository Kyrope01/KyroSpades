# Audit: src/minheap.h
- Lines/bytes: 54 lines, 1563 bytes.
- Role: Header-only interface for a min-heap used by map collapsing code, plus voxel-position packing macros (`pos_key*`: x in 12 bits, y in 8 bits, z in 12 bits of a 32-bit key), two hash/compare declarations, and an unused `path_vec` type. It contains no function bodies; all behaviour lives in `minheap.c`/`utils.c` (not audited here, snippets only).
- Overall risk verdict: **Low–Medium.** No executable code, but the packing macro is mathematically unsafe for negative/out-of-range/signed inputs (confirmed aliasing, possible signed-overflow UB), and the heap API contract (ownership, empty/OOM behaviour, pointer validity) is entirely undocumented. Current call sites appear to keep coordinates small, which limits present-day impact.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1 | Blank line | — | OK |
| 2–19 | License comment | GPLv3 header, KyroSpades/ByteBit | OK |
| 20–23 | Include guard open | `#ifndef MINHEAP_H` / `#define`, blank lines | OK |
| 24–27 | `pos_key`, `pos_keyx/y/z` macros | Pack/unpack x:12, y:8, z:12 into one key | F1; decode side OK (masks rescue sign-extended shifts) |
| 28–31 | `struct path_vec` | Three `short` coords | Dead type, see Suggestions 1 |
| 32–35 | `struct minheap_block` | Single `uint32_t pos`; no priority field | F3 |
| 36–41 | `struct minheap` | `int index`, `int length`, `nodes*` — all public | S3 |
| 42–44 | `int_cmp`, `int_hash` decls | Hash-table callbacks, non-const `void*`, `size_t` | F2, Suggestions 1–2 |
| 45–52 | Heap API decls | create/clear/destroy/isempty/extract/set/put | F2, F3, S1, S2 |
| 53–54 | Blank + `#endif` | Closes guard | OK |

## Confirmed bugs
### [F1] `pos_key` does not mask or unsigned-cast: negative/out-of-range inputs alias to other voxels; signed `z >= 2048` is UB — Severity: Medium; Category: overflow/aliasing, coordinate encoding; Location: line 24 (decoders 25–27)
- Evidence: `#define pos_key(x, y, z) (((z) << 20) | ((x) << 8) | (y))`
- Why wrong: No field is masked to its width (x/z 12 bits, y 8 bits) and nothing is cast to `uint32_t`, so the result type/signedness depends on the caller's argument types. Verified arithmetic: `pos_key(4096,0,0)` decodes as `(0,0,1)`; `pos_key(0,256,0)` decodes as `(1,0,0)`; `pos_key(0,-1,0)` = `0xFFFFFFFF` decodes as `(4095,255,4095)`; `pos_key(-1,0,0)` would decode as `(4095,0,4095)` under two's-complement wraparound (sign extension pollutes every higher field) -- in C, however, left-shifting a negative signed x/z is itself UB, so that decode is not guaranteed semantics. If `z` is a signed `int` (the natural type at call sites, e.g. decode results fed back in), `z << 20` overflows signed range for `z >= 2048` — undefined behaviour — even though `pos_keyz`'s `0xFFF` mask advertises z up to 4095. Half the advertised z range is UB with signed inputs.
- Trigger/specific case: Cross-file grep shows neighbour probes passing `y2 - 1`, `y2 + 1`, `x2 - 1`, `x2 + 1`, `z2 +/- 1` into `pos_key` (`map.c:359-384`) with no border guard in that block (351-384), and direction-offset coords constructed at `map.c:467-473` before the bounds check at :476 that gates `minheap_put` at :479 -- so at the second site the aliased key is not used, but a negative x/z offset is still evaluated by the macro (negative-shift UB) before the guard. At a world border (`y2 == 0`, `x2 == 0`, ...) the negative component would, under two's-complement wraparound, sign-extend into a far-away valid-looking key instead of a distinct out-of-bounds key. Whether collapsing-set construction can place a border voxel in the first block was not fully verified, so in-game reachability of a wrong lookup is unproven -- but the macro itself provides zero protection.
- In-game/runtime effect: A border-neighbour `ht_contains` lookup false-positives only if the aliased key exists; with the default 512x64x512 map (`map.c:50-52`) an aliased 4095/255 key cannot be in an in-bounds collapsing set, so today this is chiefly UB/wrong-key hygiene, becoming a live connectivity error (floating cluster treated as supported or vice versa) if map dimensions or entry ranges grow toward the field limits. With larger maps (z >= 2048) it is signed-overflow UB that optimisers may exploit unpredictably.
- Suggested fix: `#define pos_key(x,y,z) ((((uint32_t)(z) & 0xFFFu) << 20) | (((uint32_t)(x) & 0xFFFu) << 8) | ((uint32_t)(y) & 0xFFu))` plus a debug assert / caller-side bounds check, since masking alone still maps `-1` to the max coordinate. Better: a `static inline uint32_t pos_key(int,int,int)` with range asserts (see Suggestions 3).

### [F2] Header is not self-contained: uses `uint32_t` and `size_t` without including `<stdint.h>`/`<stddef.h>` — Severity: Low; Category: portability/build; Location: lines 34, 43–44 (no includes anywhere in file)
- Evidence: `uint32_t pos;` … `int int_cmp(void* first_key, void* second_key, size_t key_size);`
- Why wrong: Including `minheap.h` as the first header in any translation unit fails to compile. It currently works only because both includers (`map.c:38`, `minheap.c:27`, per grep) happen to include other headers first — an invisible, fragile precondition.
- Trigger/specific case: New `.c` file, unity-build reordering, or include-what-you-use cleanup in `map.c`/`minheap.c`.
- In-game/runtime effect: None at runtime; build breakage only.
- Suggested fix: Add `#include <stddef.h>` and `#include <stdint.h>` inside the guard.

### [F3] Heap element has no priority storage, so `minheap_set(value)` can only work by overwriting coordinate bits — Severity: Low; Category: API/data-model design; Location: lines 33–35, 51
- Evidence: `struct minheap_block { uint32_t pos; };` and `void minheap_set(struct minheap* h, struct minheap_block* b, int value);`
- Why wrong: There is nowhere to store `value` except inside `pos`. Cross-file snippet confirms the consequence: `minheap.c:97` and `:118` do `b->pos = pos_key(pos_keyx(b->pos), value, pos_keyy(b->pos))` — the new priority replaces the y field, the old y is shoved into the z field, and the original z coordinate is destroyed. Values outside 0–255 also carry into the x field (same unmasked-macro problem as F1). Heap ordering likewise compares `pos_keyy(...)` (`minheap.c:80–85`), i.e. priority *is* the y coordinate — a coupling this header never documents.
- Trigger/specific case: Any future caller of `minheap_set` expecting the block's position to survive a priority change. Grep shows **no current caller** of `minheap_set` (or `minheap_clear`) outside `minheap.c`, so present-day impact is nil; severity is Low for that reason.
- In-game/runtime effect: None today; a trap for the next user of the API (wrong voxel extracted/processed after a priority update).
- Suggested fix: Either delete `minheap_set`/`minheap_clear` as dead API, or add an explicit priority field to `minheap_block` and document that ordering is by that field, not by y. At minimum document the y-as-priority convention at lines 33–35.

## Suspected issues / needs runtime test
### [S1] Undocumented pointer-validity contract for `minheap_put` return value and `minheap_set` argument — Severity: Low (suspected); Category: use-after-free risk; Location: lines 51–52
- Evidence: `struct minheap_block* minheap_put(struct minheap* h, struct minheap_block* b);`
- Why suspected: The returned pointer presumably points into `h->nodes`, which `minheap.c:145` `realloc`s on growth — so a stored return value dangles after a later `put`. Likewise `minheap_set` provably requires `b` to point *inside* the heap array: its helpers compute `int k = b - h->nodes;` (`minheap.c:99,120`), so passing a caller's local copy is UB pointer subtraction; the header says neither. No current caller stores the return value or calls `set`, hence Low rather than Medium. Current callers ignore the return value (`map.c:451,479`), so no live bug is evidenced.
- How to test: Read `minheap.c` `put`/`set` bodies (outside this audit) to confirm; then grep for any stored return value. Fix regardless: document "returned pointer invalidated by next put/clear/destroy" and "`b` must be a pointer previously returned by put".

### [S2] No error/empty signalling in the API: `void` create/clear/destroy, ambiguous empty-extract — Severity: Low (suspected); Category: ignored errors; Location: lines 46–50
- Evidence: `void minheap_create(...)`, `struct minheap_block minheap_extract(...)` with no documented empty behaviour.
- Why suspected: `create`/`clear` are `void`, though their OOM paths are state-safe in snippets (create failure sets `length = 0`, `minheap.c:40-41`, so a later `put` retries growth; clear shrink-realloc failure retains the old buffer, :50-54), and `put` can signal failure by returning NULL (`minheap.c:139-147`: NULL args, growth overflow, realloc failure) -- but that convention is undocumented and the caller ignores the return (`map.c:451,479`). Snippet `minheap.c:70` shows empty extract returns `{0}`, i.e. `pos == 0`, which is also the legitimate voxel (0,0,0) -- indistinguishable from a real result; the one caller guards with `minheap_isempty` (`map.c:455`), so this is a latent footgun, not an observed bug. NULL behaviour is inconsistent and unspecified: `extract`/`put` NULL-check, while `isempty`/`create`/`clear`/`destroy`/`set` dereference their arguments. Lifecycle is likewise undocumented: `create` overwrites `nodes` without freeing (:36-39), so re-creating a live heap leaks.
- How to test: Inspect `minheap.c` allocation paths; fault-inject malloc failure. Fix: document preconditions (non-NULL, non-empty for extract) or return a status/`bool`.

### [S3] Public mutable internals with ambiguous `index`/`length` and copyable owning struct — Severity: Low (suspected); Category: encapsulation/double-free risk; Location: lines 37–41
- Evidence: `struct minheap { int index; int length; struct minheap_block* nodes; };`
- Why suspected: Nothing states whether `index` is element count and `length` capacity or vice versa (snippets suggest `length` sizes the allocation, `minheap.c:39,50`), so any caller touching them can corrupt invariants. The struct owns `nodes` yet is freely copyable by value — copying then destroying both copies would double-free. Signed `int` count/capacity also caps heap size and invites signed-overflow in growth arithmetic in the `.c` file (not audited). No caller misuse was found in grep snippets.
- How to test: Grep for direct `->index`/`->length`/`->nodes` access outside `minheap.c` and for struct copies. Fix: comment the invariant, rename to `count`/`capacity`, or make the type opaque.

## Gameplay / physics / feel risks
No physics, dt, rendering, or input code in this header. The only gameplay-adjacent risk is F1/F3 via collapsing-voxel connectivity: aliased border keys or y-as-priority extraction order could make structures collapse in the wrong order or not at all. That logic lives in `map.c`/`minheap.c`; from this header alone it is a data-integrity risk, not a demonstrated feel bug.

## Suggestions (not bugs)
1. **Remove dead/misplaced declarations.** `struct path_vec` (lines 29–31) has exactly one hit in the whole `src/` tree — its own definition. `int_cmp`/`int_hash` (43–44) are duplicated identically in `utils.h:31–32` and defined in `utils.c:61–67`; they do not belong in a heap header. Deleting both reduces drift risk. Benefit: clarity; risk: low, but first ensure includers that use `int_cmp`/`int_hash` (e.g. `map.c:442-443`) include `utils.h` directly rather than relying on this header's duplicate declarations.
2. **Const-correctness / `bool`.** `minheap_isempty` and the `int_cmp`/`int_hash` key parameters should take `const` pointers; `isempty` could return `bool`. Benefit: prevents accidental mutation through callbacks; effort: touches the hash-table compare/hash callback types as well as the `utils.c` definitions and call sites, since `map.c` assigns these functions to table fields.
3. **Replace `pos_key*` macros with `static inline` typed functions** (or at least prefix-rename them). Evidence of namespace friction: `map.h:27` contains `#undef pos_key` immediately after including `<libvxl.h>` (:26), so includers already manage macro-name collisions around this name (that undef may target libvxl's definition rather than this header's). Typed functions give argument type checking, single evaluation guarantees, and a place for range asserts. Note the macros as written are correctly parenthesised and evaluate each argument once — this is hygiene, not a bug fix beyond F1's casts.
4. **Add round-trip unit tests** for packing at field boundaries (0, 255/256, 4095/4096, negatives) so F1-class regressions are caught if map dimensions ever grow.

## Cross-file checks
One batched grep over `/mnt/data/game_src_audit/src` (patterns `pos_key\w*`, `minheap\w*`, `path_vec`, `int_(cmp|hash)`, `#include "minheap.h"`), plus packing arithmetic checks. Snippets consulted:
- `map.c:125,148,164,265–267,351–353,359–384,396–399,446,458,467–473,573–588,664,683` — `pos_key*` call sites, incl. ±1 neighbour probes (F1 trigger analysis).
- `map.c:38,437–479` — only heap user: create/put/isempty/extract/destroy; return values ignored; `minheap_set`/`minheap_clear` have no callers (F3, S1, S2).
- `map.c:442–443,744–757` — `int_cmp`/`int_hash` assigned to hash tables (Suggestions 1).
- `minheap.c:27,29–145` (hit lines only) — ordering by `pos_keyy`, `set` repacking at :97/:118, empty-extract `{0}` at :70, `realloc` at :50/:145 (F3, S1, S2, S3).
- `map.h:27` — `#undef pos_key` (Suggestions 3). `utils.h:31–32`, `utils.c:61–67` — duplicate declarations/definitions (Suggestions 1).
- Arithmetic verified in Python: field widths 12/8/12, aliasing examples and `z>=2048` signed-overflow threshold quoted in F1.
No other file was read in full.

## Coverage statement
Read all 54 lines of `src/minheap.h` (1–54) from numbered output; block table tiles 1–54 contiguously with no gaps. Cross-file verification was limited to the single batched grep above (hit lines only, capped per pattern; all patterns were under their caps: 50/41/1/14/2 hits). NOT verified: bodies of `minheap.c`/`utils.c`/`map.c` (so S1–S3 remain suspected and caller-side border guards for F1 are unconfirmed), actual map dimension limits, and whether any non-`src/` code (tests, tools) uses `path_vec` or `minheap_set`.

## Verification pass 1
- Source lines re-read: 54; findings checked: 6 (F1-F3, S1-S3) plus 4 suggestions; corrections: 7 -- (1) F1: negative signed x/z left-shift is UB, so negative alias decodes are not guaranteed C semantics; (2) F1: direction-offset site is bounds-checked after construction before `minheap_put` (alias key unused there, UB evaluation remains), neighbour block 351-384 has no border guard, and default 512x64x512 map makes aliased-key false-positives unreachable today; (3) S1 downgraded Medium->Low and `minheap_set` in-array requirement verified via `b - h->nodes` at minheap.c:99,120; (4) S2: `put` can return NULL on failure (undocumented, ignored by caller), create/clear OOM paths are state-safe, NULL handling is inconsistent across the API, re-`create` leaks; (5) Suggestion 1 deletion risk qualified (includers may rely on duplicate declarations); (6) Suggestion 2 const-correctness also touches hash-table callback types; (7) Suggestion 3 `#undef pos_key` may target libvxl's macro, not this header's.
- False positives removed/downgraded: none removed; S1 downgraded Medium (suspected) -> Low (suspected) as no caller stores the `put` return or calls `set`.
- Missed findings added: none as new IDs (NULL/lifecycle contract gaps folded into S2); F2, F3, S3 and coverage table verified as written.
- Coverage fixes: none; table tiles 1-54 contiguously and block ranges match source.
- Remaining unverified: exact `minheap_put` return expression, whether collapsing-set construction can insert border voxels for map.c:359-384 probes, runtime values of map_size_x/y/z, and non-`src/` users of `path_vec`/`minheap_set`.
