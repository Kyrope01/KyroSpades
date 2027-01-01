# Audit: src/dr_wav.c
- Lines/bytes: 3725 lines, 140893 bytes. Vendored public-domain dr_wav v0.8.1 (2018-06-29, lines 2-3), single-file WAV/Wave64 reader+writer with PCM/IEEE/A-law/mu-law/MS-ADPCM/IMA-ADPCM conversion to s16/f32/s32. In this game it is compiled with `DR_WAV_IMPLEMENTATION` and, per cross-file grep, only the s16 whole-file/memory loaders are called; writer/seek/f32/s32 paths appear unused but are still audited below.
- Overall risk verdict: **High if WAVs can come from mods/downloads/any untrusted source; moderate for purely trusted bundled assets.** The live s16 decode path has two classic crafted-file out-of-bounds table reads (ADPCM predictor / IMA step index), unchecked claimed-size allocation, and several chunk-size underflow/recursion hangs. Ordinary well-formed PCM16 assets will work fine.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-114 | Header docs/usage/options | API examples, supported formats | Doc type error in Suggestions; otherwise OK |
| 115-168 | Include guard, fixed-width types, format codes, enums | Portability typedefs, RIFF/W64 containers | OK |
| 169-230 | Callback typedefs, memory-stream structs, `drwav_data_format` | Read/write/seek contracts (seek offset is `int`) | F11, F15 |
| 231-358 | `drwav_fmt`, `drwav` state struct | Format, positions, ADPCM/IMA caches (predictor/step arrays size 2) | F1, F2, F12 |
| 359-493 | Core API declarations | init/open/read/seek/write prototypes | F12, F16 |
| 494-584 | Conversion API declarations | s16/f32/s32 readers + scalar converters | F10, F15 |
| 585-682 | Helper declarations | stdio/memory/open-and-read/free prototypes, closes header guard | F3, F9 |
| 683-752 | Implementation prologue | malloc/realloc/free/assert macros, min/max/clamp, inline, SIZE_MAX shim | OK (macros evaluate args repeatedly; call sites audited) |
| 753-845 | W64 GUIDs, GUID/fourcc compare, endian byte readers, fwd decls | `drwav__guid_equal`, `drwav__bytes_to_u16/u32/u64` | F14, S5 |
| 846-895 | `drwav__chunk_header`, `drwav__read_chunk_header` | RIFF 8-byte / W64 24-byte chunk headers, padding size | F6, F13 |
| 896-1018 | `drwav__seek_forward`, `drwav__read_fmt` | Skips non-fmt chunks recursively; parses fmt/extensible | F4, F5, F11 |
| 1019-1127 | stdio backend | `drwav_fopen`, fread/fwrite/fseek callbacks, init/open file (read+write) | F9 |
| 1128-1243 | Memory backend callbacks | Bounded read, clamping seek, realloc-growing write | F11, F16 |
| 1244-1363 | Memory init/open wrappers | Copies local stream struct into `pWav` after init, fixes `pUserData` | F16 |
| 1364-1590 | `drwav_init` | RIFF/W64 sniff, fmt, scan for `data`/`fact`, derive bps/totalSampleCount | F3, F7, F8, F17, F20 |
| 1591-1620 | Chunk-size helpers | RIFF clamping to 0xFFFFFFFF, W64 +24 sizes | OK |
| 1621-1760 | `drwav_init_write__internal` + wrappers | Writes RIFF/W64+fmt+data headers, sequential sizing | F14, F16 |
| 1761-1829 | `drwav_uninit` | Writer padding + back-patch sizes, fclose if stdio | F13, F16 |
| 1830-1877 | `drwav_open`/`open_write`/`close` | Heap allocate + init, free on failure | OK except F9/F16 interactions |
| 1878-1914 | `drwav_read_raw`, `drwav_read` | Clamp to bytesRemaining, native-format read | F15, F16 |
| 1915-2027 | `drwav_seek_to_first_sample`, `drwav_seek_to_sample` | Compressed: decode-and-discard; PCM: byte seek | F12, F20 |
| 2028-2072 | `drwav_write_raw`, `drwav_write` | Append samples, track data size | F15, F16 |
| 2073-2242 | `drwav_read_s16__msadpcm` | Block header, nibble decode, coeff/adaptation tables | F1, F7 |
| 2243-2375 | `drwav_read_s16__ima` | Block header, 4-byte-per-channel nibble groups, step table | F2, F7 |
| 2376-2425 | A-law/mu-law tables + inline lookup | 256-entry tables | OK (values not independently re-derived) |
| 2426-2614 | PCM/IEEE/A-law/mu-law to s16, `drwav_read_s16` dispatch | 4KB staging buffer converters | F10, F15, F17 |
| 2615-2687 | Public s16 scalar converters | u8/s24/s32/f32/f64/alaw/mulaw to s16, no NULL checks | F10, F16, F18 |
| 2688-2936 | PCM/IEEE/etc to f32, `drwav_read_f32` dispatch | ADPCM via s16 staging | F15, F17 |
| 2937-3028 | Public f32 scalar converters | NULL-checked converters | OK |
| 3029-3278 | PCM/IEEE/etc to s32, `drwav_read_s32` dispatch | ADPCM via s16 staging | F10, F15, F17 |
| 3279-3360 | Public s32 scalar converters | NULL-checked; float converters unclamped | F10, F19 |
| 3361-3455 | `drwav__read_and_close_s16/f32/s32` | Alloc totalSampleCount, read all, exact-count check, uninit | F3, S1 |
| 3456-3585 | `drwav_open_and_read_*` (callback/file/memory) | Zero outputs, init, read-and-close | F3, F9 |
| 3586-3593 | `drwav_free`, end implementation | free() wrapper | OK |
| 3594-3725 | Revision history + unlicense | Comments only | OK |

