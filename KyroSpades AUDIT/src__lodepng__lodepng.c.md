# Audit: src/lodepng/lodepng.c
- Lines/bytes: 6993 lines, 301994 bytes. Vendored LodePNG 20230410 (lines 1-47), not game-authored code: a single-file PNG/zlib/deflate decoder+encoder, ancillary-chunk handling, color conversion, and an inactive-in-C C++ wrapper.
- Role in this game (from cross-file grep): compiled into the client; game code calls only `lodepng_decode32` for textures/HUD/custom-block textures and `lodepng_encode32_file` for screenshots. Thus the reachable attack surface is chiefly untrusted/custom PNG decoding to RGBA8 plus screenshot encoding; most other public APIs are latent library risk.
- Overall risk verdict: **Moderate, one High DoS issue in the reachable decoder path (21 confirmed F1-F21, 5 suspected after verification pass 1).** The core Huffman/inflate/PNG parsing is mature and generally bounds-checked, but decompressed IDAT size is not capped to the predicted size, several OOM/error paths silently corrupt output or leave inconsistent sizes, and a number of public-API edge cases (invalid color modes, zero/empty inputs, repeated cleanup, >4GiB/overflow arithmetic) are unsafe. No confirmed remotely-triggerable memory-corruption in normal `decode32` of a malformed PNG was found in static reading.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-47 | License, version, includes, MSVC pragmas | Vendored identification and compile-time feature includes | OK; integration note S6 |
| 48-143 | Allocators, inline/restrict, memcpy/memset/strlen, min/max | `lodepng_malloc/realloc/free`, optional `LODEPNG_MAX_ALLOC`, byte loops | F3 context, Sug4 |
| 144-213 | Overflow helpers and error macros | add/mul/gt overflow checks, `ERROR_BREAK` family | Mostly OK |
| 214-321 | `uivector`, `ucvector`, string helpers | Dynamic arrays/strings used everywhere | F3, F4 |
| 322-403 | 32-bit endian helpers, file IO | `lodepng_load_file/save_file`, filesize | F2, F18 |
| 404-586 | Bit writer/reader, `reverseBits` | DEFLATE bit packing; bounded `ensureBits9/17/25/32` | F4 (writer OOM) |
| 587-836 | DEFLATE constants, HuffmanTree table/build | Length/distance tables, two-level lookup, canonical codes | S4 |
| 837-1034 | Boundary-package-merge, frequencies | Length-limited Huffman code lengths for encoder | F4, F16 |
| 1035-1087 | Fixed trees, `huffmanDecodeSymbol` | Fixed lit/dist trees and symbol decode | OK |
| 1088-1434 | Inflater | Dynamic/fixed/stored blocks, `lodepng_inflate`, custom inflate hook | F1, F6 |
| 1435-2131 | Deflator | LZ77 hash chains, dynamic/fixed/stored deflate, `lodepng_deflate` | F4, F5, F21, S2 |
| 2132-2360 | Adler32, zlib wrapper, compress/decompress settings | Header/FDICT checks, custom zlib hooks, defaults | F1, F5, F17 |
| 2361-2699 | CRC32 slicing-by-8 tables/function | PNG chunk CRC | OK |
| 2700-2895 | Reversed bitstream, chunk helpers | Chunk length/type/next/find/append/create | F8, F12 |
| 2896-3111 | Color validity/mode/palette, raw size, pixel-overflow | Mode init/copy/clear/add, bpp, decoder overflow guard | F15 |
| 3112-3358 | Unknown/text/iText/ICC storage, `LodePNGInfo` init/cleanup/copy | Ancillary ownership management | F9, F10 |
| 3359-3924 | ColorTree and color conversion | RGBA8/16 pixel get/put, `lodepng_convert`, `convert_rgb` | F7, F15 |
| 3925-4238 | Color stats and auto-choose color | Encoder auto palette/gray/key selection | F13, F19 |
| 4239-4299 | Paeth predictor, Adam7 pass values | Filter predictor and pass geometry | F8, S1 |
| 4300-4711 | Inspect, unfilter, Adam7 deinterlace, post-process | IHDR validation, filters 0-4, padding removal | F20, S1 |
| 4712-5107 | PLTE/tRNS and ancillary chunk readers | bKGD/tEXt/zTXt/iTXt/tIME/pHYs/gAMA/cHRM/sRGB/iCCP/sBIT | F1, F11, S5 |
| 5108-5161 | `lodepng_inspect_chunk` | Single-chunk dispatch and CRC check | F11 |
| 5162-5462 | `decodeGeneric`, decode APIs, decoder settings | Chunk loop, IDAT gather, inflate, unfilter, convert | F1, F7, F11 |
| 5463-5492 | State init/cleanup/copy | Owns raw/png info | F9, F10 |
| 5493-5828 | Encoder chunk writers | IHDR/PLTE/tRNS/IDAT/IEND and ancillary writers | F8, F14 context |
| 5829-6087 | Filter scanline and strategies | Fixed/minsum/entropy/predefined/brute-force filtering | F14 |
| 6088-6231 | Padding bits, Adam7 interlace, preprocess scanlines | Encoder scanline preparation | F8 |
| 6232-6598 | Unknown-chunk emit, ICC checks, `lodepng_encode` | Auto-convert, chunk ordering/output, cleanup | F8, F13 |
| 6599-6657 | Encode memory/file wrappers, encoder settings | `encode32/24`, file output | F2, F8 |
| 6658-6791 | Error-text table | Human-readable codes | Minor gaps, Sug6 |
| 6792-6993 | C++ wrapper | vector/State/decode/encode wrappers | F9, F10, S6 |

