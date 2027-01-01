# Audit: src/utils.h
- Lines/bytes: 36 lines, 1158 bytes.
- Role: Declaration-only header for five utilities implemented in `utils.c`: in-place-looking `base64_decode`, integer-key hash-table callbacks `int_cmp`/`int_hash`, and hash-table traversal helpers `ht_iterate`/`ht_iterate_remove`. It pulls in `hashtable.h` for the `HashTable` type. No macros (other than the include guard), types, globals, or inline code are defined here, so almost all runtime risk lives in the implementation and in callers — what this file itself controls is the API contract, and that contract is entirely undocumented.
- Overall risk verdict: **Low direct risk, medium contract risk.** No confirmed defect in the declarations themselves: signatures match the definitions found in `utils.c` and `int_cmp`/`int_hash` match the `comparison_t`/`hash_t` typedefs in `hashtable.h`. The hazards are ambiguous/undocumented semantics (especially the two opposite-looking `bool` callback meanings), a signed-`int` length on a decoder for potentially untrusted data, generic symbol/guard names, and reliance on a transitive include for `size_t`.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1 | Leading blank line | Nothing | OK |
| 2–19 | GPL license banner (KyroSpades, ByteBit 2017–2020) | Attribution/licensing only | OK |
| 20–22 | Blank + `#ifndef UTILS_H` / `#define UTILS_H` | Include guard | S5 (generic guard name) |
| 23–27 | Includes: `<stdint.h>`, `<stdbool.h>`, `"hashtable.h"` | `bool` for lines 33–34; `HashTable` type; `size_t` only transitively via `hashtable.h`→`<stddef.h>`; `<stdint.h>` unused by any declaration here | S4; Suggestion 3 |
| 28–29 | `int base64_decode(char* data, int len);` | Declares Base64 decoder; mutable buffer + signed length + `int` result, no contract stated | S1 |
| 30–34 | `int_cmp`, `int_hash`, `ht_iterate_remove`, `ht_iterate` declarations | Hash callbacks matching `hashtable.h` typedefs; traversal helpers with `bool` callbacks, semantics unstated | S2, S3, S6 |
| 35–36 | Blank + `#endif` | Closes guard (no trailing comment naming the guard) | OK |

## Confirmed bugs
None found in this file. Confidence basis: (a) every line was read — the file contains only a license banner, an include guard, three `#include`s, and five function declarations, with no executable code, macros with side effects, or type definitions that could contain a logic/memory bug; (b) cross-file grep shows each declaration's signature textually matches its definition (`utils.c:40,61,67,77,112`) and `int_cmp`/`int_hash` match `comparison_t`/`hash_t` (`hashtable.h:30-31`), so there is no declaration/definition or function-pointer type mismatch; (c) `bool` and `HashTable` are properly provided by the direct includes, and `size_t` is currently provided transitively. The issues below are therefore contract/portability risks whose runtime impact depends on `utils.c` and callers, not defects provable from this header alone.

## Suspected issues / needs runtime test
### [S1] `base64_decode` contract: signed `int len`, mutable buffer, ambiguous `int` return — Severity: Medium (suspected); Category: untrusted-input / API contract; Location: line 29
- Evidence: `int base64_decode(char* data, int len);`
- Why suspect: Nothing states whether decoding is in-place in `data`, whether output is NUL-terminated, what the return value means (decoded length? 0/-1 status?), how padding/whitespace/invalid characters are handled, or what negative/`NULL`/zero `len` does. `int` (vs `size_t`) invites truncation if a caller passes a `size_t` length > `INT_MAX` and sign bugs if a computed length goes negative; non-`const char*` implies mutation, so passing a string literal or read-only/mmap'd packet buffer would be UB if it writes in place. Cross-file grep found **no caller** of `base64_decode` anywhere in `src/` (only the definition at `utils.c:40`), so it is currently dead API surface — but exactly the kind of helper a future network/map-download feature would wire to untrusted input.
- Trigger: future caller passes server-supplied Base64 with `len` from a packet field (negative, oversized, or not a multiple of 4), or checks the return as a status when it is actually a length (or vice versa).
- Effect: potential OOB read/write in the decoder, silently truncated/garbage decoded data, or a crash — severity depends entirely on `utils.c`, not audited here.
- Test/fix: read `utils.c:40` body (separate audit) for negative/malformed handling; document the contract in the header, or better change to `bool base64_decode(char* data, size_t len, size_t* out_len)` / return `ptrdiff_t` with `-1` on error. If truly unused, delete declaration + definition.