## Confirmed bugs
### [F1] MS-ADPCM predictor byte indexes 7-entry coefficient tables unchecked — Severity: High; Category: OOB read / untrusted file; Location: 2097, 2112-2113, 2165-2166, 2171, 2185, 2206, 2221
Evidence: `pWav->msadpcm.predictor[0] = header[0];` then `coeff1Table[pWav->msadpcm.predictor[0]]` where `coeff1Table[] = {256,512,0,192,240,460,392}`.
Why wrong: predictor is a raw file byte (0-255); valid MS-ADPCM predictors are 0-6. No clamp/validation anywhere (init only checks channels<=2 at 1566-1570).
Trigger: MS-ADPCM WAV (format 2), mono or stereo, first block header byte e.g. 200, decoded via live `drwav_open_and_read_*_s16`.
Effect: out-of-bounds read of adjacent static data as coefficients; garbage audio at best, crash/info-dependent behaviour under ASan/hardened builds; repeatable per block.
Suggested fix: after reading header, `if (predictor[0] > 6 || (channels==2 && predictor[1] > 6)) return totalSamplesRead;` (or clamp to 6); validate before caching header samples.

### [F2] IMA-ADPCM stepIndex byte indexes 89-entry step table unchecked — Severity: High; Category: OOB read / untrusted file; Location: 2266, 2278, 2280, 2314-2324, 2340, 2355
Evidence: `pWav->ima.stepIndex[0] = header[2];` ... `drwav_int32 step = stepTable[pWav->ima.stepIndex[iChannel]];`
Why wrong: stepIndex is a raw byte 0-255, `stepTable` has 89 entries; clamping at 2351/2366 happens only *after* the first table use.
Trigger: IMA WAV (format 0x11) with block header step-index byte >=89.
Effect: OOB static read, wild step/predictor, possible crash; live s16 path.
Suggested fix: clamp on header load: `stepIndex = drwav_min(header[2], 88)` for both channels (spec reserves >88; rejecting the block is also acceptable).

### [F3] Claimed data/fact size drives allocation: wrap to tiny buffer + heap overflow, and huge-alloc DoS — Severity: Critical; Category: integer overflow / allocation; Location: 888, 1545-1548, 3368-3385 (also 3399-3416, 3430-3447)
Evidence: `pWav->totalSampleCount = dataSize / pWav->bytesPerSample;` (W64 `dataSize` is an unchecked u64 from file) then `sampleDataSize = totalSampleCount * sizeof(drwav_int16); if (sampleDataSize > SIZE_MAX) ... DRWAV_MALLOC(sampleDataSize)` then `drwav_read_s16(pWav, totalSampleCount, pSampleData)`.
Why wrong: multiplication wraps modulo 2^64 before the SIZE_MAX check (on 64-bit the check can essentially never fire); total is never capped against actual stream length (memory loader knows `dataSize`, file loader could stat/seek). W64 `fact` count (1510) and `sampleCountFromFactChunk * channels` (1546) are likewise unchecked.
Trigger: W64 header claiming e.g. data size 2^63 with bytesPerSample=1 => total=2^63, `*2` wraps to 0, malloc(0/small), then decoder converts every *actually present* byte into that buffer. Milder RIFF variant: 100-byte file claiming 4GB data, bps=1 => ~8.6GB s16 allocation attempt (OOM kill / long hitch) before discovering truncation.
Effect: heap buffer overflow write with attacker-controlled length/content, or memory-exhaustion DoS, in the exact APIs the game calls.
Suggested fix: checked multiply (`if (total > SIZE_MAX/elem) fail` *before* multiplying — same pattern in all three read_and_close), plus cap totalSampleCount by remaining stream bytes where knowable (memory: dataSize-pos; file: fseek/ftell or read incrementally with growing buffer), and sanity-cap channels/sampleRate/total duration for game assets.