## Confirmed bugs
### [F1] IDAT decompression is not capped to predicted size (decompression bomb) — Severity: High; Category: DoS/memory, untrusted input
Location: 2233-2241, 5193-5195, 5329-5348, 5453-5459.
Evidence: `ucvector_resize(&v, *outsize + expected_size); v.size = *outsize;` then inflate; afterwards only `if(!state->error && scanlines_size != expected_size) state->error = 91;`. Default `max_output_size = 0` (unlimited, 2351) and `decode32` does not change it.
Why wrong: `expected_size` is used only as a reserve hint, never as `max_output_size`. A 1x1 PNG whose IDAT is a highly compressible stream of gigabytes of zeros is fully inflated (allocating/touching all of it) before the size mismatch is noticed. The reserve itself also attempts an allocation sized purely from IHDR dimensions; its failure is ignored (not itself memory-unsafe, since `v.size` is reset at 2236, but the huge attempt can OOM/overcommit before inflate even starts).
Trigger: custom/mod texture PNG, tiny file, IHDR 1x1, IDAT deflate stream expanding to several GB.
Effect: game hang/OOM-kill on texture load. Related amplification: ancillary iCCP is still parsed by `decode_memory` (only text/unknown remembering are disabled, 5408-5409); each iCCP may decompress up to 16MB (5454) and duplicate iCCP chunks repeat the work.
Suggested fix: in `decodeGeneric`, copy zlib settings and set `max_output_size = expected_size` (unless caller set a smaller cap); treat reserve failure as error 83 when `expected_size` is large; consider skipping iCCP/ancillary parsing for texture loads.

### [F2] `lodepng_save_file` ignores write/close errors — Severity: Medium; Category: ignored error
Location: 394-401.
Evidence: `fwrite(buffer, 1, buffersize, file); fclose(file); return 0;`
Why wrong: short write (disk full, quota, NFS error) and fclose flush failure are reported as success.
Trigger/effect: screenshot via `lodepng_encode32_file` (main.c:2265) on a full disk: game logs success, file is truncated/corrupt.
Suggested fix: check `fwrite(...) != buffersize` and `fclose(file) != 0`, return 79.

### [F3] `ucvector_resize` commits size before allocation succeeds; reserve size can wrap — Severity: Medium; Category: memory/OOM state
Location: 269-286; downstream 5501-5507, 2855-2862, 6588-6597, 6818-6827.
Evidence: `p->size = size; return ucvector_reserve(p, size);` and `newsize = size + (p->allocsize >> 1u);` with no overflow check.
Why wrong: on realloc failure `size > allocsize`. Callers that then publish `outv.size` (encode cleanup, 6594-6595) hand back an outsize larger than the allocation; the C++ decompress/compress/encode wrappers (6823-6826, 6842-6845, 6937-6940, 6957-6960; unlike decode, which checks `!error`) copy `&buffer[buffersize]` even on error, turning this into an OOB read. Separately, `size` near `SIZE_MAX` wraps `newsize` to a small allocation that "succeeds", after which callers write `size` bytes. `uivector_resize` (230-243) has the same unchecked `size*sizeof(unsigned)` and growth addition.
Trigger: allocation failure during screenshot encode / chunk append; or a huge size request.
Suggested fix: reserve first, assign size only on success; overflow-check with `lodepng_addofl/mulofl` and return failure.

