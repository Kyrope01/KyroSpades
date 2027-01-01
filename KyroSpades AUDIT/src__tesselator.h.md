# Audit: src/tesselator.h
- Lines/bytes: 86 / 3457. Role: interface for CPU quad-builder used by chunk/model/particle/water rendering — vertex/cube-face enums, exposed `struct tesselator` buffers/state, lifecycle/draw/upload/add prototypes. No bodies; risk is API contracts/state/types across ~16 including TUs. Overall: **Medium latent** — no bug in header code itself, sampled callers consistent, but misuse (wrong vertex type, UV on non-UV tessellator, sticky explicit normal) silently corrupts/crashes, and lengths/units/ownership are undocumented.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-19 | License | GPL/KyroSpades notice | OK |
| 20-32 | Guard/includes/mode | `TESSELATOR_H`, `<stdint.h>`, `"glx.h"`, `TESSELATE_TRIANGLES` if `OPENGL_ES/CORE` else `TESSELATE_QUADS` | S3, Sug.4 |
| 33-37 | `tesselator_vertex_type` | `VERTEX_INT/FLOAT`, no sentinel | F3,S2 |
| 38-54 | `struct tesselator` | Public buffers, `quad_count/space`, `has_normal/has_texcoord/normal_explicit`, `color`, `normal[3]`, `vertex_type`; derived-vs-explicit comment | F1,F2,F5,S1,S6 |
| 55-63 | `tesselator_cube_face` | Six ±X/Y/Z faces, no count | S2,Sug.5 |
| 64-77 | Lifecycle/generic adds | `create/clear/free/draw/glx/set_*`, `addi/addf/*_simple/*_uv` | F2,F3,F4,S1,S5 |
| 78-84 | Cube-face adds | `addi_cube_face(_adv)`, `addf_cube_face(_uv)` | F5,S4 |
| 85-86 | `#endif` | Closes guard | OK |

## Confirmed bugs
### [F1] Explicit-normal mode sticky, no return to derived — Severity: Medium; Category: state/lighting
- Location: 46-52,65-77. Evidence: `int normal_explicit;` "When false, addi/addf derive a flat face normal... Explicit KV6 normals still use tesselator_set_normal()." Cross-check: `tesselator.c:48` clears it only in create, `:290` sets it, `clear:90-91` only zeroes `quad_count`.
- Why/trigger: after one `set_normal()`, all later `*_simple/*_uv` quads reuse that normal through `clear()`; no unset API (unlike `color`, re-settable). Reusing a `has_normal` tessellator for a second mesh/frame expecting derived normals silently mis-lights everything; geometry stays correct, so hard to spot.
- Fix: reset `normal_explicit=0` in `clear()` or add `tesselator_use_derived_normal()`; document semantics.

### [F2] UV precondition/mixing unenforced — Severity: Medium; Category: crash/uninitialized (latent)
- Location: 43,47,65,74-77. Evidence: `float* texcoords; int has_texcoord;` both `addf_simple` and `addf_uv` callable on any tessellator.
- Why/trigger: texcoords allocated only `if(has_texcoord)` (`tesselator.c:57,76`) but `*_uv` memcpys unconditionally (`:471,478,513,520`) → NULL write on `has_texcoord=0`. Conversely non-UV quads in a `has_texcoord=1` tessellator leave texcoords uninitialized while draw keys off `texcoords!=NULL` (`:160`) → garbage UVs. Header states neither precondition; sampled callers keep separate tessellators (muzzleflash cube/smoke), so latent.
- Fix: real check in `*_uv`, default-fill UVs in non-UV adds when `has_texcoord`, document precondition.

### [F3] Int/float mismatch only assert-checked — Severity: Medium; Category: type safety (latent)
- Location: 34-37,40,53,72-84. Evidence: one struct, `void* vertices`, serves `addi(int16_t*)` and `addf(float*)`.
- Why/trigger: only guard is `assert(vertex_type==...)` (`tesselator.c:397,421,454,496`), gone under `NDEBUG`; release mismatch writes 24 vs 48 B/quad at wrong stride → holes/garbage, desynced colors/normals. `VERTEX_INT` misnomer (storage is int16/GL_SHORT). Plausible when changing a create type (chunk/model `VERTEX_INT` vs particles/water `VERTEX_FLOAT`).
- Fix: non-assert early return on mismatch; rename/alias `VERTEX_SHORT`.

### [F4] Array lengths/nullability/const unspecified — Severity: Low; Category: contract/OOB read
- Location: 72-77. Evidence: `tesselator_addi(t,int16_t* coords,uint32_t* colors,int8_t* normals)` — no lengths in file.
- Why/trigger: required counts (coords 12, colors 4, normals 12, uvs 8) and NULL rules (`normals==NULL` special-cased `tesselator.c:400,424`; colors unstated) live only in implementation. Passing one vertex/single color/NULL colors → OOB read baked into mesh. Non-const inputs permit mutation and aliasing `t`'s buffers, which growth-realloc may free before memcpy (UAF).
- Fix: document counts+NULL rules; `const` inputs, ideally `coords[static 12]` annotations.