### [F4] fmt chunk size / extendedSize not validated: over-read, negative/huge seeks — Severity: High; Category: malformed chunk parsing; Location: 948-1007
Evidence: reads 16 fmt bytes regardless of `header.sizeInBytes`; `if (header.sizeInBytes > 16)` then reads cbSize, trusts `extendedSize`, finally `onSeek(pUserData, (int)(header.sizeInBytes - bytesReadSoFar), current)`.
Why wrong: fmt size <16 consumes next chunk as format; size 17 makes leftover `17-18` => `(int)(u64)-1` seek backwards (memory) / huge running-pos wrap at 1007; extensible with size 18 but extendedSize 22 reads 22 bytes past chunk then seeks -22; non-extensible extendedSize up to 65535 seeks far past chunk then negative leftover. `bytesReadSoFar` is `int` vs u64 header size.
Trigger: any crafted RIFF/W64 with short/inconsistent fmt chunk.
Effect: parser desync, reads/seeks into attacker-chosen offsets, subsequent chunk scan parses sample data as headers; combined with F5/F6 can hang; at minimum wrong format accepted.
Suggested fix: require `sizeInBytes >= 16`; if `>16` require `>=18` and `extendedSize <= sizeInBytes-18`; compute leftover in u64, seek via `drwav__seek_forward`, check result.

### [F5] `drwav__read_fmt` recurses once per non-fmt chunk — stack exhaustion — Severity: High; Category: DoS / recursion; Location: 926-932
Evidence: `return drwav__read_fmt(onRead, onSeek, pUserData, container, pRunningBytesReadOut, fmtOut);`
Why wrong: unbounded recursion depth proportional to chunk count; a file of millions of 8-byte JUNK chunks before fmt (a few MB) recurses millions deep. No depth limit; tail-call not guaranteed in C.
Trigger: crafted WAV with many tiny chunks before `fmt `, via file or memory loader.
Effect: stack overflow crash during sound load.
Suggested fix: convert to a `for(;;)` loop (re-read header each iteration), optionally cap skipped chunks/bytes.

### [F6] W64 chunk size <24 underflows; huge claimed chunk sizes make seek loop spin — Severity: High; Category: integer underflow / DoS; Location: 888-890, 896-914, 927, 1521-1523
Evidence: `pHeaderOut->sizeInBytes = drwav__bytes_to_u64(sizeInBytes) - 24;` and `drwav__seek_forward` loops subtracting at most 0x7FFFFFFF per `onSeek` call.
Why wrong: W64 size field <24 wraps to ~2^64; even a merely huge claimed size (e.g. 2^63) for a skipped chunk makes seek_forward iterate billions of times because both backends report success past EOF (memory seek clamps and returns TRUE, 1175; fseek past EOF succeeds). The data-chunk scan also ignores seek_forward's return at 1522.
Trigger: W64 file with small/huge JUNK/fact chunk size before fmt/data.
Effect: CPU hang (effectively permanent) on load thread; running-position desync.
Suggested fix: reject W64 size <24; in seek_forward, fail if a seek makes no progress / clamp total skip to remaining stream length; check return at 1522.

### [F7] ADPCM blockAlign too small: total-count and bytesRemainingInBlock underflow; decoders ignore data-chunk bounds — Severity: High; Category: integer underflow / OOB read; Location: 1550-1557, 2095, 2110, 2263, 2275, 2328-2334
Evidence: `totalSampleCount = (blockCount * (fmt.blockAlign - (6*channels))) * 2;` and `bytesRemainingInBlock = fmt.blockAlign - sizeof(header);` (u32), IMA `bytesRemainingInBlock -= 4;` per channel without checking >=4; neither decoder ever checks/decrements `pWav->bytesRemaining`.
Why wrong: init validates only blockAlign!=0 (1456). MS-ADPCM stereo blockAlign<14 (or mono <7), IMA stereo <8 / mono <4, or blockAlign not a multiple of the 4-byte IMA group, underflows counts to huge values; decoder then keeps reading headers/nibbles past the data chunk (into following chunks/EOF) bounded only by the (also corrupted) totalSampleCount. IMA also sets `cachedSampleCount = 8*channels` at 2328 before reading; if channel 2's read fails it returns with a half-filled cache that the next call emits as audio.
Trigger: ADPCM/IMA WAV with tiny/odd blockAlign.
Effect: reads beyond data chunk, garbage/huge sample counts feeding F3, stale/uninitialised cache samples; possible hang/OOB via F1/F2 interaction.
Suggested fix: in init, for ADPCM require `blockAlign >= 7*channels` (MS) / `>= 4*channels` and `(blockAlign-4*channels) % (4*channels)==0` (IMA); in decoders bound all reads by bytesRemaining and only publish cachedSampleCount after successful reads.