### [F4] Encoder OOM paths silently truncate/corrupt or crash — Severity: Medium; Category: ignored OOM
Location: 424-433, 894-914, 1460-1481, 1776-1798, 1971-2004.
Evidence: `/*TODO: this ignores potential out of memory errors*/` in `WRITEBIT` (`return` from the void writer only); `addLengthDistance`: `/*TODO: return error when this fails*/` and drops the length/distance quad; `bpmnode_sort`: `mem = lodepng_malloc(...);` never checked before writing `b[k] = ...`.
Why wrong: under OOM, deflate output is a truncated/invalid stream yet `deflateDynamic/Fixed` return 0, so a corrupt PNG is written as a successful screenshot; `bpmnode_sort` null-derefs instead.
Suggested fix: thread an error flag through `LodePNGBitWriter`/`writeBits*`/`addLengthDistance` and check it in deflate functions; make `bpmnode_sort` return an error.

### [F5] Empty deflate input: division by zero (fixed) and empty stream (stored) — Severity: Medium; Category: edge case/crash
Location: 1738-1769, 2068-2107, 2249-2284.
Evidence: btype 1 sets `blocksize = insize;` then `numdeflateblocks = (insize + blocksize - 1) / blocksize;` — `insize==0` divides by zero. btype 0: `numdeflateblocks = (0 + 65534) / 65535 = 0`, writes no block at all, so `lodepng_zlib_compress` of empty data yields header+Adler only, which its own inflater rejects.
Trigger: public `lodepng_deflate/zlib_compress` with `insize=0` and btype 0/1 (not reachable from screenshot encode, where data is non-empty).
Suggested fix: special-case empty input to one final empty block for every btype; guard `blocksize==0`.

### [F6] Stored-block inflater rejects an exactly-terminating empty block; validates after resizing — Severity: Low; Category: logic/edge case
Location: 1346-1379.
Evidence: `if(bytepos + 4 >= size) return 52;` — a final stored block with `LEN=0` ending exactly at the buffer end (`bytepos+4 == size`) is valid DEFLATE but rejected. Also `ucvector_resize(out, out->size + LEN)` happens before `if(bytepos + LEN > size) return 23;`, leaving `out->size` enlarged on error, and `max_output_size` is only checked by the caller after the copy.
Suggested fix: use `bytepos + 4 > size`; bounds/max check before resize, roll back size on error.

### [F7] Decoder does not validate requested raw color mode: heap overflow via `decode_memory` — Severity: Medium; Category: memory/API validation
Location: 5368-5395, 3795-3867, 3450-3459, 3060-3068, 3876-3924.
Evidence: conversion gate is only `if(!(RGB||RGBA) && !(bitdepth == 8)) return 56;`. So `lodepng_decode_memory(..., LCT_RGB, 1)` is allowed: output size is computed at 3 bits/pixel (38 bytes for 100px) but `rgba8ToPixel` treats any non-8 RGB as 16-bit and writes 6 bytes/pixel (600 bytes). Invalid colortypes with bitdepth 8 (e.g. 5, 255) are also allowed and produce uninitialized output with success. `lodepng_convert` likewise never calls `checkColorValidity`; bitdepth >=32 gives shift UB at 3447/3539/3816 (`1u << bitdepth`), grey bitdepth 0 divides by `highest==0` at 3542/3626, and `lodepng_convert_rgb` divides by `(1u<<bitdepth)-1` at 3881 (bitdepth 0) and shifts by `16-bitdepth` at 3882 (UB for output bitdepth >16).
Trigger: API caller (not current game code, which uses decode32) passing an unsupported mode; also the unsupported-conversion return at 5384 does not set `state->error` and leaves `*out` allocated.
Suggested fix: `checkColorValidity(state->info_raw...)` in `lodepng_decode` and both modes in `lodepng_convert`; set error and free/null `*out` on the 56 path.

