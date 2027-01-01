# Audit: src/stb_truetype.h
- Lines/bytes: 5078 lines, 199034 bytes. Vendored stb_truetype v1.26 (2021-08-28), public-domain/MIT single-header TrueType/OpenType-CFF parser, glyph-shape extractor, AA rasterizer (v1/v2), SDF generator, atlas packer and font-name matcher.
- Role in this game (cross-file grep): only `stbtt_PackBegin/PackFontRanges/PackEnd/GetPackedQuad` are called (font.c), implementation TU defines `STB_TRUETYPE_IMPLEMENTATION` and `STBTT_RASTERIZER_VERSION 1` (stb_truetype.c:21-22), and no `stb_rect_pack.h` is included, so the fallback shelf packer (3886-3949) and rasterizer v1 (2879-3023) are the live paths; SDF, SVG, kerning-table, name-matching and most bitmap APIs are dead in-game but audited anyway.
- Overall risk verdict: **High if font bytes can be attacker/user supplied, Medium for purely bundled trusted fonts.** The header itself warns (7-10) there is no range checking and arbitrary memory read is possible; that is borne out throughout. With trusted bundled .ttf files the realistic risks are crashes/garbled text from a corrupt/truncated/modded font, ignored init failures, and atlas-packing edge cases (including F18 rect-wider-than-atlas overrun). Do not feed it downloaded/server-supplied fonts.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-269 | Header, warning, usage/perf docs | Documents no-security-guarantee, APIs, concepts | OK; warning is accurate, F1 |
| 270-414 | Sample programs (`#if 0`) | Bake/bitmap/hello-world examples, unchecked fread/fopen | Dead code; unsafe examples only |
| 415-491 | Integration macros/types | Overridable math/malloc/assert/string, size checks | OK; assert-only checks noted F1/F2 |
| 492-568 | Interface: baked-char API decls | bakedchar/aligned_quad, Bake/GetBakedQuad/GetScaledFontVMetrics | F13 |
| 569-691 | Interface: pack API decls | packedchar, pack_context, Pack* decls | F7,F8 |
| 692-752 | Interface: font loading/cmap decls | fontinfo struct, InitFont, FindGlyphIndex | F1,F4,F5 |
| 753-817 | Interface: metrics/kerning decls | scale/V/H metrics, kern, kerning table | F10,F13 |
| 818-866 | Interface: glyph shape/SVG decls | vertex type, shape, FreeShape, SVG | F3,F11 |
| 867-997 | Interface: bitmap/Rasterize/SDF decls | bitmap box/make/get, Rasterize, SDF | F13,F14 |
| 998-1098 | Interface: font-name decls/enums | FindMatchingFont, name IDs, extern C close | F15 |
| 1099-1128 | Implementation prologue | oversample/rasterizer-version checks | OK (pow2/<=255 enforced) |
| 1129-1274 | stbtt__buf + CFF index/dict helpers | bounds-clamped cursor reads, INDEX/dict parsing | Mostly safe; assert-only offsize F2 |
| 1275-1353 | tt* accessors, isfont, find_table, TTC offsets | big-endian reads, table directory scan | F1,F21,F22 (no bounds at all) |
| 1354-1495 | get_subrs, get_svg, InitFont_internal | table lookup, CFF setup, cmap choice | F1,F2,F11 |
| 1496-1588 | FindGlyphIndex | cmap formats 0/6/2/4/12/13 | F1,F4,S6 |
| 1589-1673 | setvertex, GetGlyfOffset, GetGlyph/CodepointBox, IsGlyphEmpty, close_shape | loca lookup, bbox, contour closing | F4 |
| 1674-1896 | GetGlyphShapeTT | simple + compound glyph decoding | F1,F3,F20,S1 |
| 1897-2010 | csctx helpers, get_subr, cid_get_glyph_subrs | Type2 context, bounds tracking, CID subrs | F9 |
| 2011-2268 | run_charstring | Type2 charstring interpreter | Stack/recursion checked; F1 via index_get |
| 2269-2304 | GetGlyphShapeT2/InfoT2/GetGlyphShape | two-pass count+emit | F9 |
| 2305-2358 | GetGlyphHMetrics, kerning table length/get | hmtx, kern format0 dump | F4,F10 |
| 2359-2388 | GetGlyphKernInfoAdvance | kern binary search | F10 |
| 2389-2610 | Coverage/Class/GPOS kern advance | GPOS pair adjustment fmt1/2 | F10 |
| 2611-2676 | Kern/codepoint wrappers, VMetrics/OS2/BBox, scales, FreeShape | metrics + scale factors | F13 |
| 2677-2715 | FindSVGDoc/GetGlyphSVG/GetCodepointSVG | SVG table lookup | F11 |
| 2716-2754 | BitmapBox (subpixel) | glyph bbox to pixel bbox | F13 (float->int) |
| 2755-2877 | hheap, edge/active-edge, new_active v1+v2 | pool allocator, edge setup | S3; div by dy if caller breaks invariant |
| 2878-3023 | Rasterizer v1 fill + sorted-edges (LIVE) | fixed-point scanline AA | F6 |
| 3024-3396 | Rasterizer v2 fill + sorted-edges (dead here) | analytic coverage AA | F6 (same malloc issue) |
| 3397-3484 | Edge sort (quicksort+insertion) | sort by y0 | S4 (NaN) |
| 3485-3546 | stbtt__rasterize | windings to edges, sort, rasterize | F16 |
| 3547-3694 | add_point, tessellate quad/cubic, FlattenCurves | curve flattening, contour lengths | F16,S4 |
| 3695-3807 | Rasterize, FreeBitmap, Get/Make Glyph/Codepoint Bitmap | bitmap allocation/render wrappers | F13,F16,F23 |
| 3808-3880 | BakeFontBitmap_internal, GetBakedQuad | shelf bake + quad | F13,F17,S2 |
| 3881-3949 | Fallback stbrp packer (LIVE, no rect_pack) | shelf rect packing | F18,S2 |
| 3950-4010 | PackBegin/PackEnd/SetOversampling/SetSkipMissing | atlas context lifecycle | F7 |
| 4011-4148 | h/v prefilter, oversample_shift | box-filter oversampling | F19,S2 |
| 4149-4207 | GatherRects, MakeGlyphBitmapSubpixelPrefilter | rect sizing, prefiltered render | F7,S2 |
| 4208-4302 | RenderIntoRects, PackRects | render glyphs into packed rects | F8 |
| 4303-4390 | PackFontRanges/Range, GetScaledFontVMetrics, GetPackedQuad | top-level pack + quad (LIVE) | F5,F13 |
| 4391-4575 | SDF helpers: ray/bezier, crossings, cuberoot, cubic | winding + distance maths | F14 |
| 4576-4770 | GetGlyph/CodepointSDF, FreeSDF | analytic SDF bitmap | F14 |
| 4771-4842 | UTF8/UTF16 compare, GetFontNameString | name string extraction | F15 |
| 4843-4930 | matchpair/matches/FindMatchingFont_internal | family/subfamily matching | F15 |
| 4931-4972 | const-cast wrappers | public entry points | F1 (null data) |
| 4973-5078 | Version history + license | changelog, MIT/public domain | OK |