### [F8] fact chunk: format tag checked before it is set; size underflow; native-endian read — Severity: Medium; Category: logic bug; Location: 1371, 1491-1516, 1537
Evidence: `if (pWav->translatedFormatTag == DR_WAVE_FORMAT_ADPCM) sampleCountFromFactChunk = sampleCount;` but `pWav->translatedFormatTag = translatedFormatTag;` happens at 1537, after the scan; struct was zeroed at 1371, so the condition is always false.
Why wrong: MS-ADPCM fact sample count is never used; total falls back to block formula (1552): a padded final block yields extra decoded padding samples and a partial final block is truncated to whole blocks, so length is wrong either way (the exact-count check at 3381 usually still passes because total and decoder bound derive from the same block count). Additionally fact `dataSize -= 4`/`-= 8` underflows if fact chunk is smaller, feeding F6's seek loop, and `onRead(&sampleCount,4)`/`(&sampleCountFromFactChunk,8)` reads native-endian instead of via bytes_to_u32/u64.
Trigger: MS-ADPCM file with fact chunk + partial last block; or fact chunk size <4/<8.
Effect: valid ADPCM sounds load with wrong length (extra padding/truncation); malformed fact => hang.
Suggested fix: compare against local `translatedFormatTag`; require fact size >=4/8; decode via byte readers.

### [F9] `drwav_init_file`/`init_file_write` leak FILE* on init failure — Severity: Medium; Category: resource leak; Location: 1054-1073, contrast 1085-1116
Evidence: `FILE* pFile = drwav_fopen(...); return drwav_init(pWav, ..., (void*)pFile);` with no fclose on false; `drwav_open_file` does fclose on failure (1093-1096).
Why wrong: on early init failure `onRead/onWrite/pUserData` are still zero (set only at 1528), so even a caller calling `drwav_uninit` cannot close it; on late failures (1542, 1568) they are set, so uninit would close — inconsistent ownership. Live path: `drwav_open_and_read_file_s16` -> `drwav_init_file` (3508), so every malformed/missing-format WAV leaks one fd.
Effect: repeated failed sound loads (e.g. probing mod assets) exhaust fds; later unrelated fopen/assets fail.
Suggested fix: in init_file variants, `if (!drwav_init(...)) { fclose(pFile); return FALSE; }`; same for write (also delete/keep partial file policy explicit).

### [F10] Float-to-int conversions: NaN (s16) and full-scale/out-of-range (s32) are UB — Severity: Medium; Category: UB / NaN-Inf; Location: 2647-2673, 3318-3338
Evidence: s16: `c = ((x < -1) ? -1 : ((x > 1) ? 1 : x)); r = (int)(c * 32767.5f);` — NaN comparisons are false, so `(int)NaN`. s32: `*pOut++ = (drwav_int32)(2147483648.0 * pIn[i]);` with no clamp: x=1.0f (legit full scale) is already out of int32 range; x>1, Inf, NaN likewise.
Trigger: IEEE-float WAV containing NaN/Inf (live for s16) or >=1.0 samples (s32 API).
Effect: undefined behaviour; in practice x86 gives INT_MIN (loud click / -32768 spike), optimisers may do worse.
Suggested fix: `if (!(x >= -1)) x = -1; else if (x > 1) x = 1;` style NaN-safe clamp; for s32 scale by 2147483647.0 or clamp to [-1, 0.99999994].