### [F8] Encoder size arithmetic is 32-bit unsigned; zero/huge dimensions and chunk truncation — Severity: Medium; Category: overflow/API validation
Location: 6171-6184, 4288-4297, 5587-5599, 5607-5617, 6265-6304, 6431, 1738-1769.
Evidence: `*outsize = h + (h * ((w * bpp + 7u) / 8u));` is computed in `unsigned` before widening to `size_t`; Adam7 pass starts similarly multiply `unsigned` pass dimensions (4292-4296); `addChunk_IDAT` passes `size_t zlibsize` into `unsigned length` chunk init, truncating >4GiB (same for text/ICC chunk sizes). `deflateNoCompression` also tracks position in `unsigned datapos` (1743, 1765), so stored deflate of >4GiB wraps and re-copies from the start while returning success. `lodepng_encode` never rejects `w==0||h==0` or dimensions >2^31-1, so it can emit an invalid IHDR and return success. There is no encoder equivalent of decoder `lodepng_pixel_overflow`.
Trigger: 40000x40000 RGBA encode wraps the preprocess allocation to ~2.1GB while filter writes ~6.4GB; or `encode32(out, img, 0, 10)`.
Effect: heap overflow for very large images (input buffer must already be huge, hence not High; screenshots are sane), invalid PNG for zero size.
Suggested fix: reject zero/>2^31-1 dims, reuse pixel-overflow check, do all size math in `size_t` with overflow checks, split IDAT into <2^31 chunks or error if a chunk exceeds `UINT_MAX`.

### [F9] Cleanup functions are not idempotent: repeated clear/cleanup double-frees — Severity: Medium; Category: ownership/UAF
Location: 3121-3124, 3152-3196, 3208-3238, 3329-3339, 5478-5481.
Evidence: `LodePNGText_cleanup` frees `text_keys/text_strings` but never nulls them or zeroes `text_num`; same pattern for iText and unknown chunks. Public `lodepng_clear_text` therefore double-frees on a second call, and clear-then-`lodepng_add_text` reallocs a freed pointer. `lodepng_info_cleanup`/`lodepng_state_cleanup` inherit this (palette and ICC clear correctly null their pointers, proving the intended pattern).
Suggested fix: after freeing, set pointers to NULL and counts/sizes to 0 in all three cleanup helpers.

### [F10] Copy/alloc-failure paths leave dangling or null entries; self-copy destroys the object — Severity: Medium; Category: ownership/OOM
Location: 3126-3142, 3173-3188, 3240-3262, 3341-3358, 5483-5490, 6872-6875.
Evidence: `LodePNGUnknownChunks_copy` cleans up dest (without nulling, F9) then returns 83 mid-loop on alloc failure, leaving later dest slots dangling for the next cleanup. `lodepng_add_itext_sized` never checks the four `alloc_string*` results and returns 0 with NULL key/langtag/transkey/string entries (unlike `add_text`, 3185), which later `lodepng_strlen` in encode (6563) dereferences. `lodepng_info_copy(x,x)`, `lodepng_state_copy(x,x)` and C++ `state = state` clean up the source first, then copy from freed memory.
Suggested fix: null-after-free (F9), check itext allocations and roll back `itext_num`, early-return on `dest==source`, make copy failure leave dest in a valid empty state.

### [F11] iCCP defined-flag cleared on second chunk; chunks parsed before CRC and without order/duplicate checks — Severity: Low; Category: logic/spec compliance
Location: 5027-5065, 5123-5160, 5238-5319, 4713-4731.
Evidence: `info->iccp_defined = 1; if(info->iccp_name) lodepng_clear_icc(info);` and clear sets `iccp_defined = 0`, so a second iCCP chunk ends with profile populated but `iccp_defined==0` (re-encode silently drops it). In both decode paths the chunk handler mutates state before CRC is checked (5315-5317), and duplicate/out-of-order singleton chunks are accepted: a second PLTE resets palette alpha to 255 (4717, 2951-2959), PLTE after IDAT is not rejected (a data-bearing tRNS before PLTE is only incidentally rejected by the palettesize check at 4737; zero-length tRNS before PLTE is accepted), PLTE length not multiple of 3 is floored, sRGB intent >3 accepted despite error 99 existing.
Suggested fix: set `iccp_defined` after clearing; check CRC before dispatch; track seen-chunk/order bits if strictness is desired.

