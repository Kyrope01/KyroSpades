# Audit: src/model_normals.h
- Lines/bytes: 112 lines, 9119 bytes.
- Role: Pure data header defining `kv6_normals[256][3]`, the lookup table that maps a KV6 voxel's stored normal index (one byte, 0-255) to a unit 3D normal vector for model lighting/shading. It contains no functions, control flow, allocation, or I/O. Cross-file grep shows it is included only by `src/model.c:38`, declared `extern` in `src/model.h:109`, and read at `src/model.c:698` and `src/model.c:938-940` (with axis remap `(x, -z, y)`, scaled by 127, at both sites).
- Overall risk verdict: **Low.** The table data itself is clean (verified below: exactly 256 entries, all unit length, no duplicates/zero/NaN/Inf/out-of-range components, strictly monotonic z). The only confirmed defect is a latent linkage/const-correctness flaw in how the table is defined in a header; it does not fire in the current single-includer build. Remaining items are S2 (pole/provenance), S3 (declaration drift/portability), and the undocumented axis convention. Index range at both current call sites is proven safe: `a = alpha(...color)` (`src/model.c:687,929`) with `#define alpha(col) (((col) >> 24) & 0xFF)` (`src/common.h:151`), so `a` is always in [0,255].

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1 | Blank line | Leading empty line | OK (nit only) |
| 2-19 | License comment | GPL-3.0-or-later header, KyroSpades/ByteBit copyright | OK |
| 20-23 | Blank + include guard open | `#ifndef MODEL_NORMALS_H` / `#define MODEL_NORMALS_H` | OK; guard correct and matched at line 112 |
| 24 | Table declaration | `float kv6_normals[256][3]` (initializer begins on line 25) — non-`static`, non-`const` definition in a header | F1 |
| 25-66 | Entries 0-125 | 42 lines x 3 entries; z from -0.99608 up to -0.01569, x/y pseudo-distributed on the sphere | Data verified OK (see below) |
| 67-109 | Entries 126-254 | 43 lines x 3 entries; z crosses 0.00000 (entry 127) up to 0.99608 (entry 254) | Data verified OK; S2 for pole asymmetry |
| 110 | Entry 255 + close | `{0.00000, 0.00000, 1.00000}};` exact +Z pole, terminates initializer | S2 |
| 111-112 | Blank + `#endif` | Closes include guard | OK |

Data verification performed on lines 24-110 (scripted parse of all literals): exactly 256 entries (255 on lines 25-109 plus 1 on line 110), so no implicit zero-padding and no excess-initializer error. Norms range 0.999994-1.000006 (mean 1.000000), i.e. unit length within 5-decimal rounding. No component has abs > 1 (extremes -0.99952 and 1.00000), no duplicate triples, no zero vectors, no NaN/Inf. Z is strictly increasing with step 0.00784/0.00785 (= 2/255 rounded) for entries 0-254; the sole smaller step is entry 254->255 (0.00392), see S2. Because max abs component is 1.0, the callers' `* 127` scaling stays within [-127, 127] and cannot overflow a signed byte.

## Confirmed bugs
### [F1] Mutable, non-static table definition in a header — Severity: Low; Category: linkage / const-correctness / latent build break
- Location: line 24 (whole definition lines 24-110).
- Evidence: `float kv6_normals[256][3]` with a full initializer, no `static`, no `const`, no `extern`.
- Why wrong: (1) This is a strong external definition, not a declaration. The include guard only deduplicates within one translation unit; if any second `.c` file ever includes `model_normals.h`, the link fails with a multiple-definition error for `kv6_normals`. (2) Without `const`, the 3072-byte table lives in writable `.data` instead of `.rodata`, so any stray write through a bad pointer/index elsewhere silently corrupts shading normals for the rest of the process instead of faulting, and the compiler cannot assume the values are invariant. (3) It is inconsistent with the intended interface: `src/model.h:109` already carries `extern float kv6_normals[256][3];`, i.e. the design expects one definition plus extern declarations, but the definition was placed in a header.
- Trigger/specific case: Add `#include "model_normals.h"` to any TU other than `src/model.c` (the sole current includer, `src/model.c:38`) and link — duplicate symbol. Mutability trigger: any out-of-bounds write elsewhere landing in this array.
- In-game/runtime effect: None in the current build (single includer verified by grep). Future build break on an innocent include; or, if corrupted at runtime, wrong/popping model lighting with no crash to localize it.
- Suggested fix: Keep the definition in exactly one `.c` file and make it const, updating both declarations together (changing only one side is a type mismatch):
  ```c
  /* model_normals.h */  extern const float kv6_normals[256][3];
  /* model.h:109    */  extern const float kv6_normals[256][3];
  /* model.c        */  const float kv6_normals[256][3] = { ...same literals... };
  ```
  Since grep shows only `model.c` reads the table, an equally valid smaller change is `static const float kv6_normals[256][3]` in this header and deleting the `extern` at `model.h:109`; prefer the extern form if other TUs are expected to use it.

