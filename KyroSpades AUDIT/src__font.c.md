# Audit: src/font.c
- Lines/bytes: 576 lines, 19610 bytes. Role: stb_truetype font atlas cache (3 TTFs × float size, LRU-bounded to 32 atlases, 2160 baked codepoints in 15 ranges), UTF-8 decoding, string measurement, and glyph-quad rendering (plain/outlined/shadow/centered) for both programmable (VBO+default shader) and fixed-function GL paths. Overall risk: **Medium-Low**. The recently-added guards (buffer chunking, LRU bound, atlas growth cap, eviction copy-before-erase) are sound; remaining risk is concentrated in unvalidated `h`/pack-failure retry behaviour, GL state clobbering, and lifecycle (init/context-loss) assumptions that could not be verified from this file.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1–19 | License header | GPL notice | OK |
| 20–32 | Includes | stdlib/string/math, common/glx/file/hashtable/font/stb_truetype/utils | OK; `bool` via hashtable.h |
| 33–52 | `font_ranges[]` | 15 ranges, 2160 codepoints 0x20–0x2BFF, no overlaps (verified arithmetically) | F3 |
| 53–88 | Globals/structs | Vertex/coord/upload buffers (16384/16384/32768 floats), current type, 3 font blobs, `fonts_backed`, packed key, atlas struct | S7 |
| 89–97 | Cache order decl | `FONT_CACHE_MAX 32`, recency array + count | S1, S7 |
| 98–115 | `font_init` | Malloc buffers, load 3 TTFs (fatal on failure), `ht_setup(...,8)` | S3 |
| 116–119 | `font_select` | Sets global current type, no validation | OK (validated in `font_find` switch) |
| 120–140 | `font_utf8_next` | UTF-8 decode, 0=terminator, 0xFFFD on malformed, always progresses, never reads past NUL (continuation check fails at NUL first) | F2, F6 |
| 141–150 | `font_glyph_index` | Linear range scan, -1 if unbaked | F3 |
| 151–162 | `font_cache_touch` | Move entry to MRU end | S1 (silent no-op if absent) |
| 163–173 | `font_cache_forget` | Remove from recency list | S1 |
| 174–191 | `font_cache_evict_oldest` | Copies id/tex/cdata before `ht_erase`, deletes texture, frees cdata | S1 |
| 192–210 | `font_find` lookup | SMALLFNT ×1.5, exact-float key, hash lookup + touch; switch to font blob, NULL on bad type | F1, S3, S7 |
| 211–231 | `font_find` pack setup | total=2160, malloc cdata, fill `stbtt_pack_range[]` | OK (oversample written by stb, see Verification) |
| 232–280 | Atlas growth loop | 256² doubling shorter side to `GL_MAX_TEXTURE_SIZE`, realloc+repack per step, NULL on failure | F1, F5 |
| 281–313 | Texture upload | RGBA-expand (programmable) or GL_ALPHA, NEAREST/CLAMP, unbind 0, free bitmap | F4, F5, S9 |
| 314–334 | Cache insertion | Evict to bound, `ht_insert`, lookup-back, append to recency list; frees on failure | S5 |
| 335–355 | `font_length` | Advance-sum via `stbtt_GetPackedQuad`, max over lines, +h·0.125 | F3, F4, F6, S6 |
| 356–363 | `font_remove_callback` | Deletes texture, frees cdata, returns true (non-static, not in font.h) | S5 |
| 364–370 | `font_reset` | `ht_iterate_remove` all, count=0 | S2, S5 |
| 371–383 | `font_draw_glyphs` prologue | k==0 early-out, programmable/ES branch selection | S8 |
| 384–422 | Programmable draw | Default shader, blend on, stream VBO, single `glBufferData`, attribs 0/2, draw, disable/unbind | F4, S2, S8 |
| 423–448 | Fixed-function draw | Client arrays, MODULATE, texture+blend on, draw, disable | F4 |
| 449–520 | `font_render_offsets` | Decode, '?' fallback, quad per glyph × offsets, flush at 16384 floats (1365 glyphs), newline handling | F3, F6, S6 |
| 521–532 | `font_render` | find, invalidate+flush batch2d, 1 offset | F1, F6 |
| 533–556 | `font_render_outlined` | Save colour, 4-offset black pass, restore colour, main pass | S6 (alpha) |
| 557–568 | `font_render_shadow` | Black at y-1,y-2 via `font_render`, restore, main pass | OK; 3× flush/find |
| 569–576 | `font_centered[_shadow]` | `x - font_length/2` then render/shadow | S6 |