### [F11] Memory seek silently clamps and reports success; INT_MIN/>2GB cast bugs — Severity: Medium; Category: ignored error / desync; Location: 1149-1176, 1216-1243, 1522
Evidence: seek past end sets `currentReadPos = dataSize` and `return DRWAV_TRUE;`; backward clamp uses `(size_t)-offset` (UB for offset==INT_MIN, 1160/1227); the forward-clamp cast (1157/1224) is in fact bounded by the `int` offset, but a negative origin-start offset becomes a huge u32 and usually clamps to EOF — and if `dataSize >= (drwav_uint32)offset`, the sign-extended assignment at 1169/1236 sets the position far beyond `dataSize`, breaking the read/write invariant.
Why wrong: callers (chunk skipping, fmt leftover) believe they skipped N bytes and advance `dataChunkDataPos` by N, while the stream is actually at EOF or elsewhere; parsing continues from wrong offset instead of failing cleanly.
Trigger: truncated memory WAV with oversized skipped chunk (live Android/APK-style path per sound.c comment), or crafted negative leftover from F4.
Effect: misparse, wrong audio, or confusing late failure; INT_MIN is UB.
Suggested fix: return FALSE when requested seek exceeds bounds (or add explicit clamp-aware callers); handle INT_MIN via int64 arithmetic; keep positions in size_t/u64 end-to-end.

### [F12] Compressed seek doesn't reset decoder state; NULL check after dereference — Severity: Low; Category: state machine / null deref; Location: 1916-1944
Evidence: `drwav_seek_to_first_sample` resets only `compressed.iCurrentSample` and `bytesRemaining`, not `msadpcm/ima.cachedSampleCount/bytesRemainingInBlock/predictor/stepIndex`; it dereferences `pWav->onWrite` with no NULL check, and `drwav_seek_to_sample` checks `pWav->onWrite` (1938) before `pWav == NULL` (1942). Also `(int)pWav->dataChunkDataPos` (1922) truncates >2GB despite the ">2GB compatible" comment at 1936.
Why wrong: seek-to-start/backwards on ADPCM/IMA resumes emitting stale cached/mid-block samples instead of the first samples.
Trigger: seek API on ADPCM/IMA (apparently unused in game, hence Low).
Effect: wrong audio position/content after seek/loop; NULL crash if misused.
Suggested fix: NULL/onSeek check first; zero msadpcm+ima state in seek_to_first; seek in int-sized steps like 2015-2023.

### [F13] W64 padding size formula wrong in reader and writer — Severity: Low; Category: format logic; Location: 889, 1778-1788
Evidence: `paddingSize = sizeInBytes % 8;` (reader) and same for writer uninit.
Why wrong: 8-byte alignment needs `(8 - (size % 8)) % 8`; e.g. size%8==1 needs 7 pad bytes, code uses 1 (only size%8==0,4 coincidentally right... 4 gives 4, correct). RIFF odd-size pad (876, 1780) is correct.
Trigger: W64 file with fmt/unknown/data chunk size not multiple of 8 (rare; fmt is 16, data often even).
Effect: reader lands mid-padding and fails/misparses next chunk; writer emits non-conformant W64 other tools may reject.
Suggested fix: `paddingSize = (8 - (size % 8)) % 8;` in both places.

### [F14] Big-endian hosts broken; native-endian/alignment assumptions in casts and writer — Severity: Low; Category: portability; Location: 789-822, 1706-1723, 2441, 2450, 2481-2484, 2741, 3051
Evidence: `drwav__bytes_to_u16` BE branch returns `(data[1]<<0)|(data[0]<<8)` — WAV fields are little-endian regardless of host, so bytes 01 00 decode as 256 not 1 (same inversion in u32/u64). Writer `onWrite(&chunkSizeFMT,4)`/`&pWav->fmt.*` writes native endian; PCM/IEEE fast paths cast byte buffers to `drwav_int16*`/`float*`/`double*` assuming LE + alignment.
Trigger: BE or strict-alignment target (game targets appear LE, hence Low).
Effect: total parse failure / invalid written files / alignment fault on such ports.
Suggested fix: bytes_to_* always assemble LE (`data[0] | data[1]<<8 ...`); serialize writer fields byte-wise; memcpy-based sample loads.

### [F15] SIZE_MAX overflow guards evaluate the overflowing product first — Severity: Low; Category: integer overflow; Location: 1908-1913, 2585-2587, 2907-2909, 3248-3250, 2048-2059
Evidence: `if (samplesToRead * pWav->bytesPerSample > SIZE_MAX)` in u64 arithmetic wraps before comparison; `drwav_write`: `bytesToWrite = samplesToWrite * bitsPerSample / 8; if (bytesToWrite > SIZE_MAX) return 0;` plus a dead inner SIZE_MAX clamp (2057).
Why wrong: guard cannot fire for the huge counts it exists for. Mitigated in read paths by 4KB staging chunking and bytesRemaining clamping, so impact is mostly via F3's allocation path and caller-buffer contracts.
Trigger: samplesToRead near 2^64/elemSize.
Effect: guard bypass; reliance on downstream clamps.
Suggested fix: `if (samplesToRead > SIZE_MAX / elemSize) samplesToRead = SIZE_MAX / elemSize;`