## Suspected issues / needs runtime test
### [S2] Pole asymmetry: entry 255 is exact +Z, entry 0 has no exact -Z counterpart — Severity: Low (suspected); Category: data/spec conformance, shading discontinuity
- Location: line 25 (entry 0: `{0.08847, 0.00000, -0.99608}`) and line 110 (entry 255: `{0.00000, 0.00000, 1.00000}`).
- Evidence: Z steps by ~0.00784 from -0.99608 (entry 0) to 0.99608 (entry 254), then only 0.00392 to 1.00000 (entry 255); entry 254 is `{0.08782, 0.01074, 0.99608}`, near-mirror of entry 0, but entry 255 snaps to the pole while no entry equals `{0,0,-1}`.
- Why suspected: This looks like the canonical Voxlap/KV6 normal table (where 255 is conventionally the +Z pole), in which case it is correct-by-spec and must not be "fixed", since KV6 files in the wild encode indices against this exact table. If instead it is a locally generated table, the asymmetry means normals near -Z can never point straight down while +Z can, a small systematic lighting bias, and the 254->255 angular gap is about half the others.
- Trigger/effect: Any model voxel with normal index 255 vs 254/0; at most a subtle shading step, no crash.
- How to test: Diff this table against the reference KV6/Voxlap normal table; if identical, close as intended and add a provenance comment. Do not regenerate values without that check.

### [S3] Duplicated declaration and no C++ linkage guard — Severity: Low (suspected); Category: portability / declaration drift
- Location: line 24 vs `src/model.h:109` (`extern float kv6_normals[256][3];`); no `extern "C"` anywhere in lines 21-112.
- Evidence: The array type `[256][3]` is written independently in two headers with no shared constant or `_Static_assert` tying them together.
- Why suspected: (1) If dimensions are edited on only one side, a TU including only `model.h` can compile against a mismatched extern type and access is undefined behavior; `model.c` itself includes both headers (`src/model.h` via `model.c:36`, this header at `model.c:38`), so a mismatch visible in that TU should be diagnosed there. (2) If `model.h` is ever included from a C++ TU while the definition remains C-compiled, the mangled reference will not match the C symbol, causing a link error. Neither fires currently: an extension scan of `src/` found only `.c`/`.h` sources (plus one `.txt` and one `.md`), and this header has a single includer.
- How to test: `grep` build files for any C++ compilation of files including `model.h`/`model_normals.h`; try a scratch C++ TU including both headers and linking against `model.o`.
- Suggested fix: Single declaration site (see F1 fix, which removes the duplication), plus `#ifdef __cplusplus extern "C" { ... } #endif` wrappers if C++ inclusion is ever intended.

## Gameplay / physics / feel risks
No physics, collision, timing, or input code exists in this file, so no dt/tunneling/axis-sign gameplay risk originates here. The only feel-adjacent risks are visual: S2's possible pole shading step, and silent normal corruption via F1's mutability. Indexing is safe at both current sites (alpha mask, see verdict); garbage normals would require a future caller violating [0,255]. Note the axis convention is not documented in this file: both call sites remap table `(x,y,z)` to `(x,-z,y)` (`src/model.c:698`, `938-940`, consistently), so a future caller using raw table order would get wrongly-oriented lighting; that is a documentation gap here, not a bug in the data.