## Confirmed bugs
### [F1] No size validation and no negative caching: any pack failure is retried at full cost on every call — Severity: Medium; Category: logic/performance/ignored-error
- Location: 193–280 (esp. 248–280), reached from 336–338, 522–524.
- Evidence: `static struct font_backed_data* font_find(float h) { if(font_current_type == FONT_SMALLFNT) h *= 1.5F;` … growth loop doubling to `max_size`, then `if(!packed) { log_error(...); free(...); return NULL; }` — failure is not inserted into `fonts_backed`.
- Why wrong: `h` is never checked for ≤0/NaN/Inf/huge, and a failed bake leaves no trace. (Correction: stb_truetype.h:4158 treats negative `font_size` as em-to-pixels scaling, so h<0 may bake a wrong-metric atlas rather than fail; h=0/NaN/Inf/huge are the failure/possible-UB cases.) The next `font_length`/`font_render` (typically both, per string, per frame) repeats the whole sequence: reallocating bitmaps up to `max_size²` (e.g. 16384² = 256 MiB) and re-rasterizing 2160 glyphs at each of ~13 growth steps. Same path if a TTF file is present but corrupt/truncated (`file_load` succeeds, pack fails): permanent per-frame stall + repeated huge allocations, instead of one failure. What stb_truetype itself does with NaN/negative `font_size` (int conversions) was not verified — possible UB inside the vendored parser on top of the retry storm.
- Trigger: caller passes h=0/NaN/Inf/very large (e.g. from a config/UI scale; h<0 gives the wrong-metric bake above), or a damaged `fonts/*.ttf`.
- Effect: frame hitches seconds long, allocator churn/OOM-kill risk; text invisible meanwhile.
- Suggested fix: at `font_find` entry `if(!(h >= 1.0F) || h > 512.0F) return NULL;` and cache failures (insert sentinel/remember last failed id+time) so a bad size/font fails once. Also cap growth at a sane atlas size (e.g. 4096) rather than driver max.

### [F2] Overlong UTF-8 encoding of U+0000 truncates the string; overlongs/surrogates/out-of-range not rejected — Severity: Low; Category: input validation
- Location: 123–140.
- Evidence: `if((c & 0xE0) == 0xC0) { cp = c & 0x1F; extra = 1; }` … `return cp;` with no minimum-value/surrogate/max check; callers `if(cp == 0) break;` (347, 465).
- Why wrong: `C0 80` (also `E0 80 80`, `F0 80 80 80`) decodes to cp==0, indistinguishable from the terminator, so the rest of the (possibly server-supplied chat) string silently vanishes. Other overlongs, surrogates D800–DFFF and cp up to 0x1FFFFF decode "successfully" and fall through to '?' — harmless but inconsistent with the 0xFFFD-on-malformed contract in the comment.
- Trigger: chat/name bytes containing `C0 80`.
- Effect: truncated displayed text; no crash (progress/OOB behaviour otherwise verified safe).
- Suggested fix: reject `cp < min_for_length`, surrogates, `cp > 0x10FFFF`, and lead bytes C0/C1/F5–FF, returning 0xFFFD with 1-byte advance.

### [F3] Tab/CR/control chars, U+FFFD and all unbaked scripts render as '?' with advance — Severity: Low; Category: logic/UX
- Location: 35–51, 142–150, 349–352, 468–470.
- Evidence: ranges start at 0x0020 and end at 0x2BFF; `if(idx < 0) idx = font_glyph_index(font, '?');`
- Why wrong: `'\t'` (0x09) and `'\r'` (0x0D) are not special-cased (only `'\n'` is), so CRLF-terminated or tabbed text shows a literal '?' before each newline instead of whitespace. The decoder's own 0xFFFD is outside the baked ranges, so malformed bytes also show '?' rather than the replacement glyph the comment implies. Greek/Cyrillic/Hebrew/Arabic/CJK/emoji likewise all become '?' (may be an accepted design limit, but it is silent).
- Trigger: any text with `\r\n`, tabs, invalid UTF-8, or non-Latin scripts.
- Effect: visible '?' litter in chat/HUD; caret/selection widths (chatlog uses `font_length`) include the phantom glyph.
- Suggested fix: `if(cp=='\r') continue;` treat `'\t'` as spaces (or skip C0 controls except `\n`); optionally bake 0xFFFD as a one-codepoint range.

