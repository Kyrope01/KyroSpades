# Audit: src/chunk.h
- Lines/bytes: 70 lines, 2276 bytes. Role: public interface to the voxel-terrain chunk system — compile-time chunk geometry (16-block chunks, 32x32 grid over a 512x512 world), the extern global `chunks[]` array holding per-chunk GL display list / height bound / generation state, and prototypes for lifecycle, worker meshing (greedy/naive/textured), rebuild/draw/shadow passes, block-update notification, and client-side hidden-cell (turret pillar) support. It contains no executable logic; all behaviour lives in chunk.c.
- Overall risk verdict: LOW. No memory-unsafe code in the header itself, and verification found the conditional paths clamped or fixed in-tree (512x64x512 map never reassigned; shadow extent clamped). The real risks are contract risks: a hard-coded 512 world size with no stated invariant, one non-prototype declaration, dead exported surface, overloaded coordinate naming (chunk `y` vs world height `y` vs `start_z`), and undocumented threading/lifecycle/null/bounds preconditions for a multithreaded subsystem whose state is a mutable extern global.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-19 | Blank + GPL license banner | Copyright/licence | OK |
| 20-32 | Include guard, system + local includes | `CHUNK_H` guard; stdint/pthread/stdbool/stddef; glx.h, tesselator.h, libvxl.h | S6, Suggestions 2-3; pthread.h unused by anything declared here |
| 33-35 | `CHUNK_SIZE`, `CHUNKS_PER_DIM` | 16; `(512/CHUNK_SIZE)` = 32 | S1; no static asserts |
| 36-43 | `extern struct chunk { ... } chunks[...]` | display_list, max_height (documented as vertex bound incl. top face), updated, created, gen (uint64), x, y; 1024 entries | F2 (dead `updated`), S7 |
| 44-46 | `CHUNK_WORKERS_MAX 16` | Cap on meshing worker threads | OK as-is; fragile if edited (Suggestion 4) |
| 47-52 | init/deinit/block_update/update_all/generate | Lifecycle, single-cell update notification, per-frame upload, pthread worker entry `void* chunk_generate(void*)` | S3 |
| 53-56 | generate_greedy/naive/textured | Meshers taking libvxl copy + tesselator + `int* max_height` out-param; naive also `int ao` | F2, S3, S8 |
| 57-61 | rebuild_all/draw_visible/draw_shadow/queue_blocks | Full remesh, frustum-culled draw, depth-only shadow draw (commented), block queueing | F1, S2, S3 |
| 62-68 | Hidden-cell API + comment | set/query/refile single cells kept solid but unmeshed (smoke turret pillars); verified set calls refile itself (chunk.c:461) | S8 (coordinate bounds unstated) |
| 69-70 | Blank + `#endif` | Closes guard | OK |

## Confirmed bugs
### [F1] `chunk_queue_blocks()` is not a prototype — Severity: Low; Category: API/type-safety, portability
- Location: line 61. Evidence: `void chunk_queue_blocks();` — the sole empty-parens declaration among lines 47-68, all others use `(void)` or typed params. Cross-check: definition matches at chunk.c:1634 `void chunk_queue_blocks() {`; callers network.c:2639, 2750 pass no arguments.
- Why wrong: in C17 and earlier, `()` declares a function with unspecified parameters, so the compiler cannot diagnose argument-count/type errors at call sites, and calling it with arguments is undefined behaviour. In C23 `()` means `(void)`, so the same header silently changes meaning with `-std=` — the project's standard is not stated here.
- Trigger/effect: a future edit `chunk_queue_blocks(x)` compiles (at most a warning) pre-C23 instead of erroring; no current caller triggers it, hence Low.
- Suggested fix: `void chunk_queue_blocks(void);` in header and definition; same for the definitions chunk.c:148 `chunk_init()`, 1464, 1574 (their header decls are already `(void)`).


### [F2] Dead surface: `updated` field and exported meshers/worker — Severity: Low; Category: dead code / needless exposure
- Location: lines 39, 52-56. Evidence: verified grep for `\bupdated\b` over src/ — the only field occurrence is this declaration (other hits are comments/strings/`--updated`); `chunk_generate_greedy/naive/textured` have no callers outside chunk.c definitions/wrappers (1442-1458), and `chunk_generate` is referenced only by pthread_create (chunk.c:183).
- Why wrong: dead fields invite stale-state bugs (someone sets `updated` expecting an effect); exported-but-internal functions widen the misuse surface in S3, including `int ao` (line 55) whose valid range is undocumented while sibling flags use `bool` (line 66).
- Suggested fix: make internal-only functions `static` or move to a private header, delete or document `updated`, type `ao` as `bool` if truthiness is all that matters.

