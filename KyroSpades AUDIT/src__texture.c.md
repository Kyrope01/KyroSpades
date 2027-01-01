# Audit: src/texture.c
- Lines/bytes: 1140 lines, 52055 bytes. Role: owns all global `struct texture` instances, PNG loading via lodepng, pow2/NPOT resampling, immediate-mode/programmable 2D quad drawing, flag atlas indexing, generated gradient/colour-picker/minimap/dummy textures, user custom-block atlas + colour LUT, generated terrain normal map, and `texture_init()` asset loading/particle-sheet preprocessing.
- Overall risk verdict: **Medium.** No remotely-triggerable memory bug was confirmed (inputs are local assets/user-dropped PNGs), but there are real latent UAF/invalid-free hazards from ambiguous pixel-buffer ownership, destructive deletion of user files, unbounded custom-texture memory/startup cost, and a lighting-toggle path that permanently destroys the custom atlas. Several smaller API bounds/state bugs can produce black/wrong UI rather than crashes.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-40 | License, includes, headers | System + project headers, lodepng | OK; unused includes (Suggestions) |
| 41-104 | Global textures, custom LUT state | All shared texture objects, LUT globals | F1, F7 (lifecycle) |
| 105-139 | `texture_flags`, `texture_flag_cmp/index/offset` | Sorted 251-country table, bsearch, atlas UV | F9; table verified sorted, 251 entries |
| 141-159 | `texture_filter` | Nearest/linear/clamp on bound texture | F11 (binding clobber); null/id guard good |
| 161-193 | `texture_create` | Load file, lodepng decode32, resize, GL upload | F4, F8, S4 |
| 195-222 | `texture_create_buffer`, `texture_delete` | Upload caller buffer; free pixels + GL id | F1-F4 |
| 224-265 | `texture_emit_rotated`, programmable emit | Rotation macro; streaming VBO quad via default shader | F11, S2, S3; perf Suggestions |
| 267-307 | `texture_draw_sector` | Textured sub-rect quad, programmable + fixed paths | F11, S3 |
| 309-342 | `texture_draw`, `texture_draw_shadow` | Full-texture quad; black offset copies + main | F11, F14 |
| 344-372 | `texture_draw_rotated` | Rotated textured quad | F11 |
| 374-440 | `texture_draw_empty(_rotated)` | Untextured-colour quads | F11, S3 |
| 442-530 | `texture_resize_pow2` | NPOT check, cap, bilinear resample to pow2 | F2, F3, F15, S8 |
| 532-555 | `texture_block_color`, `texture_gradient_fog` | 8x8 palette formula; 512x512 radial gradient | F10 |
| 557-606 | BG collect + `texture_get_random_bg` | List `png/bg/*.png`, pick random, fallback path | F13 |
| 608-661 | Custom collect, `custom_tex`, next_pow2, remove helper | `.png/.PNG` scan; desktop file deletion | F5, F6 |
| 663-854 | `texture_load_custom_blocks` | Decode/validate/average, atlas pack, upload, LUT build | F5, F6, S4, S5 |
| 856-862 | `texture_blocks_atlas/grid` | Custom-or-default selector | F7 (stale grid after release) |
| 864-933 | Luminance + `texture_blocks_prepare_normal_map` | Sobel-like normal/height map from atlas | S2; state restore mostly good |
| 935-959 | `texture_blocks_release_normal_map`, `texture_blocks_custom_tile` | Free LUT/custom/normal; LUT lookup | F7 |
| 961-1022 | `texture_init` asset loads | Splash/HUD/weapon/UI/touch/rain textures | F8 |
| 1024-1106 | Particle sheet preprocessing | Border flood-fill white key, brightness rescale, re-upload | F12 |
| 1108-1140 | Generated textures + custom/normal init | Colour picker, minimap, gradient, dummy, custom load | F1, S1 |