### [F12] Public chunk helpers trust chunk length with no buffer bound — Severity: Low; Category: API contract/OOB
Location: 2736-2849.
Evidence: `lodepng_chunk_check_crc/generate_crc` read/write at `chunk[length+8]` with `length` from the chunk itself; `lodepng_chunk_append` copies `length+12` bytes from a source whose size is not a parameter, using an `unsigned i` loop counter against a `size_t` total; `lodepng_chunk_find` returns a chunk whose declared length may run past `end` (only 12 bytes availability is checked). `addUnknownChunks` (6234-6242) appends before validating that the unknown-chunk blob actually contains the declared chunk, so malformed user-supplied unknown data reads OOB.
Suggested fix: document/require validated chunks, add bounded variants, use `size_t` loop counter, validate in `addUnknownChunks` via `lodepng_chunk_next` bounds first.

### [F13] Several error returns are ignored in encode/auto-convert — Severity: Low; Category: ignored error
Location: 6307, 6332-6334, 6398-6399, 4205-4221.
Evidence: `lodepng_info_copy(&info, &state->info_png);` return discarded; `lodepng_color_mode_copy(&info.color, &auto_color);` discarded; inside `auto_choose_color`, the palette-preserving `lodepng_color_mode_copy(mode_out, mode_in)` at 4220 is discarded; background `lodepng_convert_rgb` failure at 6332 is ignored for stats (later path may or may not catch it).
Why wrong: under OOM the encoder proceeds with a partially-copied info/palette and can emit a wrong-color or palette-less PNG, or dereference null text entries from F10, instead of returning 83.
Suggested fix: propagate all four returns to `state->error`/`error` with goto cleanup.

### [F14] Predefined/brute-force filter strategies accept invalid input and ignore failures — Severity: Low; Category: logic/ignored error
Location: 6027-6084, 5830-5872.
Evidence: `LFS_PREDEFINED` dereferences `settings->predefined_filters[y]` with no null check and writes the byte as filter type even if >4, while `filterScanline` default case leaves the row uninitialized — producing an invalid PNG with success. `LFS_BRUTE_FORCE` ignores `zlib_compress` error (6069); a failed attempt has size 0 and is chosen as "smallest". Its `testsize` also truncates `linebytes` to `unsigned`.
Suggested fix: validate pointer and each predefined type (error 88), treat compress failure as error or infinite size.

### [F15] Palette/color-mode invariants are assumed, not checked — Severity: Low; Category: API contract/OOB
Location: 2966-3000, 3046-3052, 3524-3593, 3653-3667, 3876-3924.
Evidence: `lodepng_color_mode_copy` copies `palettesize*4` bytes into a fresh 1024-byte palette (overflow if a caller set `palettesize>256`); `lodepng_color_mode_equal` and `lodepng_has_palette_alpha` dereference `palette` whenever `palettesize>0` even if palette is NULL; pixel conversion indexes `palette[index*4]` for any index up to 255 relying on the 1024-byte allocation convention (comment at 3567) — a caller-supplied smaller palette is read OOB, and an index beyond `palettesize` silently becomes opaque black rather than an error. Header documents the palette_add convention, hence Low.
Suggested fix: clamp/validate `palettesize<=256` and non-null palette in copy/equal/convert entry points.

### [F16] `lodepng_huffman_code_lengths` edge cases — Severity: Low; Category: overflow/API validation
Location: 942-1018.
Evidence: `if((1u << maxbitlen) < numcodes)` is UB for `maxbitlen>=32`; with `numcodes==1` and 0/1 present symbols it writes `lengths[1]` (971-974) out of bounds; frequencies are cast to signed `int` weights (957) and summed in `boundaryPM` (926), overflowing for frequencies >2^31. Internal callers pass 19/30/286 codes and maxbitlen 7/15, so this is public-API only.
Suggested fix: validate `2<=numcodes`, `maxbitlen<=15` (or <31), and frequency range.

### [F17] Zlib wrapper: Adler/trailing-data and >4GiB weaknesses — Severity: Low; Category: logic/overflow
Location: 2168-2207, 2249-2284.
Evidence: after inflate, Adler is read from `in[insize-4]` without verifying the deflate stream actually ended 4 bytes before the end, so trailing garbage is tolerated if its last 4 bytes match; with a custom inflate that succeeds on `insize<4`, `in[insize-4]` reads before the buffer. Adler length is cast to `unsigned` on both compress (2267) and decompress (2202), so >4GiB data checksums only the truncated prefix.
Suggested fix: require `insize>=6` before Adler read, track consumed bytes, make `adler32` take `size_t` in chunks.

