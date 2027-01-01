# Audit: src/list.h
- Lines/bytes: 26 lines, 713 bytes. Role: interface for a generic by-value dynamic array (`struct list`, 10 functions, traverse enum), used mainly for config keys/macros/settings/file entries. No implementation, comments, or includes.
- Overall risk: **Low** (all confirmed findings Low after verification; Medium items are implementation-dependent suspected only). Nothing executes here; risk is contract risk — non-self-contained header, a type-width inconsistency, misleading comparator names, and no documented preconditions (init, ownership, invalidation, bounds, OOM, NULL) for a container whose misuse causes leaks/UAF/OOB in `list.c` (audited separately).

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-4 | Blank + guard `LIST_H` | Prevents double inclusion | Generic guard, no `extern "C"` — Suggestion 4 (S4 removed in verification: sole `LIST_H`, no C++ TU) |
| 5-8 | `struct list { void* data; size_t elements, element_size, mem_size; }` | Storage, count, stride, capacity (bytes? unstated) | `size_t` w/o include — F1; public mutable invariants — F4 |
| 9-13 | `enum list_traverse_direction` | Direction for `list_find` | Constants used only inside `list.c:37,45`; no external caller (via `list_find`) — Suggestion 3 |
| 14-24 | Prototypes `list_created/create/free/sort/find/get/add/remove/clear/size` | Whole API | F2, F3, F4, S1-S3, S5 |
| 25-26 | Blank + `#endif` | Closes guard | OK (no guard comment; Suggestion 4) |

## Confirmed bugs
### [F1] Not self-contained: `size_t` used, `<stddef.h>` not included — Severity: Low; Category: portability/build
- Location: lines 5-8, 16, 20, 22; file has no `#include`.
- Evidence: `size_t elements, element_size, mem_size;`
- Why wrong: compiles only because every current includer includes stddef/stdlib/string first (verified: `config.h:24` before `:26`; `hud.c:22,24` stdlib/string before `:63`; `list.c` before `:7`; `ping.c` string.h before `:32`).
- Trigger: new TU or include reorder including `"list.h"` first → `unknown type name 'size_t'`. Build break only.
- Fix: add `#include <stddef.h>` after the guard (cf. `http.h:19`).

### [F2] `list_size` returns `int`, count is `size_t` — Severity: Low; Category: overflow/signedness
- Location: line 7 vs 24. Evidence: `size_t elements` vs `int list_size(struct list* l);`
- Why wrong: count > `INT_MAX` truncates/goes negative; callers loop in `int` (`config.c:279,514,527,541,795`) and pass `int` to `list_get(l, size_t)`, forcing signed indexing API-wide.
- Trigger: >2,147,483,647 elements — practically unreachable (16 B elements = ~32 GiB (34 GB); macros capped `config.c:776`), but `config_file` is file-fed so no type-enforced bound. Effect if hit: silently skipped iteration (lost keys/settings).
- Fix: `size_t list_size(const struct list* l);` + `size_t` loop indices, or document/enforce a max-elements cap in `list_add`.

### [F3] Comparator parameter names swapped between `list_sort` and `list_find` — Severity: Low; Category: API contract/logic
- Location: lines 18-19.
- Evidence: header sort `cmp(const void* obj, const void* ref)`, find `cmp(const void* a, const void* b)`; definitions reverse this (`list.c:64` sort `a,b`; `list.c:33` find `obj,ref`).
- Why wrong: names don't affect C compatibility but are the only documentation. Sort cmp is symmetric (element/element, qsort-style); find cmp is asymmetric (element vs search key, possibly different layouts). Header labels them backwards.
- Trigger: writing a find comparator from the header → reversed args, wrong matches or OOB read if key object is smaller. Mitigated: `list_find` has zero callers; sole sort caller `config.c:1065`.
- Fix: rename to match semantics; state both return conventions (sort: qsort-style ordering; find: e.g. 0 = match — confirm in `list.c`).