## Confirmed bugs
### [F1] Generated textures keep dangling `pixels` pointers (stack / compound literal) — Severity: Medium; Category: UAF / invalid-free (latent)
- Location: 195-201, 1108-1121, 1132.
- Evidence: `t->pixels = buff;` … `unsigned int pixels[64*64]; … texture_create_buffer(&texture_color_selection, 64, 64, (unsigned char*)pixels, 1);` and `texture_create_buffer(&texture_dummy, 1, 1, (unsigned char[]){0,0,0,0}, 1);`
- Why wrong: `texture_create_buffer` stores the caller pointer without copying (resize early-returns for these pow2/NPOT-fitting sizes, 462-464), so after `texture_init` returns, `texture_color_selection.pixels` points into a dead stack frame and `texture_dummy.pixels` into a dead compound literal. The struct publicly exposes `pixels` (texture.h:33) and `texture_delete` frees it (214-215); `texture_resize_pow2` would also `free(t->pixels)` (528).
- Trigger: any future/existing code reading `texture_dummy.pixels`, or `texture_delete(&texture_color_selection)`, or re-resizing either. Current grep shows consumers only bind `texture_id` (model.c:787, hud.c:3771), so latent today.
- Effect: UAF read or invalid-free crash (heap corruption) from an innocent-looking cleanup/reload.
- Suggested fix: make ownership explicit — copy in `texture_create_buffer`, or add `texture_create_buffer_borrowed` that sets `pixels=NULL` after upload; simplest: `static unsigned int pixels[...]` / static dummy array, and document that `pixels` is owned iff non-NULL.

### [F2] `texture_create_buffer` defeats the GL size cap, validates nothing, always returns 1 — Severity: Medium; Category: logic / GL error ignored
- Location: 195-211, esp. 201; 449-451.
- Evidence: `texture_resize_pow2(t, max(width, height));` and in resize `max_size = max(max_size, min_size);`
- Why wrong: passing the larger dimension as `min_size` raises the cap to at least the image size, so an image larger than `GL_MAX_TEXTURE_SIZE` is never downscaled; `glTexImage2D` then fails (GL_INVALID_VALUE / incomplete texture) yet the function returns 1 and callers mark features ready (e.g. normal map 926-931). Width/height `<=0`, NULL `t`, `new==0` with `texture_id==0`, and undersized `buff` are likewise unchecked (negative size to GL, or resize OOB per F3). External callers pass decoded image sizes (hud.c:6462), so oversized images are reachable.
- Trigger: normal-map/custom atlas or HUD image exceeding device max texture size (common on mobile: 4096/8192).
- Effect: black/incomplete texture, feature reported ready/loaded, no log.
- Suggested fix: pass `min_size=0` (or a true minimum), validate `t && width>0 && height>0`, check `glGetError()` after upload, return 0 on failure and propagate.

### [F3] `texture_resize_pow2` OOB read for non-positive dimensions; NULL deref — Severity: Medium; Category: memory / edge case
- Location: 442-444, 502-510.
- Evidence: `if(!t->pixels) return;` (no `!t`); `int px0=(int)px, py0=(int)py; if(px0 > t->width-1) px0=t->width-1;` (upper clamp only).
- Why wrong: with `width<=0` or `height<=0` and non-NULL pixels (reachable via unvalidated `texture_create_buffer`, F2), `px/py` go negative or clamp to `-1`; `px1=min(px0+1,width-1)` can stay negative, so `((unsigned int*)t->pixels)[px0+py0*t->width]` reads before the buffer. `w/h` also become 1, so it happily "resizes" garbage.
- Trigger: `texture_create_buffer(&t, 0, 64, buf, 1)` on a no-NPOT backend, or direct `texture_resize_pow2` on a zeroed-but-pixels-set struct.
- Effect: heap OOB read, possible crash; corrupted texture.
- Suggested fix: `if(!t || !t->pixels || t->width<1 || t->height<1) return;` and clamp `px0/py0` to `[0, dim-1]` on both sides.