## Confirmed bugs
### [F1] No bounds checking anywhere on font data — arbitrary OOB read/write-adjacent crash on malformed font — Severity: High; Category: memory/untrusted input; Location: 1287-1318, 1384-1495, 1497-1588, 1675-1896, 2306-2671, 4823-4929
Evidence: `ttUSHORT(data+fontstart+4)`, `return ttULONG(data+loc+8);`, `numTables = ttUSHORT(data + cmap + 2);` — no file length is ever passed to any API (`stbtt_InitFont(info,data,offset)` has no size parameter).
Why wrong: every table offset/count (`cmap,loca,head,glyf,hhea,hmtx,kern,GPOS`, cmap segcounts, loca entries, glyph point counts, hmtx indices, name records) is trusted. A truncated file, bad offset, or crafted table walks reads arbitrarily far; glyph decoding also derives allocation sizes and then reads `*points++` (1719-1754) unbounded, and compound rendering writes via transformed vertices. This is documented upstream (7-10, todo "crashproof on bad data" line 23), so it is a known design limitation, but severity follows integration: fonts are shipped as `*.ttf` files (CMakeLists install rule found in grep) and are trivially replaceable/modded, and a corrupt install/truncated download reaches the same path.
Trigger: replace/corrupt one bundled .ttf (e.g. truncate to 100 bytes, or set cmap offset to 0x7fffffff), start game / resize font atlas.
Effect: segfault or info-leak-into-atlas (OOB bytes rendered as glyph coverage) during `PackFontRanges`; at minimum a hard crash with no error path.
Fix: treat fonts as trusted-only and document/enforce it (hash/size check at load in font.c), or vendor a bounds-checked fork / pass length and validate every table extent in InitFont + FindGlyphIndex + GetGlyphShapeTT. Minimal mitigation in-game: verify file size >= some sane minimum and magic/`stbtt_GetNumberOfFonts()>0` before Pack, and never load fonts from network/server content.

### [F2] CFF buffer given fake 512 MiB size, defeating the only bounds-checked parser; assert-only INDEX guards — Severity: Medium; Category: memory; Location: 1420, 1430-1431, 1261-1273, 1191-1203
Evidence: `info->cff = stbtt__new_buf(data+cff, 512*1024*1024); // @TODO this should use size from table (not 512MB)`; `topdict = stbtt__cff_index_get(topdictidx, 0);` with only `STBTT_assert(i >= 0 && i < count);` in index_get.
Why wrong: `stbtt__buf` helpers (1134-1189) are carefully clamped, but with size=512MiB the clamp never fires within a real file, so CFF dict/index/charstring parsing reads past EOF exactly like F1. Separately, if topdict INDEX count==0, index_get reads offsize past the 2-byte INDEX (get8 returns 0), calls `stbtt__buf_get(&b,0)` (assert-only n>=1 check, returns 0 in release), and returns an empty range at offset 2; dict lookup then finds no charstrings and InitFont fails at 1443 — so that sub-case is benign, not a dereference. Same assert-only pattern for `offsize` at 1198/1268: offsize>4 makes `stbtt__buf_get` shift/loop beyond 32 bits semantics and skip huge counts (clamped by seek, so mostly benign) but index offsets become garbage.
Trigger: any .otf/CFF font (or TTF with glyf table removed and crafted CFF) that is truncated or has empty topdict INDEX.
Effect: OOB read/crash in InitFont; in-game only if an OTF is ever shipped/loaded — current grep shows .ttf, hence Medium and partly subsumed by F1.
Fix: use real CFF table length from the directory entry (find_table should return length too); in `stbtt__cff_index_get` return empty buf if `i<0||i>=count||offsize<1||offsize>4`; check topdict non-empty before use.

### [F3] Compound glyph recursion has no depth/cycle limit — stack exhaustion — Severity: High; Category: crash/DoS; Location: 1813-1889, esp. 1860
Evidence: `comp_num_verts = stbtt_GetGlyphShape(info, gidx, &comp_verts);` inside `while(more)`, with no depth parameter anywhere in GetGlyphShape/GetGlyphShapeTT.
Why wrong: a glyph that (transitively) references itself, or a chain of thousands of compound glyphs, recurses until stack overflow; each level also mallocs/copies the accumulated vertex array (1874-1885, O(n^2) copying), so even non-crashing deep chains are a CPU/memory DoS. `gidx` is also not range-checked before recursion (GetGlyfOffset checks `>=numGlyphs` but see F4 for negative — gidx is uint16 here so non-negative).
Trigger: crafted/corrupt font where glyph A is compound referencing A (flags MORE_COMPONENTS optional), then any codepoint mapping to A is packed — font.c packs whole ranges at startup, so this fires on load, not on displaying that char.
Effect: stack-overflow crash / hang during atlas bake.
Fix: thread a depth counter through an internal GetGlyphShape (e.g. max 8-16, matching typical font limits) and return 0 beyond it; optionally cap total vertices.