### [S2] `ht_iterate` vs `ht_iterate_remove` callback `bool` meanings are unstated and plausibly opposite — Severity: Medium (suspected); Category: logic / stuck-state; Location: lines 33–34
- Evidence: `void ht_iterate_remove(HashTable* ht, void* user, bool (*callback)(void* key, void* value, void* user));` and `bool ht_iterate(HashTable* ht, void* user, bool (*callback)(void* key, void* value, void* user));`
- Why suspect: Identical callback signatures, no comments. From call sites, `ht_iterate`'s callback returning `true` appears to mean "stop / found" (`map.c:607: bool collision = ht_iterate(&collapsing->voxels, ..., falling_blocks_collision);` — the outer return is used as a found-flag), while `ht_iterate_remove`'s callback presumably returns `true` to mean "remove this entry" (used at `chunk.c:1644`, `font.c:366`, `map.c:297`, `ping.c:242`). A developer who guesses the polarity wrong gets silent non-removal (leaked/stale entries, retries forever) or premature traversal exit (missed collision/meshing work) with no compile error. Also unstated: may the callback insert/erase into the same table (classic iterator-invalidation/UAF), may it mutate `key` (which would corrupt bucket placement), and are `NULL` `ht`/`callback` tolerated? `ht_iterate_remove` returning `void` also gives no removed-count or error signal.
- Trigger: new callback written from the header alone; or an existing callback that inserts into the traversed table.
- Effect: stale chunk/font/ping entries never cleaned, falling-block collision/meshing silently skipped, or UAF if mutation during traversal is unsafe in `utils.c`.
- Test/fix: verify polarity + mutation rules against `utils.c:77,112` bodies and one callback of each kind; then document both polarities in header comments and consider distinct callback typedefs (e.g. `ht_visit_fn` vs `ht_remove_fn`) so the intent is visible at the declaration.

### [S3] `int_cmp`/`int_hash` key-size and return-value conventions unstated; very generic global names — Severity: Low (suspected); Category: logic / linkage; Location: lines 31–32
- Evidence: `int int_cmp(void* first_key, void* second_key, size_t key_size);` / `size_t int_hash(void* raw_key, size_t key_size);`
- Why suspect: Nothing states the expected `key_size` (must it be `sizeof(int)`, or are arbitrary-width integer keys supported?), whether `int_cmp` returns 0-on-equal (memcmp-style, as `hashtable.h` presumably expects) or a boolean, or whether keys are read as `int` regardless of `key_size` (a mismatch would be an OOB read on smaller keys). Non-`const void*` matches `hashtable.h:30-31`, so that part is forced by the typedefs, not a local mistake. Separately, `int_cmp`/`int_hash` are maximally collision-prone exported names, and `minheap.h:43-44` redeclares the identical pair — legal C (identical redeclaration) but it obscures ownership and would collide with any third-party/static-lib symbol of the same name at link time.
- Trigger: table created with a key size other than the implementation assumes (call sites seen: `map.c:442-443,744-757` assign them to voxel/ping-style tables); or linking a library exporting `int_cmp`.
- Effect: wrong equality/hash → lost or duplicated entries (e.g. damaged-voxel/falling-block bookkeeping silently misbehaving); or a duplicate-symbol link error.
- Test/fix: confirm assumed key width in `utils.c:61,67` vs each table's `ht_setup` key size; document it; consider renaming to `ht_int_cmp`/`ht_int_hash` and declaring them in exactly one header.

### [S4] `size_t` used but `<stddef.h>` not included directly — Severity: Low (suspected); Category: portability / build fragility; Location: lines 24–27, 31–32
- Evidence: includes are `<stdint.h>`, `<stdbool.h>`, `"hashtable.h"`; `size_t` appears at lines 31–32.
- Why suspect: It compiles today only because `hashtable.h:6` includes `<stddef.h>`. If that include is ever removed/reordered, or this header is ever made standalone, every includer breaks. (`<stdint.h>` may also provide `size_t` on some libcs, but that is not guaranteed by the C standard.)
- Trigger: innocent cleanup of `hashtable.h` includes.
- Effect: build breakage across all includers; no runtime effect.
- Test/fix: add `#include <stddef.h>`; verify with a TU containing only `#include "utils.h"`.