### [F4] Create/delete lifecycle: leaks on reuse, `texture_delete(NULL)` crash, frees assumed-owned pixels — Severity: Medium; Category: memory / API contract
- Location: 161-193, 195-200, 213-222.
- Evidence: `lodepng_decode32(&t->pixels, …)` and `glGenTextures(1,&t->texture_id)` overwrite without freeing prior values; `void texture_delete(struct texture* t){ if(t->pixels) free(t->pixels); …}`.
- Why wrong: re-creating into a live texture (reload, second `texture_init`, second custom load at 803-806) leaks the old CPU buffer and GL name. `texture_delete` lacks the NULL guard `texture_filter` has (142). It also frees `pixels` unconditionally, which is invalid for borrowed buffers (F1) and for hud/muzzleflash-style static buffers passed to `texture_create_buffer` (hud.c:2137-2143, muzzleflash.c:233) if ever deleted. Double-delete of the *same* struct is safe (fields zeroed), but a copied struct double-frees.
- Trigger: texture reload/context-recreation path, or cleanup of a generated texture.
- Effect: slow leak per reload; invalid-free crash.
- Suggested fix: at top of both create paths `texture_delete(t)` (with NULL guard + ownership flag), or document+assert fresh-zeroed struct.

### [F5] Custom block textures: no count/size/atlas limits — memory blowup, GL-max overflow, quadratic LUT hang — Severity: Medium; Category: resource exhaustion (local files)
- Location: 663-854, esp. 677, 681-746, 758-762, 808, 826-845.
- Evidence: every valid PNG's full decoded buffer is retained in `texs[]` until packing; `int grid=texture_next_pow2((int)ceil(sqrt((double)valid))); … calloc(atlas_w*atlas_h,4);` no `GL_MAX_TEXTURE_SIZE` check; LUT build is `dim^3 × valid` = 32768×valid.
- Why wrong: e.g. 100 textures of 4096² retain ~6.5 GB before packing to 16px tiles; 100k small PNGs give a 512-grid/8192² atlas (256 MB, possibly > GL max → incomplete texture but `texture_blocks_custom_loaded=1`, 851) and ~3.3e9 LUT distance iterations (minutes of startup hang). A single 8192² PNG is a 256 MB decode + two full scans (713-736) for a 16×16 tile. Self-inflicted via local folder, hence Medium not High, but texture packs are shareable content.
- Trigger: drop many/large PNGs in `png/textures/`, launch.
- Effect: OOM kill / multi-minute startup / black blocks with feature claiming loaded.
- Suggested fix: cap count (e.g. 1024) and per-image dimension (e.g. ≤1024, downscale-or-reject), free/downscale each image right after averaging, cap `atlas_w` at GL max, and/or build LUT via early-exit/kd-tree.

### [F6] Custom loader permanently deletes user files; alpha handling inconsistent — Severity: Medium; Category: data loss / visual
- Location: 701-727, 789-794, 729-743.
- Evidence: non-square → `texture_custom_remove(path);` (705, `remove()` at 656); any `px[p*4+3]==0` pixel → delete (716-725). But alpha 1-254 passes, then `dst[3]=255` forces opaque, and average colour is unweighted RGB including near-transparent pixels.
- Why wrong: dropping a legitimate non-square or transparent-corner texture into the folder destroys the user's only copy with just a log line — no rename-to-`.disabled`, no confirmation. Semi-transparent texels become fully opaque (halo/fringe colour), and their RGB skews the average used for LUT matching, so tiles can match the wrong block colours. Path is `snprintf(path,1024,"png/textures/%s",name)` (683): a >~1005-char name truncates, potentially loading — and then deleting — a different file than listed.
- Trigger: user copies textures in, launches once.
- Effect: irreversible file loss; wrong-colour/opaque-fringe blocks.
- Suggested fix: never delete; log + skip (or rename with suffix). Reject/weight by alpha consistently: average with alpha weights, and treat alpha<128 like transparent for validation.