### [F16] API validation gaps: NULL format/filename/pDataSize, zero channels/bits, mode confusion, double-uninit — Severity: Low; Category: robustness; Location: 1365-1371, 1622-1655, 1267-1274, 1327-1334, 1880-1892, 2030-2037, 2042-2071, 1762-1828, 2615-2687, 1178-1204
Evidence: `drwav_init` never checks `pWav` (zero_memory(NULL)); `drwav_init_write__internal` checks pWav/onWrite then dereferences `pFormat->format` (1638) with no NULL/zero validation — channels/sampleRate/bitsPerSample=0 accepted, fields truncated to u16 (1650-1655, e.g. channels 65536=>0), avgBytes/blockAlign computed in wrapping u32 (1653-1654); `drwav_write` then divides by bitsPerSample (2071). Memory-write wrappers check `ppData` but dereference `*pDataSize` unchecked. `drwav_read_raw` on a writer (onRead==NULL) / `write_raw` on a reader calls NULL callback. `drwav_uninit` doesn't clear onRead/onWrite, so double-uninit double-fcloses stdio FILE and re-pads/re-patches writer. Sequential writer only asserts written==target (1774), silently emitting wrong header sizes in release. Public s16 scalar converters (2616-2686) dereference NULL unlike the f32/s32 converters. Memory-write growth `dataCapacity*2` / `currentWritePos+bytesToWrite` (1187-1191) can wrap `size_t` before realloc+memcpy (1194-1204). `drwav_uninit` ignores padding/back-patch seek/write results (1785-1817), silently leaving corrupt sizes.
Trigger: programmer error / generated format structs; writer+seek APIs appear unused in game.
Effect: crashes/div-by-zero/corrupt output instead of clean FALSE.
Suggested fix: validate pWav/pFormat/filename/pDataSize, channels 1..64, bitsPerSample in {8,16,24,32,64} (or multiple of 8), sampleRate>0, container enum; mode-check read/write; clear callbacks in uninit; enforce sequential target with error return path if API allows; NULL-check s16 converters; checked arithmetic in memory-write growth; check/report uninit finalisation failures where the API allows.

### [F17] bytesPerSample >4096 (or inconsistent with bitsPerSample) silently yields zero samples — Severity: Low; Category: logic/compat; Location: 1456-1458, 1535, 2501-2506 and all staging readers (2523, 2543, 2563, 2764, 2837, 3110...)
Evidence: `bytesPerSample = fmt.blockAlign / fmt.channels` with no relation check to bitsPerSample; staging readers request `sizeof(sampleData)/bytesPerSample` = 4096/bps, which is 0 when bps>4096, so `drwav_read` returns 0 and conversion returns 0 samples.
Trigger: blockAlign/channels >4096 (e.g. channels=1, blockAlign=8192), or bits=16 but blockAlign/channels=1 (decoded as u8).
Effect: file "loads" at init then open_and_read fails / silent no-audio with no diagnostic; pitch/format wrong for inconsistent headers.
Suggested fix: validate `blockAlign == channels * ((bitsPerSample+7)/8)` for PCM/IEEE/A-law/mu-law (allow known exceptions), cap bps, or size staging dynamically.

### [F18] f32/f64-to-s16 maps digital silence 0.0 to -1 — Severity: Low; Category: audio quality; Location: 2653-2657, 2667-2671
Evidence: `c = x + 1; r = (int)(c * 32767.5f) - 32768;` => x=0 gives 32767-32768=-1; x=-1 gives -32768, x=1 gives 32767.
Why wrong: asymmetric DC offset; float WAV silence becomes constant -1, audible as tiny click on start/stop/loop with gain.
Trigger: any IEEE-float WAV via live s16 loader, especially loops.
Effect: minor DC/click; also u8->s16 max is 32512 (2621-2623) while u8->f32 reaches +1.0 (2954), inconsistent headroom.
Suggested fix: `r = (int)(clamped * 32767.0f)` with F10's NaN-safe clamp (or round-to-nearest symmetric scaling).