### [F5] Units/packing/origin/winding undocumented — Severity: Low; Category: visual
- Location: 51-52,70-71,78-84. Evidence: `uint32_t color; int8_t normal[3]; addf_cube_face(t,face,x,y,z,sz)`, no comments.
- Why/trigger: normals are 127-scaled (model:698 `*127`, water:1199 `127` — passing unit `1` gives near-zero normal/black lighting); color byte packing/endianness unstated (callers rely on external `rgba()`); cube `x,y,z` is min-corner not center (particle passes `p-half`); winding unstated.
- Fix: comment block covering normal scale, color packing, min-corner origin, winding.

## Suspected issues / needs runtime test
### [S1] Lifecycle preconditions unspecified — Severity: Low (suspected)
- 65-67 all `void`: no zeroed/freed-first, free-idempotence, default-color, or alloc-failure signal. Create overwrites pointers (`tesselator.c:52-82`) so create-on-live leaks; same static created twice (muzzleflash:455,733) with intervening free unverified by grep. Test: audit create sites; MSan create→`add_simple` without `set_color`; ASan double-free.
### [S2] Invalid enums silently no-op — Severity: Low (suspected)
- 34-37,56-63. Callers cast ints `(enum tesselator_cube_face)f` (duststorm:601,muzzleflash:275,sky:191,snowstorm:535); switches `tesselator.c:531-610` show no `default`, so out-of-range face likely adds nothing; invalid `vertex_type` handling undocumented, no sentinel to validate. Test: face `6/-1`, type `2`; check `quad_count`.
### [S3] `TESSELATE_*` both-defined/stale — Severity: Low (suspected)
- 21-32 defines without `#undef`. Macro/`OPENGL_*` from flags/PCH could define both; `tesselator.c` independent `#ifdef`s (20 uses, only consumer) would double-allocate, 4-vs-6 stride confusion. Guard freezes choice at first include. Test: build ES/core with `-DTESSELATE_QUADS`; fix `#undef`/`#error` both.
### [S4] Narrow types/degenerate sizes — Severity: Low (suspected)
- 71,78-84. `x+sx` etc. truncated to `int16_t` (`tesselator.c:532-550`) wraps near ±32767 (unreachable at 512-wide maps); unclamped normal `>127` wraps to `int8_t`. `sz<=0`/NaN/Inf accepted: negative flips winding (culled/invisible), NaN poisons quad. No ranges stated. Test: x=32760,sx=16; `sz=-1/0/NaN` with culling.
### [S5] `tesselator_glx` matching contract unstated — Severity: Low (suspected)
- 69: must display-list flags match tessellator? Upload writes `x->has_normal` (`tesselator.c:254`), no `has_texcoord` write visible; chunk keys textured path off `display_list.has_texcoord` (chunk.c:373), so mismatch may misclassify. Test: texcoord tessellator → non-texcoord list, inspect flags/draw.
### [S6] Public mutable struct, no thread note — Severity: Low (suspected)
- 39-54: callers read `quad_count/has_normal` directly (bloodmarks,chunk:1525,particle), but any TU can write `quad_count>quad_space`, swap type, free buffers → OOB/double-free. No one-owner/not-thread-safe statement (chunk meshing is parallel candidate; sampled code gives each result its own). Test: review chunk worker ownership.

## Gameplay / physics / feel risks
No physics/input/timing — N/A directly. Visual only: F1 mis-lighting, F5/S4 offset/invisible faces, F2 garbage-UV flicker. No dt dependence from this header.

## Suggestions (not bugs)
1. `const`+length annotations on adds (F4) — compile-time catch, low effort.
2. One lifecycle comment: create-on-zeroed/freed, clear retains capacity/what it resets, free postconditions, defaults (S1/F1) — near-zero cost.
3. `bool` for `has_*/normal_explicit/with_color` (glx.h already `bool`) — canonical values, small churn.
4. Forward-declare `struct glx_displaylist;` vs including all `glx.h` for one pointer (69; aabb.c includes header, no visible use) — verify `OPENGL_*` origin first.
5. `CUBE_FACE_COUNT/VERTEX_TYPE_COUNT` sentinels (S2) — stop raw int casts.
6. Pack struct (flag bytes beside `normal[3]`; ~64B LP64 now) only with Sug.3 — negligible benefit; add `extern "C"` guards if C++ inclusion ever expected.

## Cross-file checks
- `tesselator.c` grep lines only: state :39-91,282-290 (F1/S1); texcoord alloc/UV memcpy :57-82,453-525 (F2); asserts :397,421,454,496 (F3); NULL normals :400,424 (F4); cube switches :528-610 (S2/S4); glx :251-280 (S5); `TESSELATE_*` only here (S3).
- Callers grep: create types chunk/model/map vs particle/water/muzzleflash (F3); separate UV tessellators muzzleflash:455-456,particle:76-79 (F2); normal scale model:698,water:1199, min-corner particle:290-292 (F5); casts (S2); `quad_count` reads (S6); repeat create muzzleflash:455,733 (S1). No other file read whole.

## Coverage statement
Read all 86 lines/3457 bytes numbered; table tiles 1-86, no gaps. Cross-file = grep hits above; `tesselator.c`/caller bodies not read whole, so unseen-line claims (free NULLing, default color, malloc failure, switch defaults, glx texcoord flag) are suspected. Build combos (`OPENGL_ES/CORE`,`NDEBUG`) and GL runtime untested.