### [F7] `texture_blocks_release_normal_map` also destroys custom atlas, which is never reloaded — Severity: Medium; Category: feature silently breaks / state machine
- Location: 935-948; callers hud.c:8262-8264, main.c:2360; reload only at 1136.
- Evidence: release frees `g_custom_lut`, deletes `texture_blocks_custom`, sets `texture_blocks_custom_loaded=0` — before even checking `texture_blocks_normal_map_ready`. Grep shows `texture_load_custom_blocks` has no caller besides `texture_init`, and the hud toggle pair is prepare/release only.
- Why wrong: toggling lighting off (release) then on (prepare) regenerates a normal map for the *default* atlas; custom block textures are gone until restart, with no log. `g_custom_grid/g_custom_tile_count` are also left stale (only safe because chunk.c:1335 checks `loaded` first). Symmetrically, a second `texture_load_custom_blocks` that finds no PNGs returns leaving the old atlas loaded (668-674) — unload is impossible except via this side effect.
- Trigger: enable Textured Blocks + toggle lighting setting.
- Effect: blocks silently revert to default atlas mid-session.
- Suggested fix: split `texture_blocks_release_custom()` from normal-map release; hud toggle should only touch the normal map; reset grid/count on release.

### [F8] `texture_init` ignores almost all load failures — Severity: Low; Category: ignored errors / visual
- Location: 961-1022, 999; draw paths 275, 291, 324, 350, 366.
- Evidence: only `texture_blocks` failure is fatal (967-970, abrupt `exit(1)`); every other `texture_create` return is discarded, and draw functions bind `t->texture_id` (0 if failed) with texture sampling enabled and no fallback to `texture_dummy`.
- Why wrong: a missing/corrupt UI, weapon, zoom, rain or background PNG (including the known-dead fallback `png/ui/bg.png`, 595) renders as black/invisible quads instead of a placeholder, with only a warn log. `texture_filter` was explicitly hardened for optional assets (142) but drawing was not.
- Trigger: incomplete asset pack / renamed file.
- Effect: black rectangles, invisible crosshair/zoom/health icons — gameplay-relevant for zoom/target.
- Suggested fix: on create failure assign dummy texture id, or in draw functions early-out / bind `texture_dummy` when `!t || !t->texture_id`.

### [F9] Flag helpers: NULL/lowercase country, unbounded index — Severity: Low; Category: bounds / input
- Location: 121-139.
- Evidence: `strcmp(a, *(const void* const*)b)` with key `country` unchecked; `if(index>=0){*u=(index%14)*(18/256); *v=(index/14)*(12/256);}` no upper bound; `*u/*v` unchecked.
- Why wrong: `texture_flag_index(NULL)` crashes in strcmp; lowercase/`"USA"`/empty codes (server-supplied country, hud.c:7256) return -1 (fallback flag — graceful but silently wrong). `texture_flag_offset(300,…)` yields `v>1`; with the flags texture's default `GL_REPEAT` wrap it shows a *different* country's flag instead of the unknown-flag cell. Valid range is 0-250 (verified: 251 sorted entries, max cell u≈0.844,v≈0.797 within 256px atlas).
- Trigger: malformed server country string; UI icon id arithmetic (main.c:1854) producing out-of-range index.
- Effect: crash (NULL only) or wrong flag displayed.
- Suggested fix: `if(!country) return -1;` uppercase-copy before bsearch; `if(index>=0 && index<251)` else fallback cell.