### [F4] GL state clobbered and not restored; even `font_length` mutates GL/cache state — Severity: Low; Category: GL state
- Location: 284–311, 336–338, 374–448.
- Evidence: upload ends `glBindTexture(GL_TEXTURE_2D, 0);` regardless of prior binding; draw does `glEnable(GL_BLEND); glBlendFunc(...)` then unconditionally `glDisable(GL_BLEND);`, forces `glActiveTexture(GL_TEXTURE0)`, switches to default shader (385) without restoring the previous program, disables attribs 0/2; fixed path disables COLOR/NORMAL client states, sets `GL_MODULATE`, ends `glDisable(GL_TEXTURE_2D)` — none restored.
- Why wrong: a caller with blending already on, a texture bound, a non-default program, or attribs enabled loses that state across any text draw. Worse, `font_length` — nominally pure measurement — calls `font_find`, which on a cache miss binds/unbinds a texture and may evict+`glDeleteTextures` the LRU atlas, so measuring text mid-draw can break the in-progress draw. Mitigated in practice by `glx_client_state_invalidate()`+batch flush in render paths (527–528), which is why this is Low, but external state is still not preserved.
- Trigger: textured/blended draw → `font_length` with a new size, or → `font_render` → continue draw assuming state.
- Effect: wrong texture/blend/program for subsequent geometry; hard-to-attribute visual corruption.
- Suggested fix: document "clobbers blend/texture/program" contract, or save/restore blend enable+func, active texture/binding, and program; split measurement from baking (measure with existing atlas or bake only in render).

### [F5] Texture-size floor contradicts the cap comment; GL upload errors ignored and broken atlas cached — Severity: Low; Category: ignored error
- Location: 237–245, 284–311, 320–333.
- Evidence: `if(max_size < 256) max_size = 256;` then unchecked `glGenTextures`/`glTexImage2D`, result unconditionally inserted into cache.
- Why wrong: if the driver reports <256 (or no context is current and `glGetIntegerv` writes nothing, leaving 0), the code forces 256 anyway — exactly the over-limit texture the comment says must not be created. `glTexImage2D` failure (invalid size, VRAM OOM) or `glGenTextures` yielding 0 produces an incomplete/zero texture that is cached and reused until LRU eviction/reset; text renders invisible/black with no retry or log. On desktop (max ≥8192 guaranteed-ish) this is mostly theoretical; on weak ES/no-context-first-measure it is live.
- Trigger: first `font_length` before GL context creation; VRAM exhaustion during bake.
- Effect: permanently broken text at that size/type.
- Suggested fix: drop the 256 floor (clamp start size to reported max; if max≤0 return NULL uncached); check `glGetError()`/`texture_id!=0` after upload and fail uncached on error.

### [F6] NULL `text` dereferenced in all public entry points — Severity: Low; Category: null deref
- Location: 123–125 (`unsigned c = *p;`), via 344, 462, 570–575.
- Evidence: no `if(!text)` in `font_length`/`font_render`/`font_render_outlined`/`font_render_shadow`/`font_centered*`.
- Why wrong: `font_length(h,NULL)` / `font_render(x,y,h,NULL)` segfault in `font_utf8_next`. Seen callers pass stack buffers/labels, so this is API robustness, not a known live crash.
- Trigger: any caller forwarding a possibly-NULL string (e.g. missing localisation/chat field).
- Effect: crash.
- Suggested fix: `if(!text) return 0.0F;` / early return in render paths (and make the parameter `const char*`).

## Suspected issues / needs runtime test
### [S1] Cache recency/table desync → infinite loop or UAF in eviction — Severity: Medium (suspected); Category: memory/liveness
- Location: 153–191, 317–318. Evidence: `while(font_cache_count >= FONT_CACHE_MAX) font_cache_evict_oldest();` but evict `if(!oldest) return;` without decrementing count; `font_cache_touch`/`forget` silently no-op if the pointer is absent, yet `font_find` returns a cached-but-untracked entry (199–201).
- Why suspected: with the invariants as written (stored checked non-NULL at 325–332, count reset in `font_reset`) desync needs an outside cause — partial `ht_iterate_remove`, double `font_init`, or `ht_erase` failing to find the copied id. If it happens: NULL oldest = infinite loop (hang); forgotten-but-present = `ht_erase` frees the value, loop re-reads `oldest->id` (UAF); erased-but-cached = zombie entry with freed `cdata` returned by later lookups (UAF in `stbtt_GetPackedQuad`).
- Test: fault-inject by calling `font_init` twice / `font_reset` then forcing 33 sizes under ASan; assert count decreases in evict. Fix regardless: make evict return bool and break the while on no progress; re-append untracked cached entries in `font_find`.