## Suggestions (not bugs)
1. Add a provenance/contract comment above line 24: source of the table (canonical KV6/Voxlap or generated, and by what formula), index domain [0,255] = KV6 normal byte, component order and the `(x,-z,y)` remap callers must apply. Benefit: prevents index/axis misuse and S2-style misuse and well-meaning "fixes" to canonical data. Risk/effort: none, comment only.
2. Suffix literals with `f` (e.g. `0.08847f`) or accept double-to-float narrowing explicitly. All 768 literals are currently `double` constants converted to `float`; values are exact enough that shading is unaffected, but `-Wconversion`/`-Wfloat-conversion` builds may flag the narrowing. Benefit: warning-clean builds. Risk: large mechanical diff; do it with a script and re-verify norms afterward.
3. Introduce a named bound, e.g. `#define KV6_NORMAL_COUNT 256`, used by both this definition and `model.h:109` (better: the single declaration in F1's fix). Note a `_Static_assert(sizeof(kv6_normals)/sizeof(kv6_normals[0]) == 256, ...)` on the current explicitly-sized `[256][3]` array is tautological about the initializer count and does not by itself tie the two declarations together; it only verifies the count if the definition is changed to unsized `[]`. Benefit: reduces the S3 drift class. Risk: trivial.
4. Add a tiny offline/unit check asserting 256 entries, unit norms within 1e-4, and monotonic z (the checks run for this audit). Benefit: catches a typo'd digit in future table edits, which eyeballing 768 numbers will not. Risk: negligible; keep it out of the hot path (load-time or test-only).
5. Cosmetic only: drop the leading blank line 1. No functional benefit; skip unless touching the file anyway. `#pragma once` is unnecessary — the existing guard is correct.

## Cross-file checks
- `src/model.c:38` — `#include "model_normals.h"`: sole includer in the tree (grep for `model_normals` returned one hit), which is why F1 does not currently break the link.
- `src/model.c:687,698` — `int a = alpha(voxel->color);` then `tesselator_set_normal(tess, kv6_normals[a][0] * 127, -kv6_normals[a][2] * 127, kv6_normals[a][1] * 127);` read site and axis remap.
- `src/common.h:151` — `#define alpha(col) (((col) >> 24) & 0xFF)`, so `a` at both read sites is in [0,255] regardless of the stored color word; index OOB is not reachable there.
- `src/model.c:929,938-940` — `int a = alpha(kv6->voxels[i].color);`, then same remap/scale written into an `int8_t normals[]` array (`model.c:912`); consistent with line 698.
- `src/model.h:109` — `extern float kv6_normals[256][3];` the intended extern interface (F1, S3).
- `src/model_normals.h:24` — the definition itself; grep for `kv6_normals` returned 6 hits total, all listed above.
- Arithmetic checks (scripted, this file only): entry count, norm min/max/mean, component range, duplicates, zero vectors, z monotonicity and step distribution — results in Block-by-block coverage.

## Coverage statement
Read all 112 lines (1-112) with line numbers, and script-verified every numeric literal on lines 24-110. Cross-file verification was limited to grep hits with small context for `kv6_normals`, `model_normals`, and `alpha` under `src/`; no other file was read in full. The range of index `a` is verified via the alpha mask above. Not verified: the KV6 loader packing that places the normal index in the color alpha byte, conformance of the table to the external KV6/Voxlap reference (S2), whether any C++ TU or build rule outside `src/` includes these headers (S3), and runtime shading behavior. No claim is made about callers beyond the grep hits listed.

## Verification pass 1
- Source lines re-read: 112; findings checked: 4 (F1, S1, S2, S3; plus 5 suggestions and scripted re-parse of all 768 literals / 256 entries confirming norms 0.999994-1.000006, no duplicates/zero/out-of-range, strictly monotonic z).
- Corrections: (1) removed S1 and updated verdict/gameplay/suggestion-1/cross-file/coverage references to it; (2) coverage row for line 24: initializer begins on line 25, not line 24; (3) qualified S3 (model.c includes both headers so a visible dimension mismatch should be diagnosed there; no .cpp/.cc/.cxx sources under src/); (4) suggestion 2 warning flag corrected to -Wconversion/-Wfloat-conversion (not -Wdouble-promotion); (5) suggestion 3: sizeof _Static_assert on explicitly-sized [256][3] is tautological re initializer count and does not tie declarations together.
- False positives removed/downgraded: S1 removed — a=alpha(...color) at model.c:687,929 with alpha masking &0xFF at common.h:151 proves a in [0,255] at both read sites, so the suspected OOB read is unreachable there (documentation of the contract remains suggestion 1).
- Missed findings added: none.
- Coverage fixes: line-24 row wording only; table already tiled 1-112 contiguously with correct entry ranges (25-66 = entries 0-125, 67-109 = 126-254, 110 = 255).
- Remaining unverified: S2 external KV6/Voxlap canonical-table conformance; S3 build rules / C++ inclusion outside src/; KV6 loader packing of normal index into alpha byte; runtime shading.