### [F10] `texture_block_color` / `texture_gradient_fog` have no bounds contract — Severity: Low; Category: OOB read/write (API)
- Location: 532-555; macro common.h:146 `rgb(r,g,b) (((b)<<16)|((g)<<8)|(r))` (unmasked).
- Evidence: `base[0][y]` with unchecked `y`; `x` unchecked in palette formula.
- Why wrong: `y` outside 0-7 reads stack OOB; `x` negative or >7 produces channel values that bleed into neighbouring channels (no `&0xFF`) or signed-shift overflow. In-file caller is safe (1115, x/y in 0-7; palette values verified sensible/monotonic), hud callers (286, 5329, 5370, 6053) pass grid coords whose clamping was not verified. `texture_gradient_fog(NULL)` derefs, and its fixed 512×512 write has no size parameter — a smaller caller buffer is a heap overflow.
- Trigger: palette click math producing gx/gy = 8 or -1 at window edge.
- Effect: wrong block colour selected/placed; potential crash.
- Suggested fix: clamp/return 0 outside 0-7; mask channels in `rgb()` or here; add size param to gradient or rename `texture_gradient_fog_512`.

### [F11] Draw/filter functions clobber GL state instead of restoring it; NULL texture deref — Severity: Low; Category: GL state / robustness
- Location: 141-159, 267-440.
- Evidence: fixed paths `glEnable(GL_BLEND)…glDisable(GL_BLEND); glDisable(GL_TEXTURE_2D);` unconditionally; `glTexEnvi(GL_MODULATE)` never restored; client states disabled; `glActiveTexture(GL_TEXTURE0)` forced; programmable path leaves shader program + texture bound, disables attrib arrays 0/2 that may have been enabled by caller; `texture_filter` binds then binds 0 even for unknown filter values (no default case). All draw entry points deref `t->texture_id` without the NULL check `texture_filter` has.
- Why wrong: a caller that had blending/texture/program/attribs set up for a batch gets it silently torn down (or left switched) by one icon draw — classic cause of order-dependent HUD/world rendering bugs. Direct `texture_draw_sector` callers (hud zoom, 3628) also inherit whatever blend state exists, unlike `texture_draw` which sets it.
- Trigger: interleaved custom rendering + texture draws; NULL zoom texture pointer.
- Effect: flickering/wrong-blend UI, state-dependent visual bugs; crash on NULL.
- Suggested fix: save/restore the small state set (as normal-map code 921-929 already does), or document "resets 2D state" and make sector set blend like draw does; guard `!t`.

### [F12] Particle-sheet keying skipped if any alpha present; "soft edge" is binary — Severity: Low; Category: visual / logic
- Location: 1031-1106, esp. 1036-1048, 1053.
- Evidence: `has_alpha` set by a single pixel `<255`, then `if(!has_alpha){ flood-fill }`. Comment promises "soft edge" (1027) but alpha is set straight to 0.
- Why wrong: a sheet with an alpha channel but opaque white background (one stray semi-transparent pixel) keeps white boxes around debris. Threshold `min(R,G,B)>=235` leaves off-white/gradient backgrounds and a hard 1px fringe; 4-connectivity won't leak through diagonal gaps, leaving white specks. Flood-fill itself is correct (mark-before-push, capacity w*h, border-seeded). `malloc` failure silently skips keying (1051).
- Trigger: replacement particle sheet from a texture pack.
- Effect: white-box particles / fringed debris.
- Suggested fix: key based on border-pixel whiteness fraction rather than any-alpha; feather alpha by distance-to-white.

### [F13] Random-background picker: leak on partial list, truncation without fallback, case-sensitive — Severity: Low; Category: leak / visual
- Location: 564-606.
- Evidence: `if(file_dir_list(...)<=0 || list.count==0){ free(list.names); return "png/ui/bg.png"; }` frees the array but not collected name strings (contrast custom loader 669-671 which does). `snprintf(bg_path,512,"png/bg/%s",…)` truncation unchecked. Collect accepts only lowercase `.png` (567) vs custom's `.png/.PNG`.
- Why wrong: error-after-partial-enumeration leaks strings; a long filename truncates to a nonexistent path, `texture_create` fails, menu background is black instead of falling back; `.PNG` backgrounds are invisible to the picker. Fallback file reportedly no longer ships (comment 585-586), so empty `png/bg` guarantees black menu.
- Trigger: many/long-named/`*.PNG` backgrounds; asset enumeration error.
- Effect: tiny leak; black menu background.
- Suggested fix: free strings on all paths, check snprintf return and fall back, case-insensitive extension, ship/point fallback at a real asset.