### [S2] GL context recreation: stream VBO never invalidated; atlases only via `font_reset` — Severity: Medium (suspected); Category: resource lifecycle
- Location: 384–399, 365–370. Evidence: `static GLuint font_stream_vbo = 0; if(!font_stream_vbo) glGenBuffers(...)` — never deleted/reset; `font_reset` clears atlases only.
- Why suspected: if the context is destroyed/recreated (Android pause, window recreate) and `font_reset` is called for atlases, the stale VBO name is bound in the new context — at best a fresh empty buffer (works by accident on ES), at worst `GL_INVALID_OPERATION` on core profile or aliasing another object. If `font_reset` is *not* called on context loss, all 32 texture ids are likewise stale. Verified call site: `font_reset` is called from `reshape` (main.c:1990), i.e. on resize, not specifically on context recreation; no context-loss reset site was found, so whether recreation is handled elsewhere remains unverified.
- Test: recreate context, call `font_reset`, draw text, check `glGetError` and output. Fix: move `font_stream_vbo` to file scope and reset it to 0 in `font_reset` — it is currently function-static (384), so `font_reset` cannot reach it — and document the reset-on-context-loss requirement.

### [S3] Init order/idempotence: use-before-init, double-init, ignored `ht_setup` failure — Severity: Low (suspected); Category: lifecycle
- Location: 98–115, 193–198, 365–366. Evidence: `ht_setup(&fonts_backed, ...)` return ignored; `fonts_backed` is zero-initialised static; buffers/font blobs overwritten without free on re-init.
- Why suspected: `font_find`/`font_reset` before `font_init` operate on a zeroed table — `ht_lookup` (hashtable.c:178–182) only NULL-checks the table pointer, so capacity-0 indexing/division is plausible crash territory (impl beyond the snippet not verified). Double `font_init` would leak 3 buffers + 3 TTF blobs + all atlas nodes/textures/cdata and reset count while old entries may persist — but the only call site found is main.c:1968 (once at startup) and window.c:1263–1264 explicitly avoids `font_reset`/reshape before init, so use-before-init/double-init are not seen in current callers; the remaining live path is an ignored `ht_setup` allocation failure leaving `ht_lookup` (hashtable.c:178–185, no `ht_is_initialized` check, unlike `ht_insert`) on an uninitialised table. Missing TTF = `CHECK_ALLOCATION_ERROR` → `exit(1)` (common.h:204–208): fatal-by-design, noted not counted.
- Test: call `font_length` before init and `font_init` twice under ASan/LSan. Fix: `static int font_initialised` guard; check `ht_setup` return.

### [S5] `ht_insert` duplicate overwrites stored atlas, then font.c frees it — Severity: Low (suspected); Category: cross-file contract
- Location: 320–331. Evidence: `if(ht_insert(...) != HT_INSERTED) { glDeleteTextures(...); free(f.cdata); return NULL; }`, and hashtable.c:143–145 shows a duplicate insert does `memcpy(node->value, value, table->value_size); return HT_UPDATED;` — i.e. it overwrites the stored entry with `f` (leaking the old cdata/texture) before font.c frees `f.cdata` and deletes `f.texture_id`, leaving the table entry pointing at freed memory.
- Why only suspected/low: a duplicate at 320 requires the identical key to have missed the lookup at 198 with no intervening insertion of that key (packing/eviction of other entries cannot create it), so it appears unreachable in single-threaded flow; `HT_ERROR` (allocation failure) does not overwrite and is handled correctly. The original report's second half is disproved: `ht_iterate_remove` is declared in utils.h:33 and defined at utils.c:77 with exactly the `(key, value, user)` callback signature font.c uses (font.c includes utils.h).
- Test: unit-test duplicate insert + reset under ASan if a re-entrant/threaded caller ever appears. Fix regardless: treat `HT_UPDATED` separately (do not free; return the stored entry) or assert it cannot happen.