## Suspected issues / needs runtime test
### [S1] Hard-coded 512 world: maps larger than 512x512 would silently lose chunk updates — Severity: Low (latent; unreachable in-tree as verified); Category: edge case / silent feature failure
- Location: lines 33-34, 43. Evidence: `#define CHUNKS_PER_DIM (512 / CHUNK_SIZE)`; array fixed at 1024 chunks.
- Why suspected: chunk.c:1602-1603 guards `x >= CHUNKS_PER_DIM * CHUNK_SIZE || z >= CHUNKS_PER_DIM * CHUNK_SIZE` in `chunk_block_update`, i.e. edits at x/z >= 512 are dropped rather than indexing OOB (good), but the header never states "world must be <=512" nor ties 512 to the map loader's limit. Verification: `map_size_x/y/z` are initialised 512/64/512 (map.c:50-52) and never reassigned anywhere in src/, so no current map source exceeds 512. If that invariant were ever broken, terrain there would never remesh (stale/invisible blocks), and worse, the hidden-cell bitmap is fixed 512x64x512 (chunk.c:422-428) while `chunk_cell_hidden`/`chunk_set_cell_hidden` guard only against `map_size_*` (chunk.c:438, 446), so out-of-invariant coordinates would index it out of bounds. If CHUNK_SIZE is ever changed to a non-divisor of 512, integer division leaves an uncovered strip with the same symptom; CHUNK_SIZE > 512 makes the array size 0.
- How to test: if map loading ever gains variable sizes, load/host a >512 map, edit/hide a block at x=520, observe remesh and run ASan. Add `_Static_assert(512 % CHUNK_SIZE == 0)` and ideally derive from a named `WORLD_SIZE_XZ`.

### [S2] `chunk_draw_shadow(float)` range contract unstated; only +Inf/huge direct input reaches an int cast — Severity: Low (latent); Category: UB on out-of-contract float
- Location: line 60. Evidence: `void chunk_draw_shadow(float render_distance);` with only a purpose comment (line 59); chunk.c:400 passes `fmaxf(render_distance, 0.0F)` into chunk.c:287 `((int)render_distance + CHUNK_SIZE - 1) / CHUNK_SIZE + 1`.
- Why suspected (narrowed on verification): negative and NaN inputs are already neutralised by `fmaxf` (returns 0.0F for NaN), contrary to the original claim. Only +Inf or finite values near/above INT_MAX would make the float->int cast (or the `+ CHUNK_SIZE - 1` addition) UB. That is unreachable from the sole caller: shadow.c:237 clamps `extent` to [64,176] via `fminf(fmaxf(...))` (which also absorbs NaN/Inf render distance) and shadow.c:341 passes `extent + (float)map_size_y`, i.e. 128-240.
- How to test: harness direct call with INFINITY, 1e30f under UBSan float-cast-overflow; fix by documenting/clamping the range here and in chunk.c (e.g. reject `!(render_distance <= 4096.0F)`).

### [S3] No documented preconditions: null pointers, thread affinity, GL context, lifecycle order — Severity: Low; Category: contract / crash & race trap
- Location: lines 36-43, 47-68. Evidence: all functions return `void`/`bool` with no error channel; mesher params are bare pointers `struct libvxl_chunk_copy* blocks, struct tesselator* tess, int* max_height`.
- Why suspected: implementations dereference `*max_height = 0` immediately (chunk.c:630, 1027, 1286), so NULL out-params crash, yet the header doesn't say non-null. `chunks[]` is a mutable extern global in a system with up to 16 worker threads (line 45) and a pthread entry point exported at line 52 (`chunk_generate`, used only as the start routine at chunk.c:183 with NULL data), but nothing states which fields (`display_list`, `created`, `gen`, `max_height`) are main-thread-only vs worker-visible, whether draw/deinit require a current GL context, or whether double-init/deinit or draw-before-init are safe. Grep shows `gen`/`created` writes and display-list create/destroy on what appear to be main-thread paths (chunk.c:1523, 1525, 1581, 258-260), so no race is evidenced — it is simply uncontracted. `chunk_init` returning void also means queue/thread creation failure (chunk.c:169, 183) cannot be reported to main.c:1981 through this API.
- How to test: TSan run during rebuild+edit storm; call-order fuzz (draw/deinit before init, double deinit) in a debug build; then document the contract in the header rather than changing signatures wholesale.