### [F14] `texture_draw_shadow` forces opaque black, ignoring source alpha — Severity: Low; Category: visual
- Location: 332-342.
- Evidence: `glColor4f(0,0,0,1); texture_draw(t,x,y-1,…); texture_draw(t,x,y-2,…);` then restore colour and draw.
- Why wrong: semi-transparent icons/text get a fully opaque double-drawn black silhouette (darker/thicker than intended), and a missing texture (id 0, F8) can stamp a black quad. It also relies on `glColor4f` updating the programmable path's `gles_current_color` (239) — if that shim ever diverges, shadows render in the current colour instead of black.
- Trigger: translucent HUD element with shadow.
- Effect: harsh black blobs behind UI.
- Suggested fix: use saved alpha (`color[3]`) for shadow passes; draw once.

### [F15] Signed-overflow UB in resample alpha packing — Severity: Low; Category: UB (portability/UBSan)
- Location: 511-522, esp. 520-522.
- Evidence: `pixels_new[…] |= (int)(…alpha…) << 24;`
- Why wrong: alpha 128-255 `<<24` overflows signed int — UB in C (wraps on every real compiler here, but UBSan builds will flag/abort, and optimizers may assume it never happens). Same pattern family as unmasked `rgb()` (F10).
- Trigger: any pow2 resample of a mostly-opaque texture under UBSan.
- Effect: sanitizer abort; theoretical miscompile.
- Suggested fix: cast to `unsigned int` before shifting all four channels.

## Suspected issues / needs runtime test
### [S1] Minimap texture size frozen at init from `map_size_x/z` — Severity: Medium (suspected); Category: stale state
- Location: 1123. Evidence: `texture_create_buffer(&texture_minimap, map_size_x, map_size_z, NULL, 1);` NULL pixels = uninitialized GL image; drawn at fixed 512 scale (hud.c:4152) and bound in chunk.c:1538.
- Why suspected: other code defensively checks `map_size_x<=0` (aabb.c:106), suggesting sizes may be 0/unset at some phases or change per map. If init runs before map dims are set, upload is invalid (F2) and minimap is permanently broken; if a later map has different dims, UV/content mismatch.
- Test: log map sizes at `texture_init` (main.c:1974) vs after first map load; join maps of differing size and check minimap.

### [S2] Normal-map assumptions: 16px tiles, Y-sign, stale-ready/context-loss — Severity: Low (suspected); Category: visual / lifecycle
- Location: 872-933, 235-264. Evidence: `tile = (w>=16&&h>=16)?CUSTOM_BLOCK_TILE:max(w,h);` regardless of default atlas's real tile size; `ny=-dy*1.8` with `dy=down-up`; early return if `ready`; static `quad_stream_vbo` never invalidated.
- Why suspected: if `multimapblock.png` tiles aren't 16px, gradients clamp at wrong borders (seams/bleed); normal Y may be inverted vs shader tangent convention (bumps lit as dents); after GL context recreation (Android resume) `ready`/texture ids/VBO id are stale. Alpha is ignored, so transparent texels' RGB creates phantom relief.
- Test: check asset dims; toggle lighting on a known bevel texture; background/resume on Android and inspect terrain + HUD quads.

### [S3] `OPENGL_CORE` without `GLX_PROGRAMMABLE` compiles all draws to no-ops; VAO state assumed — Severity: Medium (suspected, config-dependent); Category: silently not working
- Location: 272-306, 310-329, 345-371, 379-402, 410-439; attrib setup 254-257.
- Why suspected: every draw body is `#if GLX_PROGRAMMABLE … #endif` + `#ifndef OPENGL_CORE … #endif`; a core-profile build lacking the programmable define draws nothing (only stats/flush run). Programmable path also enables attribs 0/2 in whatever VAO is bound (core profile with VAO 0 = GL error, no draw) — correctness depends on glx always binding a suitable VAO, not verified here.
- Test: grep build flags for the core config; run with GL debug callback and watch for errors on first HUD frame.