### [F4] No documented contract for any function — Severity: Low; Category: memory-safety API design
- Location: lines 5-24 (zero comments). Evidence: bare prototypes, e.g. `void* list_add(struct list* l, void* e); int list_created(struct list* l);`, plus public mutable fields.
- Why wrong: reader cannot tell: (a) must `struct list` be zero-initialised before `list_created`? (uninitialised stack struct = UB; current users are zero-init globals `config.c:67-71`); (b) does `list_add` copy `*e` or retain the pointer? (callers pass stack addresses `config.c:308,777` — safe only if it copies); (c) are `list_get/find/add` pointers invalidated by add/remove/clear/free? (near-certain if storage reallocs, as `mem_size` suggests); (d) `list_get/remove` out-of-range behaviour; (e) NULL `l/e/cmp/ref` tolerance; (f) meaning of `list_add` return + OOM reporting, given create/remove/clear/free return `void`; (g) `mem_size` units, and that callers must not write public fields (inconsistent `data/elements/element_size/mem_size` = OOB in `list.c`); (h) self-aliasing `list_add(l, list_get(l,i))` if storage moves; (i) element alignment and destructor/ownership on clear/free for elements holding pointers.
- Trigger: any new user guessing wrong — e.g. caching a `list_get` pointer across `list_add`, or double `list_create` (callers must hand-guard with `list_created`, `config.c:942-955,1116-1119`, a pattern never stated).
- Effect: leak/UAF/double-free/silent data loss in config/keybind/macro handling.
- Fix: short contract comment block covering (a)-(g), or opaque struct. No code change required.

## Suspected issues / needs runtime test
### [S1] Double-`list_create` leak; `list_free` reset semantics unknown — Severity: Medium (suspected); Category: leak/UAF
- Location: lines 15-17, 23. Callers guard create with `list_created` (`config.c:942-953`); `list_free` has no caller in `src/` (only `list.c:24` definition), so free path is unexercised.
- Suspected: create-on-created leaks old `data`; free may not zero the struct → `list_created` after free / double-free / use-after-free unsafe.
- Test: create→add→create and free→created→free under ASan/LSan; verify in `list.c` audit.

### [S2] Degenerate inputs not excluded — Severity: Medium (suspected); Category: edge cases/crash
- Location: lines 16, 18-22. `list_create(l,0)`, `list_get(l,SIZE_MAX)`, `list_remove` OOB, `cmp==NULL`, out-of-enum direction, NULL `l` — none forbidden in writing.
- Suspected: `element_size==0` → div-by-zero/zero-stride aliasing in capacity maths; OOB get/remove → OOB read/memmove if implementation trusts index.
- Test: unit-test each under ASan/UBSan; confirm assert vs graceful handling.

### [S3] OOM signalling ambiguous; `list_add` return ignored — Severity: Low (suspected); Category: ignored errors
- Location: lines 16, 21. No caller uses the result: no assignment/condition on `list_add` in `src/` (159 external call sites; e.g. `config.c:308,777,844`).
- Suspected: if NULL signals OOM, failures silently drop settings/keys/macros; if implementation aborts on OOM, policy is undocumented.
- Test: malloc fault-injection or read `list.c`; then document and check returns if needed.

### [S4] — removed in verification pass 1: sole `LIST_H` definition in tree and no C++ sources found; future-collision/`extern "C"` point retained as Suggestion 4.

### [S5] Interior-pointer invalidation across mutation — Severity: Medium (suspected); Category: UAF
- Location: lines 19-22. `list_find/get/add` return `void*` into storage that add/remove/clear/free/sort mutate; `list_get` has 20 external call sites (`config.c` x11, `hud.c` x9, e.g. `hud.c:5155`).
- Suspected: holding a returned pointer across a growing add (realloc) or remove/clear dangles; no caller read deeply enough to confirm a violation.
- Test: grep get-then-add/remove sequences; ASan run of HUD macro add/remove (`hud.c:9627`).

## Gameplay / physics / feel risks
N/A directly: no gameplay/physics/timing/input/rendering or inline code in this header. Indirect only: lists back config keys/macros/settings, so F4/S1/S3/S5 would surface as lost/duplicated keybinds/macros/settings, not movement jank. No dt/collision/interpolation concerns.