### [S5] Generic include guard `UTILS_H` — Severity: Low (suspected); Category: portability; Location: lines 21–22, 36
- Evidence: `#ifndef UTILS_H` / `#define UTILS_H`.
- Why suspect: `utils.h`/`UTILS_H` is one of the most common header/guard names in C codebases. If any other header in the include path (vendored lib, platform SDK) uses the same guard and is included first, this header's declarations silently vanish, surfacing later as implicit-declaration errors or, worse, mismatched implicit `int` returns for `ht_iterate`'s `bool` on old C standards.
- Trigger: adding a dependency with its own `utils.h` guard.
- Effect: confusing build errors or silently wrong declarations.
- Test/fix: rename guard to e.g. `KYROSPADES_UTILS_H`; grep the tree for other `UTILS_H` definitions.

### [S6] No `extern "C"` guards — Severity: Low (suspected); Category: portability; Location: whole file
- Evidence: declarations at lines 29–34 with no `#ifdef __cplusplus` wrapper.
- Why suspect: Only matters if any C++ translation unit includes this header; the grep found C callers only, and whether the project has C++ TUs was not verified. If one appears, it would look for C++-mangled symbols and fail to link against `utils.c`.
- Trigger: first `.cpp` file including `utils.h`.
- Effect: undefined-reference link errors.
- Test/fix: check for C++ TUs in the build; add the standard `extern "C"` guard pair if any exist or are planned.

## Gameplay / physics / feel risks
No direct gameplay code here. Indirectly, S2 is the one with feel impact: `ht_iterate` drives falling-block collision/meshing/particles (`map.c:499,514,607,622`), so a callback-polarity or early-exit misunderstanding there would present as blocks falling through, missing meshes, or missing particles rather than a crash. `ht_iterate_remove` drives chunk-update draining (`chunk.c:1644`) and ping retries (`ping.c:242`), where non-removal would present as stale chunk work or repeated pings. `base64_decode` has no in-tree caller, so no current gameplay exposure (S1).

## Suggestions (not bugs)
1. Document each declaration's contract in a one-to-three-line comment (ownership/mutation, `NULL`/empty tolerance, return meaning, callback polarity, mutation-during-iteration rule). Benefit: removes S1–S3 ambiguity at near-zero risk; effort: minutes once `utils.c` semantics are confirmed.
2. Introduce named callback typedefs for the two traversal functions instead of repeating the raw function-pointer type. Benefit: readable signatures, one place to document polarity; risk: mechanical churn at call sites if typedefs are enforced.
3. Drop unused `<stdint.h>` (no fixed-width type is used in this header) and add `<stddef.h>` (S4). Benefit: honest, self-contained includes; risk: an includer secretly relying on this header to provide `<stdint.h>` would break — grep includers first.
4. Delete or revive `base64_decode`: it has no caller in `src/`. Benefit: less dead, untrusted-input-shaped surface to audit/secure; risk: an out-of-tree or planned caller exists — confirm before removal.
5. Add a trailing comment to `#endif` (`/* UTILS_H */`, matching `hashtable.h:112` style) and, if renaming the guard per S5, do both together. Benefit: readability in nested-include debugging; risk: none.

## Cross-file checks
- `src/hashtable.h:5-6,30-31,42-55` — confirmed `<stdbool.h>`/`<stddef.h>` includes (basis for S4), `comparison_t`/`hash_t` typedefs matching `int_cmp`/`int_hash` signatures, and the `HashTable` struct definition used by lines 33–34.
- `src/utils.c:40,61,67,77,112` (declaration lines only, via grep; bodies not read — separate audit) — confirmed all five definitions exist with signatures matching this header; used to rule out declaration/definition mismatch.
- Call sites via grep: `chunk.c:1644`, `font.c:366`, `map.c:297`, `ping.c:242` (`ht_iterate_remove`); `map.c:259,499,514,607,622` (`ht_iterate`, incl. the `bool collision =` usage informing S2); `map.c:442-443,744-757` (`int_cmp`/`int_hash` assignments, S3). Callback bodies were not read.
- `src/minheap.h:43-44` — identical redeclarations of `int_cmp`/`int_hash` (S3).
- `base64_decode` — grep across `src/` found no caller, only the definition (S1, Suggestion 4).

## Coverage statement
Read: all 36 lines of `src/utils.h` (1–36) in full, numbered. Cross-file: only the grep snippets listed above; no other file was read in full, and `utils.c` function bodies were deliberately not read (they belong to that file's audit), so implementation-level behaviour behind S1–S3 (negative-length handling, callback polarity, assumed key width, mutation-during-iteration safety) could not be verified from this file and is reported as suspected, not confirmed. Not verified: whether any C++ TU includes this header (S6), whether another `UTILS_H` guard exists outside `src/` (S5), and whether `base64_decode` is referenced from outside `src/` (build scripts, other directories).