### [S4] lodepng error-path ownership inconsistent — Severity: Low (suspected); Category: leak / stale state
- Location: 169-175 vs 692-700. Evidence: `texture_create` frees `t->pixels` on decode error (if lodepng left it untouched, this frees the *previous* texture's buffer while `texture_id/width/height` stay stale); custom loader does not free `px` on error at all.
- Why suspected: depends on lodepng's out-param guarantee on failure, not inspected (vendored decoder out of scope).
- Test: check lodepng docs/source for `*out` on error; ASan/LSan with a truncated PNG in both paths.

### [S5] Custom-texture dimension arithmetic wraps for huge square PNGs — Severity: Low (suspected); Category: overflow
- Location: 714-715, 731-741, 784-789. Evidence: `unsigned int n=w*h; … sr/n` and `px[p*4+3]`.
- Why suspected: 65536×65536 wraps `n` to 0 → integer div-by-zero; ≥46341² wraps `p*4`. In practice lodepng must first allocate the multi-GB decode, which likely fails earlier — so probably unreachable, but a 0×0 decode success would hit `sr/0` directly. `sx/sy` clamp also yields -1 if `sw/sh==0`.
- Test: craft PNG headers with huge/zero IHDR (decoder should reject); fuzz `png/textures` under ASan.

### [S6] `CHECK_ALLOCATION_ERROR` may abort where graceful failure was designed — Severity: Low (suspected); Category: ignored-error design
- Location: 486, 571-575, 630-634, 678, 762, 767, 825, 885, 1127. Macro defined common.h:204 (body not inspected).
- Why suspected: `texture_blocks_prepare_normal_map` returns `bool` and validates overflow (881) as if failure is recoverable, yet its malloc uses the CHECK macro; same for atlas/LUT/gradient. If the macro exits, OOM in an optional feature kills the game; realloc sites (571, 630) also lose the old pointer before the check, leaking if it doesn't exit.
- Test: read macro; run with allocator failure injection on custom-texture load.

### [S7] Caller-side clamping not verified for palette/flag/zoom inputs — Severity: Low (suspected); Category: input
- Location: 125-139, 267-372, 532-545 vs hud.c:286/3625/5370/6053/7256, main.c:1854.
- Why suspected: F9/F10/F11 hazards need caller values (gx/gy at palette edge, country string case/source, zoom texture pointer possibly NULL, icon-id range) that grep alone didn't establish.
- Test: click palette corners/edges, join server with lowercase/missing country, zoom with missing scope texture; watch colours/flags/crashes.

### [S8] NPOT + `GL_REPEAT` / non-pow2 max-size can yield incomplete textures — Severity: Low (suspected); Category: portability
- Location: 454-478, 186-190. Evidence: NPOT early-return keeps size, caller sets `GL_REPEAT`; no-NPOT path clamps pow2 dims to `max_size` which need not be pow2.
- Why suspected: extension-string detection (`strstr "ARB_texture_non_power_of_two"`, substring match) may misreport on GLES3/odd drivers; NPOT+repeat is incomplete on GLES2-class contexts; a non-pow2 `GL_MAX_TEXTURE_SIZE` reintroduces NPOT on hardware that can't do it.
- Test: run on GLES2 device/emulator with NPOT UI texture; check for black quads + GL errors.

## Gameplay / physics / feel risks
No physics/dt code in this file. Feel/visibility risks cross-ref: missing zoom/target/health textures render black instead of placeholder (F8) — directly affects aiming readability; custom blocks reverting on lighting toggle (F7) and wrong-colour tile matching (F6, plus LUT bin centres at `ri*8` instead of `ri*8+4`, 829, biasing matches dark) change block appearance mid-game; white-box particles (F12), opaque icon shadows (F14), possible inverted normal lighting (S2), and minimap size staleness (S1) affect readability. Nearest-neighbour downscale of large custom textures to 16px (783-796) aliases badly, so detailed textures shimmer/match poorly vs their average colour.

## Suggestions (not bugs)
1. Cache uniform locations + compose rotation trig once: `programmable_emit_quad` does 6 `glx_uniform_location` lookups, a VBO orphan + 2 subdata uploads per quad (237-252), and `texture_emit_rotated` evaluates cos/sin 24× per quad (224). Cache locations, compute cos/sin once, consider the existing batch2d path. Benefit: HUD hot-path CPU; risk: low, mechanical.
2. LUT quality: use bin centres (`ri*step+step/2`) and alpha-weighted averages; combine transparent-scan + average into one pass (713-736). Benefit: better tile matching, faster load; risk: none.
3. API hygiene: `const char* filename` (161; string literals currently passed to `char*`), remove unused `<dirent.h>/<time.h>/<sys/stat.h>` (22-28, breaks MSVC builds), unknown-filter default case in `texture_filter`, single call for filter+wrap. Benefit: portability/clarity; risk: touches callers' signatures only.
4. `texture_gradient_fog`: `min(sqrt(...),255)` macro evaluates sqrt twice per pixel (551, common.h:125/133); compute once. Startup-only, trivial.
5. Extension check: tokenise `GL_EXTENSIONS` instead of `strstr` (460); also treat GLES3/core as NPOT-capable like the `OPENGL_CORE` branch. Benefit: fewer needless resamples (which also bleed atlas tiles).
6. Log once when optional textures fail and substitute dummy (F8); log custom-texture count/dims rejected by new caps (F5). Benefit: diagnosable asset packs; risk: log spam if per-frame — keep at load.

## Cross-file checks
- texture.h:27-34, 51, 111-130 — `struct texture` layout/`pixels` exposure, `CUSTOM_BLOCK_TILE 16`, filter constants, prototypes (F1, F10).
- common.h:125,128,133,144-151,204 — `min/max` double-evaluation, `distance2D`, unmasked `rgb()` vs masked `rgba()`, channel macros, `CHECK_ALLOCATION_ERROR` existence (F10, F15, S6).
- hud.c:2137-2162, 6277-6281, 6462-6463, 7256, 8262-8264 — borrowed/static buffers into `texture_create_buffer`, delete callers, decoded-size upload, flag country source, prepare/release toggle pair (F2, F4, F7, F9).
- muzzleflash.c:233, skins.c:313 — static buffer upload; zoom texture delete (F4).
- main.c:1854, 1974, 2360 — flag offset caller, single `texture_init`, release at shutdown (F7, F9, S1).
- chunk.c:376, 1335-1348, 1538 — atlas binding, `loaded`-guarded tile/grid use, minimap binding (F7, S1).
- model.c:787, hud.c:3771/4152, glx.c:2082 — dummy/colour-selection/minimap/gradient consumers bind id only (F1 latency).
- file.h:31-36, file.c:78/142/191 (signatures only) — `file_dir_list/load_sized/dir_create` contracts assumed, bodies not read.
- Arithmetic verified in-script: flag table 251 entries, strictly sorted (bsearch valid), max flag cell inside atlas; palette values for all 64 (x,y) sensible; `65536²` wraps uint32 to 0 (S5).

## Coverage statement
Read all of src/texture.c lines 1-1140 (1140 lines, 52055 bytes) in one numbered pass; block table tiles 1-EOF with no gaps. Cross-file verification was grep-level only (snippets listed above); bodies of lodepng, file.c, glx.c, hud.c callers, and the `CHECK_ALLOCATION_ERROR` macro were not read, so decoder error-ownership (S4), macro abort behaviour (S6), caller clamping (S7), build-flag combinations (S3), default atlas tile size (S2), and map-size timing (S1) could not be verified and are labelled suspected. No runtime/GL testing was performed.