### [F19] s32 converters left-shift negative values (UB on ordinary negative samples) — Severity: Low; Category: UB; Location: 3287, 3298, 3347, 3358
Evidence: `*pOut++ = ((int)pIn[i] - 128) << 24;`, `*pOut++ = pIn[i] << 16;`, `((drwav_int32)drwav__alaw_to_s16(pIn[i])) << 16` (likewise mu-law).
Why wrong: left-shifting a negative signed value is undefined behaviour in C, and negative samples are the normal case (u8 values <128, any negative s16/A-law/mu-law sample). Distinct from S5's s24 implementation-defined conversions.
Trigger: any negative sample through the s32 conversion APIs (apparently unused in game, hence Low); UBSan builds flag it.
Effect: in practice two's-complement wrap on current compilers; optimiser/UBSan risk only.
Suggested fix: multiply instead, e.g. `(drwav_int32)pIn[i] * 65536` and `((int)pIn[i] - 128) * 16777216` (results fit int32).

### [F20] Inconsistent W64 fact total breaks uncompressed seek bounds — Severity: Low; Category: state/bounds; Location: 1510-1514, 1545-1548, 1997-2022
Evidence: W64 `fact` count is read and `totalSampleCount = sampleCountFromFactChunk * channels` for any format, while `bytesRemaining = dataSize`; seek asserts `totalSampleCount*bytesPerSample >= bytesRemaining` (1998) and does `bytesRemaining -= offset32` (2021) unchecked.
Why wrong: fact total smaller than the data chunk trips the assert in debug builds and underflows `currentBytePos`; fact total larger lets a seek near the claimed end use an offset greater than `bytesRemaining` — file/memory seeks past EOF report success (F11), so `bytesRemaining` underflows to a huge value and the data-chunk bound that `drwav_read_raw` relies on is lost.
Trigger: W64 with fact count inconsistent with data size, then `drwav_seek_to_sample` (apparently unused in game, hence Low).
Effect: debug abort, wrong position, or subsequent reads consuming bytes beyond the data chunk (still bounded by the underlying stream callbacks).
Suggested fix: validate/ignore fact totals inconsistent with `dataSize/bytesPerSample` in init (especially for PCM), and clamp seek offset to `bytesRemaining`.

## Suspected issues / needs runtime test
### [S1] Empty (0-sample) WAV may fail to load depending on malloc(0) — Severity: Low; Category: edge case; Location: 3368-3385
Evidence: total=0 => `DRWAV_MALLOC(0)`; if it returns NULL the code returns NULL as OOM; if non-NULL, read of 0 returns 0==total and succeeds.
Test: load header-only WAV with data size 0 on each target libc; decide whether empty sound should be valid-but-silent and special-case it.

### [S2] totalSampleCount need not be a multiple of channels (partial final frame) — Severity: Low; Category: frame alignment; Location: 1548, 3364-3392
Evidence: total is interleaved samples; nothing rounds down to whole frames. Cross-file sound.c:920 comment says caller converts interleaved->frames, but its rounding wasn't in grep scope.
Test: stereo WAV with odd sample count / truncated final sample; check caller frame count, buffer sizing, and whether last sample is dropped or read as half-frame in mixing.

### [S3] Format variants unsupported/misparsed: data-before-fmt, RF64, extensible GUID tail — Severity: Low; Category: compat; Location: 926-932, 1382-1400, 1462-1465
Evidence: read_fmt skips *any* non-fmt chunk including `data`, then init searches for data only after fmt; RIFF64/RF64 magic not recognised; extensible subFormat only first 2 bytes checked, validBitsPerSample ignored.
Test: corpus from common encoders (ffmpeg/libsndfile/Reaper RF64, WAVE_FORMAT_EXTENSIBLE 24-in-32); confirm which game asset pipeline outputs must be supported.

### [S4] ADPCM decoded length differs from fact count with real encoders — Severity: Low (suspected); Category: compat; Location: 1545-1558, 3380-3385
Evidence: F8 means total comes from the block formula, not fact; source shows this truncates a partial final block or decodes final-block padding rather than (as previously claimed) normally failing the exact-count check, since decoder output is bounded by the same total.
Test: MS-ADPCM + IMA files from ffmpeg with non-block-multiple lengths through `drwav_open_and_read_file_s16`; log fact count vs totalSampleCount/samplesRead and check for truncation/extra padding. Fix is F8's fact handling.

### [S5] Strict-alignment / signed-shift UB in GUID compare and s24 converters — Severity: Low; Category: portability/UB; Location: 760-770, 2631, 2981, 3313
Evidence: `(const drwav_uint32*)a` on u8 arrays; `(s2 << 24)` cast to signed int when s2>=128 (implementation-defined), similarly s24_to_s16's shifts.
Test: UBSan (`-fsanitize=alignment,undefined`) + s24/IMA/W64 corpus on target ABIs; replace with memcpy/unsigned arithmetic if flagged.