### [S6] SMALLFNT metrics, centering offset, outline alpha — Severity: Low (suspected); Category: feel/visual
- Location: 194–195, 341–354, 461–466, 534–556, 570–575. Evidence: glyphs baked at `h*1.5` but baseline `y2 = h*0.75F` and newline `y2 += h`; `font_length` returns `fmax(length,x) + h*0.125F`; outline colour `glColor4f(0,0,0,a)` replaces rather than multiplies caller alpha.
- Why suspected: multiline SMALLFNT lines advance `h` while glyphs are 1.5h tall → overlap unless the font's em is mostly padding (may be tuned). Centered text is shifted left by h/16 from the padding term, and caret positions include +h/8. Fading text via colour alpha leaves outline/shadow at full `a`. All may be intentional tuning.
- Test: screenshot multiline SMALLFNT, centered string vs guide, alpha-faded outlined text.

### [S7] Cache bounded by count, not bytes; exact-float keys thrash on animated/resize sizes — Severity: Low (suspected); Category: performance/memory
- Location: 94–96, 197, 317–332. Evidence: 32 atlases max, key is exact `float size`.
- Why suspected: 32 large atlases (e.g. 2048² RGBA = 16 MiB each) = 512 MiB VRAM worst case; conversely a size that varies continuously (window-resize scaling, zooming damage numbers) misses every frame, rebaking 2160 glyphs and evicting useful atlases (LRU churn), since 15.0 vs 15.000001 are different entries. Seen callers use constants/`chatlog_text_height()`, so live impact unverified.
- Test: log bake count during resize; measure VRAM with 32 sizes. Fix: quantise `h` (e.g. round to 0.5px) in the key and/or byte-budget the cache.

### [S8] Programmable path draws even if default shader unavailable; ES1.1/CORE combo draws nothing — Severity: Low (suspected); Category: GL config
- Location: 378–448. Evidence: `glx_use_default_shader(); glx_default_shader_set_draw_state(0,1,0);` then unconditional VBO draw; fixed path is `#ifndef OPENGL_CORE`, programmable ES path requires `gles_version >= 2`.
- Why suspected: `glx_default_shader_set_draw_state` no-ops when no shader/programmable is active (glx.c:1296–1297), but font still binds attribs 0/2 and draws under whatever program is current — garbage or GL errors if shader creation failed. `OPENGL_ES`+`OPENGL_CORE` with gles<2 compiles to a silent no-op draw. Colour itself is fine: `glColor4f` is `glx_set_color4f` (common.h:66) and set_draw_state uploads it (glx.c:1299).
- Test: force shader-compile failure; check text + `glGetError`.

### [S9] 32-bit overflow in RGBA expansion size — Severity: Low (suspected); Category: overflow
- Location: 287–295. Evidence: `unsigned char* rgba = malloc(texel_count * 4);` with `texel_count=(size_t)f.w*f.h`, no overflow check; allocation failure here is `CHECK_ALLOCATION_ERROR` → `exit(1)`, unlike the graceful realloc path at 249–254.
- Why suspected: needs a ≥32768² packed atlas on a 32-bit `size_t` target for the wrap (malloc tiny, loop writes gigabytes OOB), or merely a huge-but-valid atlas (16384² → 1 GiB RGBA malloc) for the exit-instead-of-NULL. Contrived, but the inconsistency is real.
- Test: arithmetic only; fix by capping atlas size (F1) and returning NULL on rgba OOM after freeing bitmap/cdata.

## Gameplay / physics / feel risks
No physics. Feel-relevant: F3 ('?' litter, CRLF), S6 (line overlap/centering/alpha), S7 (rebake hitches during resize), and NEAREST filtering (307–308) with fractional draw positions (centered x, moving damage numbers) causing 1px shimmer/jitter — crispness trade-off, verify visually. Long strings are correctly chunked (481–484, max 16380 of 16384 floats) so no truncation; but there is no clipping/wrapping — a huge server string generates/uploads every glyph every frame in both length and render passes (shadow = 3 renders, centered-shadow = length+3 renders).

## Suggestions (not bugs)
1. Quantise cache key size and add byte budget (S7) — large win if any size animates; low risk.
2. Hot path: `glBufferData` orphaning per string (~90/frame per comment at 303) plus an extra memcpy into `font_upload_buffer` (405–406); allocate VBO once at max size and `glBufferSubData`, or write glyphs directly into the upload buffer's two halves and drop the staging copies. Medium effort, measure first.
3. ASCII fast path in `font_glyph_index` (0x20≤cp<0x100 → idx=cp-0x20) and skip the second scan for known-unbaked cps; trivial, saves the double 15-range scan for unsupported text.
4. `const char* text` throughout font.h/font.c; remove `__attribute__((packed))` (enum+float is already 8 bytes; GNU-only) and dead `total_chars` field. Portability/clarity, no behaviour change.
5. Diagonal outline offsets (±1,±1) in `font_render_outlined` to close corner gaps — 8 copies instead of 4, still one draw; visual only.
6. Clamp `a` and multiply outline/shadow alpha by current colour alpha (S6) if fade-outs are used; one line each.