### [F4] Negative glyph index / codepoint not rejected — OOB read before tables — Severity: Medium; Category: memory/edge case; Location: 1503-1507, 1610, 2306-2316
Evidence: `if (glyph_index >= info->numGlyphs) return -1;` (no `<0`); `if (unicode_codepoint < bytes-6) return ttBYTE(data+index_map+6+unicode_codepoint);`; HMetrics: `if (glyph_index < numOfLongHorMetrics) ... data+info->hmtx+4*glyph_index`.
Why wrong: glyph=-1 passes GetGlyfOffset and reads loca[-2]/loca[-4]; HMetrics with glyph=-1 (or numOfLongHorMetrics==0, then `4*(0-1)` in the else branch) reads before hmtx; cmap format 0 with codepoint=-1 satisfies `-1 < bytes-6` and reads before the glyph array. Formats 6/12/13 cast to uint32 and are safe for negative codepoints; format 4 with a negative codepoint necessarily returns 0 at `unicode_codepoint < start` (start>=0, 1553). Conversely HMetrics has no upper bound either: glyph>=numGlyphs (e.g. from a crafted cmap format 12 result) reads beyond hmtx, and CFF shape lookup relies on the assert-only index_get guard, unlike GetGlyfOffset.
Trigger: caller passes -1 (e.g. a failed lookup sentinel fed back in), or FindGlyphIndex returns a negative from format 12 (`start_glyph+codepoint-start_char` as uint32 returned as int can go negative for crafted cmap, 1578).
Effect: OOB read, garbage advance/bbox, possible crash; in-game GetPackedQuad path doesn't call these with user glyphs, so Medium.
Fix: `if (glyph_index<0||glyph_index>=info->numGlyphs) return -1;`, same guard in HMetrics (plus numOfLongHorMetrics==0), and `unicode_codepoint>=0` in format 0 / at FindGlyphIndex entry.

### [F5] PackFontRanges and GetScaledFontVMetrics ignore InitFont/GetFontOffset failure — use of half-initialised fontinfo — Severity: Medium; Category: ignored error; Location: 4326-4333, 4355-4361
Evidence: `stbtt_InitFont(&info, fontdata, stbtt_GetFontOffsetForIndex(fontdata,font_index));` return ignored; then GatherRects immediately calls Scale/FindGlyphIndex. Same pattern 4356.
Why wrong: if font_index is out of range, offset=-1, InitFont_internal sets `info->data/fontstart=-1` and find_table reads `data-1+4` etc. (F1 amplified); if InitFont fails early (1402) index_map/numGlyphs/svg/indexToLocFormat were never initialised (index_map is only set at 1469, svg at 1463), so FindGlyphIndex/GetGlyfOffset use stack garbage; if it fails at 1490 index_map=0 and FindGlyphIndex reads `data+0` as cmap format. `info` is a stack struct whose CFF bufs (charstrings/gsubrs/subrs/fontdicts/fdselect) are only initialised on some paths — InitFont_internal sets `info->cff` empty (1391) so `cff.size==0` gates most, but `info->userdata` is set by caller here, OK. GetScaledFontVMetrics additionally dereferences ascent/descent/lineGap unconditionally (4359-4361) unlike GetFontVMetrics which null-checks.
Trigger: font.c passing a bad index, or a font file that fails InitFont (missing table) — precisely the corrupt-font case where graceful failure matters; note font.c:260 does check PackFontRanges' return, but the crash happens inside before returning.
Effect: crash instead of the intended `ok==0` fallback; or garbage metrics.
Fix: `if (stbtt_GetFontOffsetForIndex(...)<0 || !stbtt_InitFont(...)) { free(rects); return 0; }` and in GetScaledFontVMetrics zero outputs + bail; null-check output pointers.

### [F6] Rasterizer scanline allocation unchecked (both versions); dimension validation absent — Severity: Medium; Category: memory/OOM; Location: 2934-2943, 3307-3324, 3491-3543
Evidence: v1 `scanline = STBTT_malloc(result->w, userdata);` then `STBTT_memset(scanline,0,result->w);` with no null check; v2 identical at 3308/3323. This game uses v1.
Why wrong: OOM (or result->w huge from a huge scale, making malloc fail / int overflow in `(result->w*2+1)*sizeof(float)` v2) -> null memset crash. Negative w/h: v1 `result->w>512` false so stack scanline used, memset with negative int converted to huge size_t -> smash; `while(j<result->h)` guards h but memset is inside, and w negative with h positive still crashes. `e[n].y0=...` sentinel (2940/3315) relies on caller allocating n+1 (3510 does) — fine internally.
Trigger: very large font size/atlas (OOM), or MakeGlyphBitmap with negative out_w from a caller computing x1-x0 on a degenerate box.
Effect: crash during bake; no partial-failure signal (Rasterize returns void).
Fix: `if(!scanline) return;` after malloc in both, and early-return in stbtt__rasterize/Rasterize if `result->w<=0||result->h<=0||!result->pixels`.

### [F7] PackBegin: no dimension/padding validation, memset ignores stride, oversample 0 allowed — Severity: Medium; Category: memory/logic; Location: 3958-3988, 3996-4004, 4224-4225
Evidence: `int num_nodes = pw - padding; nodes = STBTT_malloc(sizeof(*nodes)*num_nodes,...);`; `STBTT_memset(pixels, 0, pw*ph);` despite `stride_in_bytes`; PackSetOversampling accepts 0 (`if (h_oversample <= STBTT_MAX_OVERSAMPLE) spc->h_oversample = h_oversample;`).
Why wrong: (a) padding>pw => num_nodes negative => malloc size_t huge => NULL (handled, returns 0 — OK) but pw/ph negative similarly and `pw*ph` int overflow UB before memset; (b) with stride>pw only pw*ph bytes cleared, leaving stale garbage in row padding that bilinear filtering can sample at glyph edges; with stride<pw, memset overruns the buffer. In-game font.c:257 passes stride 0 (=pw) padding 1, so (b) is latent. (c) oversample=0 => GatherRects scale*0, rect w/h = padding-1, RenderIntoRects `recip_h=1.0f/0=inf`, xoff=inf/NaN, and prefilter guards `>1` skip — silently broken atlas rather than error. PackEnd (3990-3994) also doesn't null pointers, so double-PackEnd double-frees; PackBegin failure leaves spc fields untouched (stale pointers if context reused).
Trigger: API misuse / future call-site change; oversample 0 is a plausible "disable" guess by a caller.
Effect: heap overrun (stride<pw), edge bleeding (stride>pw), NaN quads (oversample 0), double-free.
Fix: validate `pw>0&&ph>0&&padding>=0&&padding<pw&&padding<ph`, clear per-row `for(y) memset(pixels+y*stride,0,pw)`, clamp oversample to >=1, null fields in PackEnd and on PackBegin failure.