## Suggestions (not bugs)
1. Const-correctness: `list_created/list_size(const struct list*)`, `list_add(..., const void* e)` if it copies; decide/document `list_get` mutability. Benefit: const usability, signals non-mutation; risk: minor caller churn.
2. Names/types: `list_created`→`list_is_created` returning `bool` (needs `<stdbool.h>`), `elements`→`count`, `mem_size`→`capacity_bytes`. Benefit: removes ambiguity; risk: touches `list.c` + field users.
3. Dead surface: `list_find`/`list_free` have zero external callers and `LIST_TRAVERSE_*` is used only inside `list.c:37,45`; `list_sort`/`list_remove` one external caller each. Delete find+enum+implementation or unit-test (esp. BACKWARD, not-found) before first use. Risk: none if truly unused.
4. Guard hygiene: `GAME_LIST_H`, `#endif /* GAME_LIST_H */`, `extern "C"` if C++ plausible. Trivial risk.
5. `static inline` `list_size/created` (fields already public); inline `list_get` only if it preserves any bounds behaviour in `list.c`. Avoids per-iteration calls (`config.c:279` re-calls `list_size` each loop). Benefit small at config scale; optional.

## Cross-file checks
- `list.c:9,15,24,33,64,70,76,95,114,127` definition signatures only (bodies unread): confirmed F3 swap; all prototypes defined.
- Includers `config.h:24,26`, `hud.c:63`, `list.c:7`, `ping.c:32` + preceding includes: F1 latent, not breaking.
- Caller greps, `src/` 180 C/H files: create/created only `config.c:942-955,1116-1119`; `list_get` 20 / `list_size` 21 / `list_add` 159 external call sites (23/23/161 raw hits incl. header+definition/internal), `list_add` return never used; sort/remove 1 external caller each; find/free zero external callers, traverse constants only `list.c:37,45`; globals `config.c:67-71`, externs `config.h:220,231,267`.
- Arithmetic: `INT_MAX` x 16 B = ~32 GiB / 34 GB (F2).

## Coverage statement
Read all 26 lines / 713 bytes with line numbers; table tiles 1-26, no gaps. Cross-file work was grep-only as listed; `list.c`/caller bodies were not read, so S1/S2/S3/S5 implementation behaviour (bounds, OOM, free-reset, invalidation, cmp convention) is unverified here and left to `list.c` audit/runtime tests. No build/test run.

## Verification pass 1
- Source lines re-read: 26; findings checked: 9 (F1-F4, S1-S5); corrections: (1) F4 Medium->Low (undocumented contract, no current misuse proven) and overall Low-Medium->Low; (2) F2 arithmetic 34 GiB->~32 GiB/34 GB (2 places); (3) precision: traverse constants are used in `list.c:37,45` (not unused in `src/`), external call-site counts get/size/add = 20/21/159 (not 22/22/160), `hud.c:22,24` includes specified; (4) S4 removed as below; (5) F4 contract scope expanded (self-aliasing add, alignment, element destructor/ownership) and F3 fix now covers sort return convention too — no new ID, subsumed by F3/F4; (6) S3 strengthened: all 159 external `list_add` callers ignore the return, not just samples; (7) Suggestions 2/5 caveated (`<stdbool.h>` for `bool`; inline `list_get` only if bounds behaviour preserved).
- False positives removed/downgraded: S4 removed from body (sole `LIST_H` definition, no C++ sources in tree; retained only as Suggestion 4); F4 severity downgraded Medium->Low.
- Missed findings added: none (header-only hunt: alignment/self-alias/destructor gaps folded into F4; const/dead-surface/guard already covered).
- Coverage fixes: ranges already tiled 1-26 contiguously with correct block names; only verdict-column wording fixed (traverse use, S4 reference).
- Remaining unverified: S1/S2/S3/S5 implementation behaviour (double-create/free-reset, degenerate/OOB inputs, OOM policy, pointer invalidation) and exact comparator convention — `list.c` bodies not read here, left to `list.c` audit/runtime tests. No build/test run.