### [F18] File loading TOCTOU and size limits — Severity: Low; Category: file IO
Location: 348-391.
Evidence: size is obtained by opening/seeking, then the file is reopened and read; if it grows in between, data is silently truncated to the old size (a PNG could lose its tail without error 78); if it shrinks, error is returned but `*out` remains allocated for the caller to leak if it assumes NULL-on-error. `ftell/long` caps files at 2GiB on Windows/32-bit, and a zero-size file does `malloc(0)` + `fread(NULL-ish,1,0)`.
Suggested fix: read in a growing loop from one FILE*, null `*out` on error, special-case size 0.

### [F19] Repeated `lodepng_compute_color_stats` calls corrupt the color key (promoted from S3) — Severity: Low; Category: logic
Location: 3962-4144, esp. 3981, 3988-4001, 4081-4099, 4135-4138.
Evidence: accumulation across calls is designed in (`stats->numpixels += numpixels`, previous palette reloaded into the tree), but the <16-bit path unconditionally ends with `stats->key_r += stats->key_r << 8` (and g/b), assuming the key was stored 8-bit this call.
Why wrong/trigger: compute stats twice on an RGBA image with one transparent color whose key channel is non-zero. After call 1 the key is 16-bit (e.g. 0xABAB); on call 2 `matchkey` compares 8-bit pixels against 0xABAB and fails, so the same transparent pixel satisfies `a != 255 && (a != 0 || (stats->key && !matchkey))` at 4083 and forces `alpha=1, key=0`; the key is then shifted again at 4136-4138. A previously-16-bit stats (`bits==16`, local `sixteen==0`) can likewise fall into the 8-bit path.
Effect: incremental stats (the documented-by-code use, also used via `lodepng_color_stats_add`) loses color-key optimization / emits alpha instead of tRNS, or a wrong tRNS value.
Suggested fix: store/compare the key consistently in 16-bit (scale pixel values or mask the stored key when matching), and only apply the 4136-4138 widening to a key first set in this call.

### [F20] Non-interlaced decoder truncates scanlines when `w*bpp` wraps 32-bit unsigned — Severity: Low; Category: overflow/correctness, untrusted input
Location: 4670-4688 (cf. 3060-3081, 3092-3109).
Evidence: `postProcessScanlines` computes `w * bpp` in `unsigned` (4683-4685) and passes it as `olinebits`/`ilinebits` to `removePaddingBits`, while expected/raw sizes are correctly computed in `size_t` and `lodepng_pixel_overflow` only guards `size_t` overflow.
Why wrong/trigger: valid-but-huge grey/palette image with bpp<8 and padding bits, e.g. w=1100000001, h=1, bitdepth 4: `w*bpp` = 4400000004 wraps to 105032708, so only ~13MB of the ~550MB row is copied by `removePaddingBits`; the rest of the zero-filled output stays zero. Pixel-overflow passes (sizes fit `size_t`), decompressed size matches the `size_t` prediction, and decode returns success.
Effect: silently corrupt/truncated image for very wide low-bitdepth PNGs (no OOB found; allocation sizes themselves are `size_t`). Adam7 analogue is S1.
Suggested fix: compute `(size_t)w * bpp` once and use it for the padding test and both `removePaddingBits` arguments (same audit for pass `w*bpp` products).

### [F21] Deflate allocates hash tables before validating windowsize / regardless of `use_lz77` (promoted from part of S2) — Severity: Low; Category: logic/ignored validation
Location: 2068-2107, 1609-1610, 1861-1868, 2045-2056.
Evidence: for btype 1/2, `lodepng_deflatev` calls `hash_init(&hash, settings->windowsize)` at 2090 before `deflateFixed/Dynamic`; windowsize range/power-of-two validation lives only inside `encodeLZ77` (1609-1610), which is not called at all when `use_lz77=0`.
Why wrong/trigger: `use_lz77=0` with a huge windowsize still attempts multi-GB hash allocations and can fail 83 (windowsize 0 can also fail where `malloc(0)` returns NULL), while an invalid non-power-of-two windowsize is silently accepted instead of error 60/90.
Effect: spurious encode failure / wasted allocation for a setting that should be irrelevant or rejected up front; not reachable with default screenshot settings.
Suggested fix: validate windowsize in `lodepng_deflatev` before `hash_init`, and skip `hash_init` entirely when `!settings->use_lz77`.