### [F8] Missing-glyph sharing in RenderIntoRects is cross-range-unsafe and rects are mutated — Severity: Medium; Category: logic; Location: 4211, 4237-4241, 4277-4285
Evidence: `missing_glyph = j;` (index within current range) then in a later range `ranges[i].chardata_for_range[j] = ranges[i].chardata_for_range[missing_glyph];`; also `r->x += pad; r->w -= pad;` mutates caller's rects.
Why wrong: (a) `missing_glyph` is not reset per range and stores only `j`, so if range 2 is shorter than the j where range 1's missing glyph was, this copies from beyond range 2's chardata (OOB read/write of packedchar), and even in-bounds it copies a different range's entry — wrong xadvance/xoff if ranges differ in font_size (font.c packs FONT_RANGE_COUNT ranges, plausibly multiple sizes). It also only triggers when `r->was_packed && r->w==0 && r->h==0`, but GatherRects sets w=h=0 for skipped duplicates and the fallback packer happily "packs" 0x0 rects — with real stb_rect_pack behaviour may differ. (b) Mutating rects means calling RenderIntoRects twice (documented split-phase usage, 664-675) double-applies padding, shrinking/shifting glyphs each time. (c) If skip_missing is set, the `else if (spc->skip_missing) return_value=0;` branch (4279-4280) reports failure for intentionally skipped codepoints and never fills their chardata (left as whatever caller had; PackFontRanges zeroes x0..y1 only, xadvance/xoff remain uninitialised) — GetPackedQuad on a skipped char then advances by garbage.
Trigger: multi-range pack where a missing codepoint appears in an early range and another missing/duplicate in a later shorter/different-size range; or skip_missing enabled then rendering text containing an unsupported char (very plausible with chat/UTF-8 input).
Effect: OOB copy, wrong advance (text spacing jumps), garbage advance/quad for missing chars.
Fix: store missing glyph per-range (reset at range start, remember range index + copy from that range, rescale advance), don't mutate rects (use locals), and on skip fill chardata with zero advance/offsets and don't fail the whole pack (or document failure clearly).

### [F9] Type2 shape: unchecked malloc, leak on second-pass failure, missing return in CID subrs — Severity: Medium; Category: memory; Location: 2007-2008, 2270-2285
Evidence: `if (fdselector == -1) stbtt__new_buf(NULL, 0);` (result discarded, no return); `*pvertices = STBTT_malloc(count_ctx.num_vertices*sizeof(stbtt_vertex),...);` unchecked, then output pass writes through it; if second run_charstring fails, `*pvertices=NULL; return 0;` leaks the allocation. Also count==0 => malloc(0) may return NULL, then csctx_v writes if output pass somehow emits.
Why wrong: fdselector=-1 flows into `stbtt__cff_index_get(info->fontdicts,-1)` — assert-only guard, reads offsets at negative skip (seek clamps to size, so returns garbage/empty range rather than crashing cleanly) and get_subrs on that. OOM in GetGlyphShapeT2 is a null-write in stbtt__csctx_v (1930).
Trigger: CID-keyed OTF with glyph not in fdselect ranges; OOM during bake.
Effect: crash/garbage glyphs, leak per failed glyph.
Fix: `if (fdselector==-1) return stbtt__new_buf(NULL,0);`; check malloc, free on second-pass failure, handle num_vertices==0.

### [F10] GPOS bounds check after use; kern needle signed overflow; kerning-table negative length — Severity: Low; Category: memory/logic; Location: 2542-2548, 2376, 2346-2355
Evidence: `pairPosOffset = ttUSHORT(table+10+2*coverageIndex); ... pairValueCount = ttUSHORT(pairValueTable); if (coverageIndex >= pairSetCount) return 0;` — check after both reads. `needle = glyph1 << 16 | glyph2;` signed int shift overflow if glyph1>=32768 (UB, and negative glyphs). GetKerningTable: `if (table_length < length) length = table_length;` with table_length negative => loop `k<length` no-op, returns negative — benign but violates "returns how many written".
Why wrong: malformed GPOS coverage index reads pairPosOffset beyond subtable and dereferences table+that; kern overflow is UB though practically wraps.
Trigger: crafted GPOS; glyph ids >32767 in kern lookup (possible in large CJK fonts, numGlyphs up to 65535).
Effect: OOB read / wrong kerning. Dead in-game (no kern calls found).
Fix: move pairSetCount check before reading offset; `needle=((stbtt_uint32)glyph1<<16)|(glyph2&0xffff)` with glyph range check; clamp table_length>=0, null table check.

### [F11] SVG sentinel handling broken — Severity: Low; Category: logic/memory; Location: 1369-1382, 2678-2710
Evidence: InitFont sets `info->svg=-1`; GetGlyphSVG checks `if (info->svg == 0) return 0;` then calls FindSVGDoc which does `data + stbtt__get_svg(...)` and `ttUSHORT(svg_doc_list)` unconditionally.
Why wrong: first call with svg=-1 works via get_svg resolving to 0/table; but if no SVG table, get_svg sets svg=0 and FindSVGDoc (public API) still dereferences data+0 as numEntries and scans the font header as SVG records, possibly returning a bogus doc; GetGlyphSVG's check uses stale -1 vs resolved value and `*svg` is dereferenced without null check, returned length is unchecked ttULONG.
Trigger: calling FindSVGDoc directly on a font without SVG table (the common case).
Effect: garbage pointer/length returned to caller. Dead in-game.
Fix: in FindSVGDoc `int base=stbtt__get_svg(...); if(!base) return 0;` and validate svg out-pointer.

