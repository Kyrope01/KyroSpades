# Audit: src/texture.h
- Lines/bytes: 132 lines, 5371 bytes. Role: public texture API — `struct texture`, ~45 mutable global texture objects, custom-block atlas/normal-map state, flag-atlas lookup, and create/delete/filter/draw declarations. No implementation, types beyond the struct, or ownership/range documentation.
- Overall risk verdict: **Medium.** The header itself cannot crash, but several contracts are dangerously under-specified or actively misleading (pixel ownership, fixed-size gradient buffer, unchecked index ranges, normal-map release destroying the custom atlas), so correct use depends on reading `texture.c`. No Critical/High confirmed in this file.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-19 | License header | GPL notice | OK |
| 20-25 | Include guard, includes | `TEXTURE_H`; `stdbool.h`, `stdint.h` (both actually needed) | S4 |
| 26-34 | `struct texture` | `int width,height; unsigned int texture_id; unsigned char* pixels;` | F2, F8, S2 |
| 35-45 | Core externs | splash/minimap/gradient/dummy/health/block/blocks globals | F6, F8 |
| 46-69 | Custom blocks + normal map | `CUSTOM_BLOCK_TILE 16`, custom/normal textures, `loaded`/`ready` ints, load/atlas/tile/grid/prepare/release decls | F1, F8, S1, S3 |
| 70-83 | Weapon/zoom/misc externs | grenade/ammo/color-selection/zoom/white/target/indicator | F6, F8 |
| 84-104 | Player/object/UI externs | player/medical/intel/command/tracer, UI icons/joystick | F6, F8 |
| 105-109 | Weather/particle externs | rain1-3, particle_anim | F6, F8 |
| 110-116 | Filter macros + flag API | `NEAREST 0/LINEAR 1/WRAP_CLAMP 2`; `texture_flag_index/offset` | F4, F5 |
| 117-131 | General API | filter/init/create/create_buffer/delete/draw×6/resize_pow2/block_color/gradient_fog | F2-F7 |
| 132-132 | `#endif` | Closes guard | OK |

## Confirmed bugs
### [F1] `texture_blocks_release_normal_map` undisclosed destruction of custom atlas — Severity: Medium; Category: misleading contract / feature silently stops working; Location: lines 66-69
Evidence: comment says only "Generated terrain normal map… idempotent and support changing the lighting setting at runtime" above `void texture_blocks_release_normal_map(void);`
Why wrong: implementation (`texture.c:935-948`) also `free(g_custom_lut)`, `texture_delete(&texture_blocks_custom)`, and clears `texture_blocks_custom_loaded`. Nothing in the name/comment warns of this, and there is no documented way to restore custom textures afterwards (`texture_blocks_prepare_normal_map` does not reload them).
Trigger/effect: toggling the lighting setting off at runtime (caller `hud.c:8264`) permanently reverts textured blocks to the built-in atlas until restart/reload — a silent visual regression users will read as "custom textures broke".
Suggested fix: split into `texture_blocks_release_normal_map()` (normal map only) and `texture_blocks_release_custom()`; or rename/document loudly and have prepare-path reload custom blocks if they were loaded.

### [F2] Pixel-buffer ownership transfer completely undocumented — Severity: Medium; Category: memory / invalid-free & leak hazard; Location: lines 27-34, 119-121
Evidence: `unsigned char* pixels;` … `int texture_create_buffer(struct texture* t, int width, int height, unsigned char* buff, int new); void texture_delete(struct texture* t);` — no ownership, format, stride, or initialisation notes anywhere.
Why wrong: implementation assigns `t->pixels = buff` (`texture.c:200`) and `texture_delete` unconditionally `free(t->pixels)` (`texture.c:214-215`). So `buff` must be heap-owned, RGBA8, tightly packed `width*height*4` (GL upload at `texture.c:204`), and `t` must be zero-initialised/deleted before reuse — none stated. Existing callers already pass non-heap storage, e.g. `texture_create_buffer(&texture_dummy, 1, 1, (unsigned char[]){0,0,0,0}, 1)` (`texture.c:1132`): deleting that texture is an invalid free. Re-creating into a live texture likewise leaks the old `pixels`/GL name, and `texture_delete` on an uninitialised local frees a wild pointer.
Trigger/effect: any future cleanup path deleting dummy/static-buffer textures, or reuse without delete → crash or leak.
Suggested fix: document "takes ownership of malloc'd RGBA8 buff; t must be zeroed or deleted; texture_delete frees pixels" in the header; better, copy `buff` inside `texture_create_buffer` or add a `pixels_owned` flag.