### [S6] Generic include guard and no C++ linkage guards — Severity: Low; Category: portability
- Location: lines 21-22. Evidence: `#ifndef CHUNK_H`.
- Why suspected: `CHUNK_H` is a name another library header could plausibly define (the tree already vendors lodepng with its own chunk API), in which case this header is silently skipped and errors surface far away. No `extern "C"` guards, so including it from a C++ TU would mangle all 15 functions plus the `chunks` variable. Neither is evidenced in-tree: verification grep found no other `CHUNK_H` definition, and all 11 includers are .c files.
- How to test: grep tree for other `CHUNK_H` definitions; try including from a `.cpp` file. Fix: `KYROSPADES_SRC_CHUNK_H` guard and standard `__cplusplus` wrappers if C++ inclusion is ever intended.

### [S7] Coordinate naming is self-contradictory: chunk `y` is not world `y` — Severity: Low; Category: API documentation / axis-error trap
- Location: lines 42, 50, 53, 66-68. Evidence: `int x, y;` (struct) vs `chunk_block_update(int x, int y, int z)` and `chunk_set_cell_hidden(int x, int y, int z, ...)` where `y` is height, vs `chunk_generate_greedy(..., size_t start_x, size_t start_z, ...)`.
- Why suspected (downgraded from confirmed: no current caller misuses it): within one header, `y` means the second horizontal axis in the struct (chunk.c:1581 indexes `chunks[i + k*CHUNKS_PER_DIM]`, `c->x`/`c->y` are consumed at chunk.c:1541, 1591, 1611, and chunk.c:1605 indexes by `(x/CHUNK_SIZE) + (z/CHUNK_SIZE)*CHUNKS_PER_DIM`, proving the second chunk axis is world Z) but vertical height in the cell functions. Nothing in the header says so.
- Trigger/effect: any new caller mapping `c->y` to height, or passing `(chunk_x, chunk_y)` where `(start_x, start_z)` is meant (chunk.c:538 passes `work.chunk_y` as `start_z`), gets transposed/clipped terrain or wrong-height culling. Current callers appear correct, so this is a latent trap, not a live glitch.
- Suggested fix: rename struct fields to `chunk_x, chunk_z` (or comment `/* tile coords; y is world Z */`) and likewise document cell-function axes; add a one-line axis convention comment at line 33.

### [S8] Coordinate bounds unstated: `chunk_refile_cell` neighbour arithmetic and greedy `start_x/start_z` — Severity: Low (latent); Category: overflow / OOB on out-of-contract input
- Location: lines 53-54, 68. Evidence: `chunk_generate_greedy(..., size_t start_x, size_t start_z, ...)` and `void chunk_refile_cell(int x, int y, int z);` with no stated ranges.
- Why suspected: chunk.c:467-474 computes `x - 1`/`x + 1` (etc.) before the bounds guard inside `chunk_block_update` (chunk.c:1602), so a direct call with INT_MIN/INT_MAX is signed-overflow UB; the in-tree path is safe because `chunk_set_cell_hidden` guards against `map_size_*` first (chunk.c:446) and itself calls `chunk_refile_cell` (chunk.c:461). Likewise the greedy mesher narrows `size_t` starts into `int` loop variables (chunk.c:645, 649) and indexes the block copy with them (e.g. chunk.c:670), so starts beyond the 512 world (or above INT_MAX) truncate/read OOB; the exported wrapper currently has no callers at all (F2), so this is contract-only.
- How to test: harness calls `chunk_refile_cell(INT_MAX,0,0)` under UBSan and `chunk_generate_greedy` with `start_x=512` under ASan; fix by documenting valid ranges here and guarding in the implementations (early return outside `[0,map_size_*)`; validate `start_x/start_z <= 512-CHUNK_SIZE`).

## Gameplay / physics / feel risks
No physics in this header. Rendering-feel risks are the contract ones above, all latent as verified: S1 (terrain beyond 512 never updating, if map sizes ever vary), S7 (axis transposition for future callers), S8 (out-of-contract coordinates), and S2 (shadow pass UB only on a direct out-of-range call; the real caller is clamped). Border/hidden-cell remesh is handled internally: `chunk_refile_cell` notifies all 6 neighbours (chunk.c:468-474), `chunk_set_cell_hidden` calls it itself (chunk.c:461), and map.c:891-892 notifies border neighbours on edits. `max_height` semantics are, to the header's credit, precisely documented at line 38, which protects frustum culling (chunk.c:334-336) from the classic off-by-one top-face pop-out.