### [F13] Scale/bitmap/quad entry points: div-by-zero, NaN/Inf float->int UB, int overflow in w*h and pw*ph, unchecked indices — Severity: Low; Category: edge case; Location: 2661-2671, 2722-2737, 3733-3743, 3826, 3860-3878, 4364-4388, 4583-4613
Evidence: `return height / fheight;` (fheight can be 0 if ascent==descent in crafted font; unitsPerEm can be 0 at 2670); `STBTT_ifloor(x0*scale_x+shift_x)` with NaN/huge scale is UB float->int; `STBTT_malloc(gbm.w*gbm.h)` int product; Bake `memset(pixels,0,pw*ph)`, chardata coords cast through int16 into uint16 fields (3846-3849; packedchar same 4267-4270) — values 32768..65535 survive the double conversion modulo 65536, but atlas coords >65535 truncate; GetBakedQuad/GetPackedQuad `1.0f/pw` with pw=0 and `chardata+char_index` unchecked.
Why wrong: individually these need caller/font extremes; combined they mean a huge UI scale or crafted metrics produce UB/overflow instead of a clean failure. Negative scale flips ix0>ix1 giving negative w/h which flows into F6.
Trigger: font size 0/huge from config, crafted hhea/head, char_index from unmapped codepoint arithmetic in caller (font.c idx computation is outside this file — not verified).
Effect: crash, truncated/wrapped atlas coords (wrong glyphs sampled), inf/NaN quads.
Fix: guard fheight/unitsPerEm==0 return 0 scale; validate scale finite and bitmap dims in [0, 1<<15] before malloc using size_t; assert/clamp atlas dims <=32767 or widen fields; document char_index precondition.

### [F14] SDF: verts[i-1] at i=0, cubic segments ignored, unchecked allocations — Severity: Low; Category: memory/logic; Location: 4486-4499, 4611-4633, 4646-4674
Evidence: compute_crossings_x reads `verts[i-1]` for vline/vcurve with i starting 0; GetGlyphSDF loop reads `verts[i-1]` at 4650/4674; only vline/vcurve handled — vcubic (all CFF glyphs) contributes nothing to distance or winding; `data=STBTT_malloc(w*h); precompute=STBTT_malloc(num_verts*...)` unchecked, then written.
Why wrong: a shape whose first vertex is vline/vcurve (malformed or caller-built verts) reads verts[-1]; for OTF/CFF fonts SDF is silently all-outside (min_dist stays 999999, winding 0 => clamped 0) — feature silently not working. Negative padding shrinks/inverts w/h and returns negative reported dims (the pixel loops then do not run, so no write from that alone); negative scale similarly inverts the box. acos argument at 4562 unclamped: FP error can push it outside [-1,1] => NaN roots => NaN distances (val comparisons false, cast NaN to uchar UB-ish).
Trigger: SDF on CFF font; padding<0; OOM. Dead in-game.
Fix: start loops at i=1 / track prev vertex; handle or reject vcubic; check mallocs and w/h>0; clamp acos arg.

### [F15] Name matching: odd-length UTF16 and surrogate read past end; head table assumed present — Severity: Low; Category: memory; Location: 4782-4811, 4898-4900, 4823-4841
Evidence: loop `while(len2){ ch=s2[0]*256+s2[1]; ... s2+=2; len2-=2; }` — len2==1 reads s2[1] OOB and len2 goes -1 (loop continues, since `while(len2)` true for negative: unbounded read until mismatch); surrogate branch reads s2[2],s2[3] without checking len2>=4 and doesn't validate low surrogate. `hd=find_table(...,"head"); ttUSHORT(fc+hd+44)` with hd possibly 0 reads font header as macStyle. GetFontNameString dereferences *length unchecked and returns pointer+length with no validation against file size (F1).
Trigger: crafted name table with odd slen; FindMatchingFont with flags on font lacking head.
Effect: OOB read, potentially long scan. Dead in-game.
Fix: `while(len2>=2)`, require len2>=4 for surrogate and validate ch2 range, check hd!=0, null-check length.

### [F16] FlattenCurves/Rasterize assume first vertex is vmove and positive scale — Severity: Low; Category: memory/logic; Location: 3619-3685, 3696-3701
Evidence: contour counting counts vmoves; emit pass starts `n=-1` and writes `(*contour_lengths)[n]` at 3656 (guarded n>=0) but final `(*contour_lengths)[n]=...` at 3684 unguarded — if vertices exist but none is vmove, n stays -1... actually n==0 contours returns early at 3633, so this needs vmoves counted but... if first vertices are vline before first vmove, points are emitted into contour -1's region and start/num_points accounting corrupts contour_lengths (first contour length includes pre-move points, rasterize then treats them as part of first contour). Rasterize: `scale = scale_x>scale_y?scale_y:scale_x; flatness/scale` — scale 0 => inf flatness => no subdivision (blocky) or NaN if flatness 0; negative scale inverts flatness sign but squared later, mostly benign. Tessellation recursion depth capped 16 (3564/3591) but at cap returns without adding endpoint (curve) — missing segment endpoint can leave contour open; cubic same.
Why wrong: stbtt_Rasterize is public and takes caller vertices; glyph-derived vertices always start with vmove, so in-game risk is minimal.
Trigger: direct Rasterize call with hand-built/malformed vertices, scale 0.
Effect: wrong contour lengths -> rasterizer reads points beyond contour (within allocation) / garbled fill.
Fix: ignore/skip vertices before first vmove; guard scale<=0 or non-finite; add endpoint at recursion cap.