## Gameplay / physics / feel risks
No physics/gameplay logic here. Audio-feel risks are F18 (DC click on float-sourced loops), F12 (stale samples after compressed seek/loop, if seek is ever wired up), F8/S4 (ADPCM sounds wrong length), F17 (silent no-load), and F3/F5/F6 (load-time hitch/OOM/hang when streaming mod or downloaded sounds). F1/F2 garbage coefficients would present as loud noise bursts before any crash.

## Suggestions (not bugs)
1. Upgrade vendored dr_wav to a maintained release and re-audit the diff — many F1-F8 class issues were fixed upstream after 0.8.1; benefit high, risk is API/behaviour drift, mitigate with the malformed-corpus tests below.
2. Add a fuzz/regression corpus: truncated headers, tiny/huge chunk sizes, predictor/stepIndex extremes, NaN float samples, W64/fact extremes; run under ASan+UBSan in CI. Cheap, catches this whole class.
3. Cap asset sanity at the game layer too (max duration/channels/sampleRate/file size) before open_and_read, so F3-style claims fail fast even if library is swapped.
4. Make chunk scanning iterative with a byte budget and 64-bit seek offsets (fixes F5/F6/F11 together); return errors instead of clamping seeks.
5. Performance: ADPCM decoders call onRead per byte (2152) — fread per nibble-byte on file path; buffer block reads. Staging converters use 4KB stack buffers (fine) but many passes; only matters for large music loads on main thread — consider async load rather than micro-optimising.
6. Fix header docs: line 44 declares `float*` from `drwav_open_and_read_file_s32`, line 21 example malloc lacks overflow check; align u8 scaling between s16/f32 paths (F18).

## Cross-file checks
Single batched grep over `/mnt/data/game_src_audit/src` for `drwav|dr_wav|DR_WAV` (excluding this file):
- `CMakeLists.txt:189` `list(APPEND CLIENT_SOURCES dr_wav.c)` and `CMakeLists.txt:343` `target_compile_definitions(... DR_WAV_IMPLEMENTATION)` — implementation is compiled in, so all paths above are live code, not dead header text.
- `sound.c:896,898` extern declarations of `drwav_open_and_read_file_s16` / `drwav_open_and_read_memory_s16`; `sound.c:910` memory variant call, `sound.c:915` file variant call — only s16 whole-load APIs used, hence writer/seek/f32/s32 findings rated by integration.
- `sound.c:902` comment that stdio loader can't see inside APK (memory path is the mobile path, F11 relevance); `sound.c:920` comment that dr_wav reports interleaved samples not frames (S2).
No other files reference drwav symbols; caller-side validation/rounding beyond those lines was not inspected (per audit budget).

## Coverage statement
Read all 3725 lines in three numbered chunks (1-1600, 1601-3200, 3201-3725), plus one batched cross-file grep as listed. Not verified: runtime behaviour on target libcs/compilers (malloc(0), fseek-past-EOF, NaN conversion codegen), A-law/mu-law table values against reference, actual game asset formats/encoders, caller code in sound.c beyond grep lines, and whether WAV inputs are trusted or user-supplied — severities state both cases where it matters.

## Verification pass 1
- Source lines re-read: 3725; findings checked: 23 (F1-F18, S1-S5, plus suggestions/cross-file claims re-grepped: CMakeLists 189/343, sound.c 896-920 confirmed); corrections: 9 — (1) F1 severity Critical->High (OOB static-table read, no write); (2) F2 severity Critical->High (same); (3) F8 effect corrected (padded/truncated length, not normal exact-count rejection) and dropped unsupported 'unaligned' claim; (4) S4 rewritten/downgraded Medium->Low per (3); (5) F11 removed false >2GB forward-clamp truncation sub-claim, added negative origin-start sign-extension case; (6) F16 expanded with s16-converter NULL derefs, memory-write realloc size wrap, ignored uninit finalisation errors; (7) added F19; (8) added F20; (9) coverage-table finding IDs updated for F16/F19/F20 (table already tiled 1-3725 contiguously, no range fixes).
- False positives removed/downgraded: 3 sub-claims — F8 exact-count-rejection effect, S4 exact-count rejection (downgraded/rewritten), F11 forward-clamp truncation. No whole confirmed finding removed; F1/F2 severity-downgraded.
- Missed findings added: F19 (negative left-shift UB in s32 converters), F20 (W64 fact/seek bounds).
- Coverage fixes: none to ranges; ID annotations only as above.
- Remaining unverified: runtime/libc behaviour (malloc(0), fseek past EOF, NaN codegen), A-law/mu-law table values, encoder corpus for S3/S4, caller rounding in sound.c beyond grep context, trusted-vs-untrusted WAV provenance.