### [F3] `texture_gradient_fog` writes a fixed 512×512 with no size in the API — Severity: Medium; Category: buffer overflow by contract; Location: line 130
Evidence: `void texture_gradient_fog(unsigned int* gradient);`
Why wrong: implementation hard-codes `int size = 512;` and writes `gradient[x + y*size]` for all 262144 entries (`texture.c:547-554`), with no NULL check. The header exports no `512` constant, so a caller sizing the buffer from the header alone cannot know the requirement; an undersized buffer is a silent heap overflow.
Trigger/effect: any new caller allocating e.g. 256×256 (matching `texture_gradient`'s apparent role) corrupts memory.
Suggested fix: `#define TEXTURE_GRADIENT_SIZE 512` in the header and/or `void texture_gradient_fog(unsigned int* gradient, int size);` with a documented minimum.

### [F4] Undocumented valid ranges / nullability; implementations index unchecked — Severity: Medium; Category: OOB read / null deref; Location: lines 115-116, 117-129
Evidence: `int texture_flag_index(const char* country); void texture_flag_offset(int index, float* u, float* v);` … `unsigned int texture_block_color(int x, int y);` — no ranges, sentinel, or NULL rules stated.
Why wrong: `texture_flag_index` returns `-1` for unknown country (`texture.c:128`, undocumented sentinel that callers add to an ID base, `hud.c:7256`); `texture_flag_offset` only checks `index >= 0` (`texture.c:132`), so a large index yields UVs far outside the flag atlas, and NULL `u`/`v` dereferences. `texture_block_color` indexes `base[3][8]` by `y` unchecked (`texture.c:532-538`): `y` outside 0..7 is an OOB stack read, negative `x` produces garbage colours. Nullability is inconsistent: `texture_filter` NULL-checks (`texture.c:142`) but draw/delete/create dereference `t` directly (`texture.c:213,275,324`), with no hint in the header which is which. Draw geometry (`x,y,w,h,angle,u,v,us,vs`, lines 122-127) likewise has no origin/units/sign/NaN rules.
Trigger/effect: server-supplied country/icon data or UI-grid maths producing an out-of-range index/coordinate → wrong flag/colour, OOB read, or crash.
Suggested fix: document `index ∈ [-1, flag_count)`, `x ∈ [0,7], y ∈ [0,7]` (verify exact x range), non-NULL requirements; clamp inside `texture_flag_offset`/`texture_block_color` as defence in depth.

### [F5] Filter and wrap conflated in one untyped int; invalid values silently ignored — Severity: Low; Category: API design / GL state; Location: lines 111-113, 117
Evidence: `#define TEXTURE_FILTER_NEAREST 0` / `TEXTURE_FILTER_LINEAR 1` / `TEXTURE_WRAP_CLAMP 2`, `void texture_filter(struct texture* t, int filter);`
Why wrong: filter and wrap are orthogonal but share one parameter, so they cannot be combined (`LINEAR|WRAP_CLAMP == 3`); callers must call twice (`hud.c:2138-2139`). Implementation `switch` has no `default` (`texture.c:144-157`), so any other value silently does nothing except bind then unbind texture 0 — clobbering the caller's previous GL binding, a side effect the header never mentions. `NEAREST == 0` also makes a zeroed/default variable silently valid.
Trigger/effect: combined-flag or typo'd call → texture keeps repeat wrapping/nearest filtering (edge bleeding, shimmering) with no diagnostic.
Suggested fix: separate `texture_set_filter`/`texture_set_wrap` with enums, or bit flags (`1<<0, 1<<1, 1<<2`) handled independently; log on unknown values; document binding side effect.

### [F6] Return-value semantics undocumented and partly misleading — Severity: Low; Category: ignored errors; Location: lines 57, 68, 118-120
Evidence: `void texture_load_custom_blocks(void); void texture_init(void); int texture_create(...); int texture_create_buffer(...);`
Why wrong: header never says `texture_create` returns 1/0 (not an error code); most of its ~40 call sites ignore it, so missing optional PNGs silently leave `texture_id == 0` textures that later bind the default texture. `texture_create_buffer` always `return 1` (`texture.c:210`) even for invalid dimensions/GL failure, so checking it gives false confidence. `texture_init`/`texture_load_custom_blocks` return `void`, forcing callers to poll the mutable globals (F8) to learn partial failure. `bool texture_blocks_prepare_normal_map` (line 68) is the one sane signature, but both callers ignore it.
Trigger/effect: missing/corrupt asset → invisible UI/world elements, no caller-visible signal.
Suggested fix: document 1=success/0=failure, make `texture_create_buffer` actually fail on bad dims/GL error, return a status/count from init/load.

### [F7] Non-const filename, C++ keyword parameter, no `extern "C"` — Severity: Low; Category: portability / const-correctness; Location: lines 119-120
Evidence: `int texture_create(struct texture* t, char* filename); int texture_create_buffer(..., int new);`
Why wrong: callers pass string literals (`texture.c:962` etc.) and one must cast away const (`skins.c:310: (char*)default_png`); the API thus advertises it may modify the filename. Parameter name `new` is a C++ keyword and there are no `extern "C"` guards, so including this header from any C++ TU fails to compile / link. `int new` also hides that it is a boolean "generate a fresh GL name vs reuse existing" switch — passing 0 on a zeroed texture uploads into texture 0.
Trigger/effect: no effect in the current all-C build; blocks C++ tooling/tests and invites const-cast UB if the callee ever writes through `filename`.
Suggested fix: `const char* filename`, rename `new` → `create_new` (type `bool`), add `extern "C"` guards.

### [F8] Mutable global state can desync from reality — Severity: Low; Category: state integrity; Location: lines 36-109, 52-55, 60
Evidence: ~45 `extern struct texture …;` plus `extern int texture_blocks_custom_loaded; extern int texture_blocks_normal_map_ready;` and `struct texture* texture_blocks_atlas(void);` returning a mutable pointer to a global.
Why wrong: any TU can assign `texture_blocks_custom_loaded = 1`, free a global's `pixels`, or `texture_delete(texture_blocks_atlas())`, desynchronising flags/LUT/grid from the actual GL objects; the `int` flags invite non-boolean values. Header also never states preconditions that make the globals safe: GL context current, main thread only, `texture_init()` before use (before it, all are zero: binding/drawing texture 0).
Trigger/effect: latent — a stray write turns F1/S1-style paths into use-after-free or wrong-atlas rendering.
Suggested fix: make flags `bool` and ideally accessor-only (`texture_blocks_custom_is_loaded()`), return `const struct texture*` from atlas, document init/thread/GL-context requirements.

## Suspected issues / needs runtime test
### [S1] `texture_blocks_custom_grid()` 0-sentinel → division by zero — Severity: Medium (suspected); Category: div-by-zero; Location: lines 64-65
Evidence: comment "Tiles per row/column in the custom atlas (square grid)" with no "only meaningful when loaded" caveat (unlike `texture_blocks_custom_tile`, lines 61-63). Implementation returns `g_custom_grid`, initialised 0 (`texture.c:64,860-862`); caller computes `1.0F / (float)(grid * CUSTOM_BLOCK_TILE)` (`chunk.c:1341-1342`).
Why suspected: the guard around `chunk.c:1340-1342` was outside the consulted snippet; if it checks `texture_blocks_custom_loaded`, this is safe today but one refactor away from `inf` UVs (float div-by-zero, not a crash — smeared/NaN terrain UVs). Note F1 makes loaded/grid/LUT desync plausible.
How to test: grep/read the full guard in `chunk.c` around 1330-1350; runtime: toggle lighting (F1) then force chunk rebuild and inspect UVs.

### [S2] Signed `width`/`height` + unvalidated `texture_create_buffer` dimensions — Severity: Medium (suspected); Category: overflow / untrusted input; Location: lines 28, 120
Evidence: `int width, height;` and `int texture_create_buffer(struct texture* t, int width, int height, …)`.
Why suspected: `texture_create` validates decoded dims (`texture.c:171`: non-zero, `<= INT_MAX`), but `texture_create_buffer` does not — it stores and passes them to `texture_resize_pow2`/`glTexImage2D` (`texture.c:198-204`). A caller casts externally-supplied dims: `texture_create_buffer(&current->image, (int)width, (int)height, buffer, 1)` (`hud.c:6462`, server-list/news imagery). Width > `INT_MAX` wraps negative; zero/negative dims reach GL/resize logic with unknown behaviour. Whether the hud path pre-validates was not verified.
How to test: feed the news/server image path a header claiming huge/zero dimensions; check for GL errors, huge allocation, or crash. Fix regardless: validate `width>0 && height>0` in `texture_create_buffer` and document it.

### [S3] Reload/idempotency of `texture_init` / `texture_load_custom_blocks` unstated — Severity: Low (suspected); Category: leak / stale state; Location: lines 57, 118
Evidence: plain `void` declarations, no "call once" note (contrast lines 66-67, which explicitly promise idempotency for the normal map).
Why suspected: second calls would re-run `texture_create` into live globals (leaking prior `pixels`/GL names per F2) and rebuild the custom atlas/LUT over existing state; only one call site each was found (`texture.c:1136`, init caller not checked), so this may be unreachable today.
How to test: call each twice under ASan/LeakSanitizer with GL object counting. Fix: document call-once or make them delete-before-reload.

### [S4] Generic include guard and `GLuint` assumption — Severity: Low (suspected); Category: portability; Location: lines 21-22, 29-32
Evidence: `#ifndef TEXTURE_H` and comment "`unsigned int` is GLuint in every header this project builds against".
Why suspected: `TEXTURE_H` is a name another library/header could plausibly define first, silently emptying this header (confusing downstream errors, not silent misbehaviour). The `GLuint` assumption holds for Khronos headers in practice. Neither observed in-tree.
How to test: compile a TU including a dummy `#define TEXTURE_H` header first; static-assert `sizeof(unsigned int)==sizeof(GLuint)` where GL headers are available. Fix: project-prefixed guard, e.g. `KYROSPADES_TEXTURE_H`.

## Gameplay / physics / feel risks
No physics/dt/collision surface in this header. Visual/feel risks only, cross-referenced: custom block textures silently reverting after a lighting toggle (F1); wrap/filter mistakes causing edge bleeding or shimmering on UI/atlas textures (F5); missing optional textures rendering as blank/default-texture quads with no signal (F6); wrong flag/colour from out-of-range indices (F4); possible smeared terrain UVs if grid is 0 (S1). NaN/Inf or negative draw sizes (lines 122-127) are undocumented — expected GL clipping/flipping rather than crashes, not separately counted.

## Suggestions (not bugs)
- Add a header comment block stating the global contract once: RGBA8 tightly-packed pixels, ownership (F2), GL-context/main-thread/init-first (F8), coordinate convention for draw calls (origin, y direction — implementation uses `y-h`, i.e. top-left origin), and angle units (radians).
- Replace macro constants with enums (`enum texture_filter`, `enum texture_wrap`) for type checking; keep macro aliases if churn is a concern. Low effort, catches F5 at compile time.
- `#ifndef CUSTOM_BLOCK_TILE` guard or make it an `enum` constant so build flags cannot silently redefine tile size inconsistently across TUs (line 51). Benefit: ODR-style mismatch prevention; trivial effort.
- Consider `const struct texture*` parameters for draw/filter functions that do not mutate the struct, documenting that only GL state changes. Low effort, clarifies F4/F8.
- Group the ~45 externs with brief per-group comments (which are required vs optional, which are set by `texture_init` vs lazily) to support F6 fixes. Documentation only.

## Cross-file checks
One batched grep over `src/` (definitions/call sites, ≤14 hits per symbol) plus definition heads in `texture.c`:
- `texture.c:125-159` flag index/offset, filter switch — F4, F5.
- `texture.c:161-222` create/create_buffer/delete bodies — F2, F6, S2.
- `texture.c:267-330,442-464,532-555` draw/resize/block_color/gradient_fog — F3, F4.
- `texture.c:663,856-862,872-885,935-959,961-983,1121-1139` custom load/atlas/grid/normal-map/release/tile/init — F1, F6, S1, S3.
- Callers: `hud.c:2137-2162,6276-6281,6462-6470,7256,8262-8264`, `chunk.c:376,1340-1348`, `main.c:1854,2360`, `skins.c:307-313`, `muzzleflash.c:233-235` — F1, F2, F4-F7, S1, S2.
No other file was read in full; caller-side guards outside these snippets were not verified (hence S1/S2 suspected).

## Coverage statement
Read all of `src/texture.h`, lines 1-132 (132 lines, 5371 bytes), in one numbered dump; block table tiles 1-132 contiguously with no gaps. Cross-file evidence is limited to the grep snippets listed above — `texture.c` (1140 lines) was not audited here and its internal bugs belong to that file's report; findings above are charged to this header only where its declarations/comments create or hide the hazard. Not verified: full caller guards in `chunk.c`/`hud.c`, build system language mix (C++ inclusion), runtime GL behaviour, and whether any path deletes static-buffer textures.