## Cross-file checks
- font.h:24–41 — enum has exactly 3 values; public signatures (non-const `char*`, no NULL contract).
- hashtable.h:19–26, 42–55, 60–85 — HT_INSERTED=0/HT_UPDATED=1; hashtable.c:143–145 duplicate insert overwrites value then returns HT_UPDATED (S5); hashtable.c:178–185 `ht_lookup` NULL-checks table/key but not `ht_is_initialized` (S3); `ht_iterate_remove` declared utils.h:33, defined utils.c:77, exact `(key,value,user)` signature.
- common.h:55–57 (ES/CORE ⇒ GLX_PROGRAMMABLE), 66–69 (`glColor4f`→`glx_set_color4f`), 204–208 (`CHECK_ALLOCATION_ERROR` = log_fatal+exit(1)).
- file.h:34–36 / file.c:191–226 — `file_load` returns malloc'd buffer or NULL, size discarded (corrupt-font path in F1).
- glx.c:58–59, 306–336, 1296–1302 — colour tracking, `glx_get_current_color`, set_draw_state uploads colour and no-ops without shader (S8).
- stb_truetype.h:589, 627–630, 658–662 — PackBegin/PackFontRanges/GetPackedQuad signatures; stb_truetype.h:4158 negative size = em scaling (F1), 4159–4160 PackFontRanges writes `ranges[i].h/v_oversample` from the pack context before reading them (former S4 disproved/removed).
- Callers sampled: chatlog.c:371,483,1516–1528 (`font_length` for caret/selection widths), damagenumbers.c:290,315–351 (constant sizes, select FIXEDSYS, manual outline via 4 renders). Init once at main.c:1968; `font_reset` from `reshape` at main.c:1990; window.c:1263–1264 explicitly avoids reset before init (S2/S3 narrowed).
- Arithmetic: ranges total 2160 chars, no overlaps, 0xFFFD unbaked; buffer 16384 floats = 1365 glyphs/flush; upload buffer exactly 2×16384.

## Coverage statement
Read all 576 lines (1–576) from numbered output; block table tiles 1–EOF with no gaps. Batched cross-file greps consulted the snippets listed above; whole other files were not read. Verified in pass 1: `ht_insert` duplicate-overwrite semantics, `ht_iterate_remove` declaration/signature, oversample write-before-read, negative-size stb semantics, font_init/font_reset call sites. Not verified: `_ht_hash`/`ht_lookup` behaviour on a zeroed table, `ht_iterate_remove` removal/uninitialised-table semantics in utils.c body, stb behaviour for NaN/Inf/zero size and bitmap clearing in PackBegin (assumed, since text renders), GL context-recreation lifecycle, and actual caller size ranges. Findings depending on those are labelled suspected with tests.

## Verification pass 1
- Source lines re-read: 576; findings checked: 15 (F1–F6, S1–S9); corrections: (1) F1 negative-h stb em-scaling semantics/trigger; (2) S4 removed as disproved plus its coverage-table refs; (3) S5 rewritten — ht_iterate_remove declaration found in utils.h, ht_insert overwrite proven but duplicate reachability narrowed, severity Medium→Low; (4) S3 severity Medium→Low with init/reset call-site evidence; (5) S2 reset call site (reshape) and function-static VBO fix scope; (6) suggestion 3 ASCII fast-path lower bound; (7) cross-file checks updated; (8) coverage statement updated. Coverage table verified tiling 1–576 contiguously, no range fixes needed beyond S4 refs.
- False positives removed/downgraded: S4 removed (stb_truetype.h:4159–4160 writes oversample before reading; struct padding never read); S3 and S5 downgraded Medium→Low (suspected).
- Missed findings added: none (block-by-block re-scan found no new confirmed/suspected issue beyond F1–F6/S1–S3,S5–S9; GL ARRAY_BUFFER/program/blend clobber already within F4).
- Coverage fixes: S4 references removed from 53–88 and 211–231 rows; ranges otherwise correct.
- Remaining unverified: _ht_hash on zeroed table, ht_iterate_remove body semantics, stb NaN/Inf/zero-size internals, GL context-recreation handling, caller size ranges, S1/S2/S6–S9 runtime behaviour.