## Suspected issues / needs runtime test
### [S1] Adam7 pass-size unsigned overflow may desync expected size vs post-processing — Severity: Medium (suspected); Category: overflow
Location: 4275-4298, 4610-4641, 4689-4707, 5332-5343.
Evidence: pass starts use 32-bit `unsigned` products (4292-4296) while `lodepng_pixel_overflow` only guards `size_t` overflow; expected-size formulas add `*w+7` in `unsigned` (5336). For interlaced images with pass byte counts >4GiB the predicted size wraps; most likely outcome is a spurious error 91, but whether a crafted size can make `scanlines_size == expected_size` while `postProcessScanlines` walks the unwrapped geometry needs a runtime/ASan test with a custom zlib hook returning a controlled buffer. Test: state with custom_inflate returning exactly the wrapped expected size for huge interlaced IHDR, run under ASan.

### [S2] LZ77 hash-chain staleness — Severity: Low (suspected); Category: performance/logic
Location: 1567-1576, 1633-1683.
Evidence: `updateHashChain` leaves stale `chain/chainz` links when the head is -1; the search relies on `val` mismatch / offset monotonicity / `maxchainlength` to terminate. (The settings-validation-order part formerly here is proven from source and promoted to F21.) Test: fuzz-encode random/repetitive data at windowsizes 1..32768 comparing round-trip.

### [S4] Huffman table construction with oversubscribed/duplicate long codes — Severity: Low (suspected); Category: fuzz target
Location: 663-819, 1073-1086.
Evidence: short-symbol collisions return 55 (727) but long-symbol secondary entries are overwritten without a collision check (742-747); rejection relies on unfilled entries remaining (772-774), and `table_value` stores secondary-table pointers in `unsigned short` (704). Static reasoning suggests canonical-code generation makes this safe for numcodes<=288, but it is exactly the kind of invariant to fuzz. Test: feed random dynamic-tree code lengths via crafted deflate streams under ASan/UBSan.

### [S5] Lenient chunk grammar may accept images other decoders reject (and vice versa) — Severity: Low (suspected); Category: compatibility
Location: 4713-4758, 5238-5319.
Evidence: duplicate PLTE/tRNS/gAMA/etc, PLTE after IDAT, tRNS length 0 with no palette, key values out of range for bitdepth, IEND with nonzero length, and trailing bytes after IEND are all accepted. Test: compare against pngsuite strict cases if asset pipeline validation matters.

### [S6] Build integration of the C++ wrapper in a .c file — Severity: Low (suspected); Category: portability/build
Location: 6799-6991; header grep shows `LODEPNG_COMPILE_CPP` defined by default (lodepng.h:107-110) and CMakeLists.txt:225 compiles `lodepng/lodepng.c`; no `LODEPNG_NO_COMPILE_CPP` was found in src grep.
Evidence: as strict C, `namespace lodepng { ... }` cannot compile, so the build must either compile this file as C++ or define the opt-out outside src. Test/verify: check the actual compile command; if it is C++, note the wrapper (with F9/F10 self-assign and error-path vector appends at 6823-6826, 6937-6940) is live code.

## Gameplay / physics / feel risks
No physics/gameplay logic in this file. Player-visible risks are asset/screenshot feel only: texture-load hitch or OOM from F1 (custom-block/HUD textures are the untrusted path), silently corrupt or falsely-reported screenshots from F2/F4, and load-time cost from multiple full-buffer copies (whole-file IDAT copy at 5194, scanlines, output, plus conversion copy at 5377-5394) with byte-at-a-time `lodepng_memcpy/memset` (120-130) on large textures. Ancillary iCCP decompression (F1) adds load cost for data the game discards.