### [F17] BakeFontBitmap: glyph at least as wide as bitmap overwrites adjacent rows / heap — Severity: Medium; Category: memory; Location: 3839-3845
Evidence: `if (x + gw + 1 >= pw) y = bottom_y, x = 1;` then only a vertical fit check (3841) and asserts (3843-3844) before `stbtt_MakeGlyphBitmap(&f, pixels+x+y*pw, gw,gh,pw, ...)`.
Why wrong: resetting x=1 does not make a wide glyph fit. gw>=pw writes past each row's stride into following rows (clobbering other glyphs), and gw sufficiently larger than pw (roughly >2*pw given the one-row vertical margin) writes past the allocation. The vertical check has no horizontal counterpart.
Trigger: BakeFontBitmap with small pw / large pixel_height so one glyph's gw>=pw. Dead in-game (only Pack API used), hence Medium.
Effect: atlas corruption, possible heap overrun; assert abort in debug instead of the documented negative return.
Fix: `if (gw + 1 >= pw) return -i;` (after the row reset, require 1+gw<=pw) before rendering.
### [F18] Fallback shelf packer packs rects wider than the atlas; RenderIntoRects then writes outside it — Severity: High; Category: memory; Location: 3929-3945, 4237-4255
Evidence: stbrp_pack_rects: `if (con->x + rects[i].w > con->width) { con->x = 0; con->y = con->bottom_y; } if (con->y + rects[i].h > con->height) break; rects[i].was_packed = 1;` — no `rects[i].w > con->width` rejection. RenderIntoRects then renders width `r->w - h_oversample + 1` at `spc->pixels + r->x + r->y*stride` with stride=pw in-game.
Why wrong: this fallback is the live packer (no stb_rect_pack.h). A glyph rect wider than pw-padding is marked packed at x=0 (r.x=padding after 4238) and rasterized with out_w extending past pw, spilling into subsequent atlas rows and, for a sufficiently wide glyph or one near the bottom, past the bitmap allocation. Real stb_rect_pack would leave it unpacked and PackFontRanges would return 0. Negative rect w/h from a degenerate scale are likewise "packed" and reach the renderer (see F6).
Trigger: font size large relative to atlas (config/UI scale/font swap) so a single glyph exceeds atlas width; fires during PackFontRanges at bake time.
Effect: heap/atlas corruption or crash instead of graceful pack failure.
Fix: in stbrp_pack_rects, leave rects with `w>con->width || h>con->height || w<0 || h<0` unpacked (was_packed=0, continue); ideally also validate in RenderIntoRects that r.x+r.w<=spc->width and r.y+r.h<=height before writing.
### [F19] Prefilter kernel wider than STBTT_MAX_OVERSAMPLE stack-overflows its buffer — Severity: Medium; Category: memory; Location: 4013-4022, 4075-4084, 4185-4202
Evidence: `unsigned char buffer[STBTT_MAX_OVERSAMPLE];` (8 by default) then `STBTT_memset(buffer, 0, kernel_width);` in both prefilters; public MakeGlyphBitmapSubpixelPrefilter passes caller `prefilter_x/prefilter_y` unchecked whenever >1 (4198-4202).
Why wrong: PackSetOversampling clamps to STBTT_MAX_OVERSAMPLE, but the public prefilter API and split-phase ranges[i].h_oversample/v_oversample (unsigned char, set by caller if GatherRects is bypassed) do not. kernel_width=9..255 memsets past the 8-byte stack buffer; the `i & STBTT__OVER_MASK` indexing also assumes kernel<=max.
Trigger: MakeCodepoint/GlyphBitmapSubpixelPrefilter with oversample 16 (a plausible quality guess), or RenderIntoRects with hand-set range oversample >8. Dead in current in-game path, hence Medium.
Effect: stack corruption/crash.
Fix: clamp/reject prefilter_x/y to [1,STBTT_MAX_OVERSAMPLE] in MakeGlyphBitmapSubpixelPrefilter and RenderIntoRects; assert kernel_width<=STBTT_MAX_OVERSAMPLE in both prefilters.
### [F20] GetGlyphShapeTT reads vertices[m] (one past allocation) for a contour starting with a lone/last off-curve point — Severity: Medium; Category: memory/logic; Location: 1699-1713, 1767-1787
Evidence: `m = n + 2*numberOfContours; vertices = malloc(m*sizeof(...)); off = m - n;` then at a contour start with start_off, unconditionally reads `vertices[off+i+1].type/.x/.y` (1778-1785).
Why wrong: if the contour's first point is also the glyph's last point (i=n-1, e.g. a single off-curve point contour at the end), off+i+1==m: a one-vertex heap OOB read whose garbage type/coords decide sx,sy and whether ++i skips a point. If the single-point off-curve contour is in the middle, i+1 is the next contour's first point: it is consumed as this contour's start, ++i plus the loop increment skips the next contour's move (next_move no longer equals i), merging contours.
Trigger: crafted/corrupt TTF glyph with a one-point off-curve contour (or last contour starting off-curve at the final point), packed at startup.
Effect: heap OOB read, garbage/missing contour, garbled glyph; ASan failure.
Fix: track the current contour's end index; only peek i+1 if it is inside the same contour, otherwise treat the lone off-curve point as its own start (sx=x,sy=y) without consuming the next point.
### [F21] GetFontOffsetForIndex accepts negative index for TTC — Severity: Low; Category: memory/edge case; Location: 1320-1337
Evidence: TTC branch checks only `if (index >= n) return -1; return ttULONG(font_collection+12+index*4);`.
Why wrong: index=-1 reads the font-count field at +8 and returns it as an offset; index<=-4 reads before the buffer. A plain font correctly returns -1 for any non-zero index, so the TTC path is inconsistent with the documented contract (705-710). In-game index is literal 0, hence Low.
Trigger: caller passes -1 sentinel / computed index into a .ttc.
Effect: bogus offset fed to InitFont (see F5) or OOB read.
Fix: `if (index < 0 || index >= n) return -1;`
### [F22] ttLONG/ttULONG signed-shift overflow UB for top byte >=0x80 — Severity: Low; Category: UB; Location: 1289-1290
Evidence: `return (p[0]<<24) + (p[1]<<16) + (p[2]<<8) + p[3];` in both, with p[0] promoted to signed int.
Why wrong: p[0]>=128 makes p[0]<<24 overflow signed int (UB) before conversion to the unsigned/signed return type; the additions can likewise overflow. Practically wraps on gcc/clang, but it is UB on every crafted table offset/count with the top bit set and on kern straw values for glyph1>=32768 (2379), and UBSan will flag it during fuzzing (suggestion 4).
Trigger: malformed font offsets, large glyph IDs in kern lookup.
Effect: UB; in practice wrapped offsets feeding F1.
Fix: cast first: `((stbtt_uint32)p[0]<<24) | ((stbtt_uint32)p[1]<<16) | ...`, with ttLONG reinterpreted from the uint32 result.
### [F23] Rasterize leaves output untouched on no-contour/flatten/edge-alloc failure — uninitialised bitmap returned — Severity: Low; Category: memory/logic; Location: 3510-3511, 3627-3633, 3696-3707, 3742-3751
Evidence: FlattenCurves returns NULL when no vmove (3633) or on malloc failure; stbtt__rasterize returns silently if the edge malloc fails (3511); stbtt_Rasterize then does nothing (3702). GetGlyphBitmapSubpixel's pixels are plain STBTT_malloc (3743), never cleared.
Why wrong: a glyph with a non-empty header bbox but zero contours (or a shape/flatten OOM) yields a w*h bitmap of uninitialised heap contents returned as if rendered; MakeGlyphBitmap into a reused atlas region likewise leaves stale pixels (PackBegin's initial memset masks this on first pack only), and the prefilter path then filters the stale data. No error is signalled (void return).
Trigger: crafted glyph (contours=0, bbox non-zero), OOM during bake, re-render into a used atlas.
Effect: garbage/info-leaking glyph pixels, stale-glyph artefacts.
Fix: clear result->pixels (stride*h) in stbtt_Rasterize when windings==NULL and in stbtt__rasterize on edge-alloc failure, or calloc in GetGlyphBitmapSubpixel.

## Suspected issues / needs runtime test
### [S1] Compound-glyph transform maths likely wrong for scaled/rotated components — Severity: Medium (suspected); Category: logic; Location: 1855-1872
Evidence: `m=sqrt(mtx0^2+mtx1^2); n=sqrt(mtx2^2+mtx3^2); v->x=m*(mtx0*x+mtx2*y+mtx4);` and same formula applied to cx,cy including translation mtx4/mtx5; cx1,cy1 (cubic) never transformed.
Why suspected: TrueType component transform should be x' = mtx0*x+mtx2*y+mtx4 (with m/n being the F2DOT14 scale compensation only in a specific formulation where matrix entries are pre-divided); as written, a pure scale s gives x'=s*(s*x+tx) — squared scale and scaled translation — which would visibly misplace scaled accents. But many fonts use identity/translation-only components (m=n=1, correct), so this may rarely fire; upstream has shipped this for years, suggesting either the m/n convention is intended per spec's "scale" handling or affected fonts are rare. Control-point translation is correct only because cx,cy are absolute coordinates here (they are), but for vline/vmove cx=cy=0 becomes cx'=m*mtx4 — harmless unless later code treats cx of a line as meaningful (SDF/flatten don't). Test: font with WE_HAVE_A_SCALE compound glyph (e.g. scaled accent), render vs reference (FreeType) and compare bbox/bitmap.
Fix if confirmed: apply plain affine to x,y,cx,cy,cx1,cy1 without m/n factors (or verify spec formula).

### [S2] Prefilter/atlas-size assumptions: kernel wider than glyph, non-zero tail assert, uint16 atlas coords — Severity: Low (suspected); Category: logic; Location: 4013-4135, 4173-4174, 4267-4270
Evidence: h_prefilter `safe_w=w-kernel_width`, tail loop asserts `pixels[i]==0`; GatherRects w=x1-x0+padding+oversample-1 can be <=0 for empty glyphs with padding 0 (space: box 0, w=oversample-1; oversample1+padding0 => w=0, h=0, then RenderIntoRects treats as missing-glyph duplicate and copies another char's data — space gets a visible glyph/advance of missing char!).
Why suspected: in-game padding=1 (font.c:257) so space gets 1x1 rect and renders empty — fine. With padding 0 the space/missing conflation is real but that config isn't used. Prefilter tail-zero assumption holds because MakeGlyphBitmap renders into zeroed atlas with reduced w/h; if atlas region was previously used (re-pack into same bitmap without clearing — PackBegin memsets, but split-phase re-render doesn't), stale pixels break the assert in debug and bias filter in release. Test: PackBegin padding 0, pack space+missing, compare advances; re-render ranges twice into same atlas with oversample 2 and diff.
Fix: distinguish empty-but-valid glyphs from missing duplicates (track separately), or require padding>=1.

### [S3] hheap free-list reuse ignores allocation size; alignment — Severity: Low (suspected); Category: memory; Location: 2771-2796
Evidence: `if(hh->first_free){p=hh->first_free;...return p;}` regardless of requested size; chunk payload offset `sizeof(chunk)+size*remaining` — alignment depends on malloc alignment and size multiple.
Why suspected: only ever used for stbtt__active_edge (one size) in both rasterizers, so reuse is size-correct today; active_edge contains pointers/floats and size is presumably multiple of alignment. Fragile if reused. Test: static assert / ASan run of bake.
Fix: assert size matches first allocation, or store size in heap.

### [S4] NaN/Inf coordinates poison sort and tessellation — Severity: Low (suspected); Category: robustness; Location: 3398-3484, 3556-3616
Evidence: compare is `(a->y0<b->y0)`; NaN y0 breaks strict-weak-ordering, but the partition loops stop on NaN because `!STBTT__COMPARE(...)` is true when a comparison with NaN is false, so no sentinel walk-off is evident — the result is merely unsorted edges/garbled fill. Tessellation `dx*dx+dy*dy>flatness_squared` false for NaN => curve collapsed to endpoint.
Why suspected: glyph coords are int16 and scales finite in normal use, so NaN requires NaN scale/shift from caller (see F13) or S1 overflow. Test: Rasterize with shift_x=NaN under ASan.
Fix: validate finite scale/shift/flatness at Rasterize entry (F16 fix covers).

### [S6] cmap format 4 binary search trusts segcount/searchRange/entrySelector consistency — Severity: Low (suspected); Category: memory; Location: 1517-1561
Evidence: search pointer arithmetic driven entirely by header fields; `search-=2` then reads `data+search+searchRange*2` in loop.
Why suspected: with inconsistent fields (crafted font) search can leave the cmap table — subsumed by F1, listed separately because even a font with valid table offsets but inconsistent cmap header (plausible corrupt-font case) triggers it. Test: fuzz InitFont+FindGlyphIndex with mutated cmap under ASan (also validates F1/F4 fixes).
Fix: clamp item<segcount and validate searchRange/entrySelector/rangeShift relations, or linear scan with bounds.

## Gameplay / physics / feel risks
N/A for physics/gameplay simulation — this is font parsing/rasterization. Feel/UI risks are text-specific: F8 (missing-char advance garbage/wrong spacing in chat), S2 (space glyph conflation if padding changes), F13 (wrapped atlas coords at very large UI scale), and F5/F1 (crash instead of fallback font if a font file is corrupt). Atlas bake is presumably load-time, so hot-path cost is GetPackedQuad only (trivial); bake-time O(n^2) compound copying (F3) and per-glyph mallocs could hitch if fonts are re-baked on resize/settings change — not verified in font.c beyond the grep hits.

## Suggestions (not bugs)
1. Check whether upstream has a release newer than vendored 1.26 and update if so, or pin + record provenance/hash of 1.26. Benefit: free fixes. Risk: behaviour changes in packing/rasterization need visual regression check. Effort: low-medium.
2. Add a font-load validation wrapper in font.c: file size bounds, magic check, `stbtt_GetNumberOfFonts`, check PackFontRanges return (already done at font.c:260) and fall back to an embedded font. Benefit: converts F1/F5 crashes into graceful degradation for corrupt installs. Effort: low.
3. Consider including stb_rect_pack.h before stb_truetype.h for much better atlas utilization than the fallback shelf packer (3886-3949), or keep shelf packer deliberately and size atlases accordingly. Benefit: smaller atlas / more glyphs. Risk: layout changes, need re-test. Effort: low.
4. Fuzz the exact live path (PackBegin+PackFontRanges+GetPackedQuad, v1) with mutated shipped fonts under ASan/UBSan in CI. Benefit: empirical coverage of F1/F3/F4/S6. Effort: medium, high value.
5. Define STBTT_assert to a logging/abort-or-recover hook in debug builds so assert-only invariants (F2, rasterizer) are visible during development rather than silent in release. Effort: low.
6. Cache glyph index lookups / avoid re-baking whole ranges on minor UI scale changes if profiling shows bake hitches (docs 240-248 note allocation-heavy design). Effort: medium; only if measured.

## Cross-file checks
- stb_truetype.c:21-22 — `STB_TRUETYPE_IMPLEMENTATION` + `STBTT_RASTERIZER_VERSION 1`: establishes live rasterizer v1, v2/SDF dead. (grep hit only, file not read whole)
- font.c:83,186,218,221,256-261,340-352,472-473 — packedchar usage, `PackBegin(&spc,temp_bitmap,f.w,f.h,0,1,NULL)`, `ok=PackFontRanges(...)`, `PackEnd`, `GetPackedQuad(...,1)`: establishes live API surface, stride=0/padding=1 (relevant F7/F8/S2), return value checked by caller (F5). Font file origin/loading and idx computation were beyond grep cap — not verified.
- No `stb_rect_pack` hits anywhere in src: fallback packer is live.
- CMakeLists.txt:730-732 — installs `fonts/*.ttf`: fonts are external files, replaceable (F1 severity).
- Arithmetic check: PackBegin memset example pw=512,ph=512,stride=1024 clears 262144 of 524288 bytes (F7); CFF fake size = 536870912 (F2).

## Coverage statement
Read all 5078 lines in four sequential chunks (1-1600, 1601-3200, 3201-4800, 4801-5078), including docs, samples, interface, both rasterizers, SDF and name matching. Cross-file: one batched grep only (symbols above), no other file read whole. Could NOT verify: how font.c loads font bytes (path, size checks, whether server/mod content can supply fonts), atlas dimensions/font sizes/range contents, char_index bounds at GetPackedQuad call sites, compiler flags (NDEBUG/assert behaviour, sanitizers), or runtime behaviour of S1/S5 with the actual shipped fonts. F12 placeholder removed in verification pass 1; numbering otherwise unchanged, missed findings appended as F17-F23.

## Verification pass 1
- Source lines re-read: 5078; findings checked: 21 original (F1-F11,F13-F16,S1-S6) plus F12 placeholder; corrections: (1) removed F12 placeholder stub and its coverage-table/coverage-statement refs; (2) F2 heading/severity and empty-INDEX sub-claim corrected (benign empty range, InitFont then fails at 1443); (3) F4 format-4 negative codepoint necessarily returns 0, added missing HMetrics upper-bound; (4) F5 early InitFont failure leaves index_map/numGlyphs/svg/indexToLocFormat uninitialised, not merely 0; (5) F13 atlas-coord truncation threshold is >65535, not >32767; (6) F14 negative padding inverts dims but pixel loops do not run, no write from that alone; (7) S4 NaN sort partition stops on NaN, no sentinel walk-off evident; (8) S5 removed with its table/gameplay refs (see below); (9) suggestion 1 no longer asserts a post-1.26 upstream release exists. Verdict/coverage ID refs updated for the missed findings.
- False positives removed/downgraded: S5 removed — v1 winding fill draws disjoint intervals, so per-subsample coverage of a pixel is <=max_weight and the 5/15-subsample total <=255, no modulo-256 wrap for valid sorted edges; F2 downgraded High->Medium (CFF path not live with shipped .ttf, partly subsumed by F1).
- Missed findings added: F17 (BakeFontBitmap glyph wider than bitmap), F18 (fallback packer packs rect wider than atlas, live-path overrun), F19 (prefilter kernel >STBTT_MAX_OVERSAMPLE stack overflow), F20 (GetGlyphShapeTT vertices[m] OOB read / contour merge), F21 (negative TTC font index), F22 (ttLONG/ttULONG signed-shift UB), F23 (Rasterize leaves output untouched/uninitialised on failure).
- Coverage fixes: none needed for tiling — table already tiles 1..5078 contiguously with ranges matching source; only finding-ID references in rows were corrected/added as above. Cross-file grep re-checked: font.c:257 PackBegin stride 0 padding 1, font.c:260-261 PackFontRanges checked + PackEnd, font.c:352/473 GetPackedQuad, stb_truetype.c:21-22 implementation + rasterizer v1, no stb_rect_pack hits outside the header, src/CMakeLists.txt:732 installs *.ttf.
- Remaining unverified: how font.c loads font bytes (size/magic checks, mod/server fonts), atlas dimensions/font sizes/range contents (F18 trigger threshold in practice), char_index bounds at GetPackedQuad sites, compiler flags (NDEBUG/sanitizers), S1 compound-transform spec behaviour and S2 padding-0 space conflation at runtime with shipped fonts; no ASan/fuzz run performed.