## Suggestions (not bugs)
1. Add a short contract comment block: axis convention, 512 world invariant, thread affinity of `chunks[]`, lifecycle order, non-null params. Benefit: kills S7/S3/S8 class of bugs. Risk/effort: none, minutes.
2. Drop `#include <pthread.h>` (line 25): nothing declared here uses pthread types. Benefit: less namespace/platform leakage (Windows builds). Risk: a TU relying on transitive include breaks — grep first.
3. Forward-declare `struct tesselator`/`struct libvxl_chunk_copy` instead of including tesselator.h/libvxl.h (only pointers are used, lines 53-56); glx.h must stay for the embedded `display_list` (line 37). Benefit: faster builds, less macro pollution. Risk: TUs using those types via this header need their own includes.
4. `_Static_assert`s: `CHUNK_SIZE > 0`, `512 % CHUNK_SIZE == 0`, `CHUNK_WORKERS_MAX >= 1`. Benefit: config edits fail at compile time instead of silently (S1). Risk: none.
5. Consider `const` on mesher inputs that are read-only snapshots, if chunk.c agrees. Benefit: documents snapshot semantics for workers. Risk: signature churn in chunk.c wrappers.

## Cross-file checks
One batched grep over src/ for all header symbols; snippets consulted:
- chunk.c:62, 1541, 1581, 1591, 1602-1605, 1611; map.c:50-52 — array definition, indexing scheme, second axis = world Z, 512 cap guard, map sizes fixed 512/64/512 with no reassignment in src/ (S7, S1).
- chunk.c:148, 1634, 1464, 1574; network.c:2639, 2750 — empty-parens definitions/callers (F1).
- chunk.c:169, 178, 183, 511 — queue/thread creation behind void `chunk_init`, worker entry use (S3, S5).
- chunk.c:258-260, 1523, 1525 — `created`/`gen`/display-list access sites (S3).
- chunk.c:287, 334-336, 399-400; shadow.c:237, 341 — render_distance cast, `fmaxf` NaN/negative clamp, extent clamped [64,176], sole shadow caller (S2).
- chunk.c:422-474, 1520, 1648; smoke_ext_turrets.c:249-349; map.c:891-892 — hidden-cell bitmap fixed 512x64x512, set_hidden calls refile itself, refile notifies 6 neighbours (S1, S8; former S4 disproved).
- chunk.c:630, 645, 649, 670, 1027, 1286, 1442-1458; `\bupdated\b` grep over src/ — immediate `*max_height` deref, greedy start narrowing, mesher wrappers with no external callers, `updated` field never accessed (S3, F2, S8).
- glx.h:85-96 — `struct glx_displaylist` complete type justifying the glx.h include.
- Arithmetic: CHUNKS_PER_DIM = 32, total chunks = 1024.

## Coverage statement
Read all of src/chunk.h, lines 1-70 (complete file, numbered dump). Cross-file evidence is grep-level only (file:line + matched line) as listed above; chunk.c and other implementation bodies were NOT read in full, so claims about internal behaviour (thread affinity, lifecycle safety, C standard in use) are explicitly marked suspected/unverified where they depend on those bodies; bounds/map-size/remesh/`updated` claims were re-verified by grep in pass 1 (see below).

## Verification pass 1
- Source lines re-read: 70; findings checked: 8 (F1, F2, S1-S6); corrections: (1) verdict MEDIUM-conditional -> LOW; (2) F2 coordinate naming downgraded to S7 with corrected evidence lines (1541/1581/1591/1605/1611, was 160/332/1589); (3) S5 promoted to F2, `updated` deadness now grep-proven; (4) S1 Medium -> Low latent, map_size_* fixed 512/64/512 never reassigned, hidden-bitmap OOB noted if invariant breaks; (5) S2 narrowed/downgraded to Low: fmaxf (chunk.c:400) handles NaN/negative and sole caller extent clamped [64,176] (shadow.c:237), only +Inf/huge direct call remains; (6) S4 removed (see below); (7) S6 symbol count fixed (15 functions + chunks) and no in-tree CHUNK_H collision / all 11 includers .c; (8) coverage-table, gameplay and cross-file references updated to match; (9) S8 added.
- False positives removed/downgraded: S4 removed — chunk_set_cell_hidden calls chunk_refile_cell itself (chunk.c:461), refile notifies all 6 neighbours (468-474), map.c:891-892 handles edit borders; F2-as-confirmed-bug downgraded to S7 (naming trap, no live misuse).
- Missed findings added: S8 (chunk_refile_cell INT_MIN/INT_MAX neighbour-overflow before guard; greedy size_t start_x/start_z narrowing/OOB, lines 53-54/68).
- Coverage fixes: none needed — table already tiled 1-70 contiguously with correct ranges; only finding-ID references in rows 36-43/47-52/53-56/62-68 updated.
- Remaining unverified: thread affinity/lifecycle/GL-context contract (S3, needs TSan/call-order test), C standard in use for F1, whether blocks/tess are mutated (Suggestion 5), transitive pthread.h reliance (Suggestion 2).