## Suggestions (not bugs)
1. Cap decoding at the game boundary too: reject IHDR dimensions/pixel counts above texture limits before `decode32`, or switch to a state-based decode with `zlibsettings.max_output_size` set (defense in depth with F1). Low effort, high benefit.
2. Compile a reduced feature set for the game: `LODEPNG_NO_COMPILE_ANCILLARY_CHUNKS` (keeps PLTE/tRNS) and explicitly `LODEPNG_NO_COMPILE_CPP` if built as C; removes iCCP/text attack surface and dead wrapper. Verify screenshot text/ICC features are unused first.
3. Define `LODEPNG_MAX_ALLOC` to a sane texture-sized cap so single allocations fail cleanly instead of invoking the OOM killer; pair with F3/F4 fixes so failures are reported.
4. Replace byte-loop `lodepng_memcpy/memset` with the C library versions (compiler-recognized, same semantics) for large texture/screenshot copies; keep the fallback behind a macro.
5. Add a small fuzz/ASan harness over `lodepng_decode32` with mutated PNGs and over deflate round-trips (covers S1/S4 and future vendored updates); pin the vendored version and diff on upgrade rather than patching locally where possible.
6. Fix overloaded/wrong error codes actually returned (e.g. 30 for grey tRNS size at 4742 despite code 40 existing, 30 for short iTXt at 4896 despite code 76, and 64 overloaded at 5221) or map them at game log sites (texture.c:172) so asset errors are diagnosable.

## Cross-file checks
- `CMakeLists.txt:225` — `lodepng/lodepng.c` is in CLIENT_SOURCES (why S6 matters).
- `texture.c:169,694` and `hud.c:6460` — only `lodepng_decode32` used for loading, including custom-block textures; no dimension/max-output cap visible at the call lines, supporting F1 severity.
- `main.c:2265,2282-2284` — screenshot uses `lodepng_encode32_file` and trusts its error return, supporting F2/F4 impact.
- `lodepng/lodepng.h:42-110` (grep lines only) — zlib/PNG/decoder/encoder/disk/ancillary/error-text/allocators/CRC/CPP all enabled by default; no `LODEPNG_MAX_ALLOC` or `LODEPNG_NO_COMPILE_*` found in src grep.
- Arithmetic checks batched with the grep: RGB bitdepth-1 conversion writes 600 bytes into a 38-byte raw-size allocation (F7); stored-block `bytepos+4>=size` rejects the exact-end empty block (F6); empty stored deflate emits 0 blocks and fixed deflate divides by `blocksize=0` (F5).

## Coverage statement
Read all 6993 lines in five sequential chunks (1-1600, 1601-3200, 3201-4800, 4801-6400, 6401-6993), including CRC tables and error-text. One batched cross-file grep over `src` (468 lodepng hits, first 220 inspected; game call sites and header feature defines above) plus arithmetic checks. Not verified: compilation (including whether the file is built as C or C++, S6), runtime/fuzz behavior, header documentation contracts beyond grep snippets, caller-side dimension limits in texture/hud code beyond the call lines, and behavior under a custom allocator/zlib hook. Findings depending on those are labelled suspected.

## Verification pass 1
- Source lines re-read: 6993; findings checked: 24 (F1-F18, S1-S6); corrections: 9 — (1) F1 reserve-failure clarified as not itself memory-unsafe; (2) F3 C++ wrapper scope narrowed to decompress/compress/encode; (3) F7 shift/div0 conditions made precise and `lodepng_convert_rgb` bitdepth UB added; (4) F8 expanded with `deflateNoCompression` unsigned `datapos` wrap; (5) F11 tRNS-before-PLTE claim corrected (data-bearing case incidentally rejected at 4737); (6) S3 promoted to F19; (7) S2 settings-order part split out and promoted to F21, hash-chain part kept suspected; (8) missed F20 added; (9) coverage-table IDs, header counts, and Sug6 error-code examples made consistent/specific.
- False positives removed/downgraded: none (no severity changes; F1-F18 otherwise verified for line numbers, evidence, reachability and non-duplication, including cross-file decode32/encode32_file call sites).
- Missed findings added: F20 (decoder `w*bpp` unsigned truncation in postProcessScanlines).
- Coverage fixes: table already tiled 1-6993 contiguously; only finding-ID cells for 1435-2131, 3925-4238 and 4300-4711 updated for F19/F20/F21.
- Remaining unverified: compilation/C-vs-C++ build mode (S6), runtime/ASan behaviour for S1/S2/S4, header contracts beyond grep snippets, and caller-side dimension limits beyond the grep call lines.
