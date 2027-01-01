# Audit: src/zip.c
- Lines/bytes: 570 lines, 17878 bytes. Role: single-entry-point ZIP extractor (`zip_extract`) used by the updater to unpack a downloaded release archive into a staging directory; supports stored/deflate via libdeflate, creates directories/files/POSIX symlinks, and contains extensive hand-rolled defences against path traversal, malformed central directories, ZIP64 counts, oversized entries, and unsafe symlink targets. Overall risk: **Medium** — memory bounds handling is unusually careful and no plain POSIX `../` or absolute-path escape was found, but Windows path-normalisation can defeat the traversal check, there is no CRC/total-size limit, and several failures are silently reported as success.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-18 | Licence header | GPL notice | OK |
| 19-48 | Includes, signatures, methods, cap | Platform headers, libdeflate, EOCD/CD/local signatures, 512 MiB per-entry cap | F2, F7 |
| 49-65 | `zip_set_error`, `zip_read_u16/u32` | Bounded `vsnprintf`; little-endian readers (all callers bounds-checked) | OK |
| 66-110 | `zip_is_separator`, `zip_make_directories` | Separator test (backslash Windows-only); mkdir each component into 1024-byte buffer | F4; length check OK |
| 111-171 | `zip_path_has_parent_component`, `zip_path_is_safe`, `zip_link_target_is_safe` | Rejects empty/absolute/`..`-component/drive paths and absolute or `..` link targets | F1; POSIX logic OK |
| 172-202 | `zip_write_file`, `zip_write_symlink` | `fopen("wb")`, exact fwrite, fclose check, chmod `&0777`; POSIX remove+symlink | S1, F8; chmod error ignored (F4 note) |
| 203-247 | `zip_extract` open + tail read | NULL check, fopen, fseek/ftell, reads last ≤65557 bytes for EOCD search | F6, F7 |
| 248-304 | EOCD scan and validation | Front-to-back scan requiring comment-to-EOF and CD ending at EOCD; empty/oversize/ZIP64-count rejection | S3, F7; otherwise strong |
| 305-330 | CD load, decompressor alloc | malloc+fread directory, alloc libdeflate decompressor, init loop state | F2 (directory retained); error cleanup OK |
| 331-371 | Central-directory entry parse | Signature, fields, name bounds/512 cap, advance position, path-safety check | F1, F3; bounds OK |
| 372-398 | Mode, output path, directories | Unix mode if creator==3, `snprintf(dest/name)` checked, dir entries created and skipped | F4, F5 |
| 399-442 | Local header, data bounds, method | Reads local header, computes data offset, checks data within file and ≤512 MiB, stored size equality, method whitelist | F3, F7, S3 |
| 443-493 | Read + decompress + parent dirs | Allocates compressed+plain (≥1 byte), exact fread, libdeflate exact-size check or stored memcpy, creates parent via last `/` | F2, F4, F5; frees OK |
| 494-545 | Symlink / regular file write | POSIX: target <512, safety check, symlink; Windows: skip symlink. Else write file; errors abort | F5, F8, S1 |
| 546-570 | Cleanup and final validation | Frees decompressor/directory, closes file, rejects 0 handled, handled≠count, position≠directory_size | OK; catches extra/comment overshoot |

## Confirmed bugs
### [F1] Windows trailing dot/space components bypass the `..` check — Severity: High; Category: path traversal / untrusted archive
- Location: lines 115-149 (also link target 159-171, though symlinks are skipped on Windows).
- Evidence: `if(end - start == 2 && path[start] == '.' && path[start + 1] == '.') return 1;` and the only other Windows check is `if(strlen(name) > 1 && name[1] == ':')`.
- Why wrong: Win32 path normalisation strips trailing spaces and periods from each component, so a component that is not exactly `..` in the archive (`.. `, `.. .`, `... ` variants that reduce to `..`) is normalised to the parent directory when `fopen`/`_mkdir` consume `dest_dir/name` (line 380). Related Windows-only names are also unchecked: `:` in later components (NTFS alternate data streams, e.g. `file.txt:stream`, `dir/file:stream`), and reserved device basenames (`NUL`, `CON`, `AUX`, `COM1`…) with/without extension, which silently write to a device or fail instead of creating the named file.
- Trigger: Windows build, archive entry `.. /evil.exe` (dot-dot-space slash) or `sub/.. ./evil.exe`; passes `zip_path_is_safe`, then line 380-392/538 writes one level above `dest_dir`. Repeated components walk further up.
- Effect: arbitrary file write outside the staging directory during update extraction, contradicting the stated guarantee in `zip.h:32-34`; at minimum a silently missing/wrong file for ADS/reserved names.
- Suggested fix: on `_WIN32`, reject any component which, after trimming trailing `.`/` `, equals `.` or `..` (or simply reject any component ending in `.`/` ` except exactly `.`/`..` already rejected), reject `:` anywhere in the name, and reject reserved basenames (case-insensitive, before first `.`). Add unit archives for `.. /x`, `.. ./x`, `a:b`, `NUL.txt`.

### [F2] No total extracted-size or total-work limit (zip bomb / disk fill) — Severity: Medium; Category: DoS / resource exhaustion
- Location: lines 47-48, 283, 306, 419, 448, 462.
- Evidence: `#define ZIP_MAX_ENTRY_SIZE ((size_t)512 * 1024 * 1024)` is per-entry only; `entry_count` may be up to 65534; each entry allocates both `compressed` and `plain` while the whole central directory stays allocated.
- Why wrong: nothing caps cumulative uncompressed bytes, cumulative entries' output, or compression ratio. A small archive of many highly-compressible distinct entries can each expand to 512 MiB. Even one stored 512 MiB entry is held twice in RAM (compressed + plain copy, lines 448/462/481) plus the directory.
- Trigger: crafted/corrupt update archive with e.g. 200 entries of 512 MiB of zeros (tiny deflate streams), or one 512 MiB stored entry on a low-RAM machine.
- Effect: disk filled in/around staging, update failure, possible system-wide ENOSPC for other processes; ~1 GiB transient RAM for a single max entry.
- Suggested fix: track cumulative uncompressed bytes and abort past a release-appropriate cap (and/or check free space); stream stored entries and ideally deflate output to file in chunks instead of two full buffers; free/avoid retaining directory if streaming the CD.

### [F3] No CRC or local/central consistency check; malformed names/flags accepted — Severity: Medium; Category: integrity / malformed input
- Location: lines 339-365, 402-417, 428-442, 470-482.
- Evidence: central fields read at 339-347 skip CRC-32 (+16) and general-purpose flags (+8); local header use at 408-410 reads only name/extra lengths, never local method/flags/CRC/sizes/name; stored path is `memcpy(plain, compressed, uncompressed_size)` with no checksum.
- Why wrong: (a) A bit-flipped stored entry, or a deflate stream decoding to the right length with wrong bytes, extracts "successfully" — an executable/data file can be silently corrupted. (b) Encryption flag, local method/name differing from central, and data-descriptor inconsistencies are never detected (encrypted stored data would be written as ciphertext). (c) Embedded NULs in the entry name (`memcpy(name,...); name[name_length]=0;`, lines 361-362) are not rejected: safety/path use the truncated C string while `is_directory` (line 390) uses the last raw byte, so `a\0x`/`a\0y` collide and overwrite, and `a\0/` is treated as a directory named `a`. Same truncation applies to symlink targets (506-510).
- Trigger: flip one byte in a stored entry's data; or two entries differing only after an embedded NUL.
- Effect: incomplete/wrong install reported as success; parser differential versus other unzip tools. (Whether the updater verifies an archive hash elsewhere was not verified — see Cross-file checks — which would reduce, not eliminate, the local/central and NUL issues.)
- Suggested fix: compute CRC-32 of `plain` (libdeflate provides `libdeflate_crc32`) and compare with central CRC; compare local vs central name/method/flags (allowing zero local sizes only when flag bit 3 set); reject encryption flag bit 0; reject `memchr(name,0,name_length)` and NUL in symlink target.

### [F4] Directory-creation (and chmod) errors are ignored; success can mean "not created" — Severity: Low; Category: ignored errors / silent incomplete install
- Location: lines 82-110, 391-397, 487-492, 187-188.
- Evidence: `mkdir(buffer, 0755);` / `_mkdir(buffer);` results discarded; function returns 0 unless length is 0/≥1024. Parent creation at line 490 also discards the return value; `chmod(...)` result discarded.
- Why wrong: the caller's `if(zip_make_directories(path) != 0)` error branch (392) is effectively dead for permission/exists-as-file failures. A directory entry whose path already exists as a regular file, or cannot be created, is `continue`d past and extraction can return 0 (final checks only count entries/position, 551-568).
- Trigger: archive ending with `a/b/` where `dest/a` is a pre-existing regular file, or a read-only destination containing only directory entries.
- Effect: missing directories / wrong permissions reported as a successful unpack; later game code fails obscurely. For file entries the subsequent `fopen` usually catches it, with a misleading "could not write" message.
- Suggested fix: check mkdir result; on `EEXIST` stat and require `S_ISDIR` (and not a symlink if hardening per S1), else return -1; propagate line 490 result; treat chmod failure as error or at least log.

### [F5] Windows: symlinks silently skipped, backslash subpaths not created — Severity: Low; Category: platform correctness / silent incomplete install
- Location: lines 390-391, 487-492, 530-535.
- Evidence: Windows symlink branch `free(plain); continue;` returns overall success with the link missing. Parent creation uses only `strrchr(path, '/')`, while lines 72-80/390 explicitly treat `\` as a separator on Windows.
- Why wrong: an archive containing a symlink installs without it yet reports success (comment assumes release archives have none, but then it should fail loudly like other unsupported features). An entry `sub\file.txt` with no preceding `sub\` directory entry truncates the path at the `dest/name` slash, creates only `dest`, and `fopen("dest/sub\file.txt")` fails, aborting the whole extraction.
- Trigger: Windows, symlink entry; or backslash-separated file entry without explicit directory entries.
- Effect: broken install reported OK, or spurious total update failure.
- Suggested fix: return an error for symlink entries on Windows (or materialise a copy); find parent via last `/` or `\` on Windows (use `zip_is_separator` scan).

### [F6] Empty `dest_dir` extracts to filesystem root — Severity: Low; Category: edge case / API contract
- Location: lines 204-208, 380.
- Evidence: only `if(!zip_path || !dest_dir)` is checked; path is `snprintf(path, ..., "%s/%s", dest_dir, name)`.
- Why wrong: `dest_dir=""` yields `/name`, an absolute path, defeating the relative-to-destination intent. Empty `zip_path` is harmless (fopen fails), empty dest is not.
- Trigger: caller passes `""` (e.g. unset config/staging path).
- Effect: writes to `/` (permission permitting) instead of failing.
- Suggested fix: reject `!*dest_dir` (and arguably `!*zip_path`) as invalid arguments.

### [F7] 32-bit `long` overflow/UB and >2 GiB failure on Windows — Severity: Low; Category: portability / signed overflow
- Location: lines 221, 230-233, 267-270, 312, 403, 410-413.
- Evidence: `long file_size = ftell(file);`, `(long) directory_offset + (long) directory_size != record_position`, `long data_offset = (long) local_offset + 30 + local_name_length + local_extra_length;` computed before the bounds check at 411.
- Why wrong: `long` is 32-bit on Windows (LLP64). Converting u32 values >`LONG_MAX` is implementation-defined and the additions can signed-overflow (UB) for crafted EOCD/local-offset values before later checks reject them; in practice MSVC wraps and the size/fseek checks then fail, so no bypass was found. Separately, archives ≥2 GiB make `ftell` fail/return -1 on Windows and are rejected as "not a zip archive" even if otherwise valid and under per-entry caps.
- Trigger: crafted EOCD with directory offset/size near `0x80000000`; or a >2 GiB release archive on Windows.
- Effect: UB on hostile input (compiler-dependent), spurious rejection of large archives.
- Suggested fix: use `int64_t` with `fseeko/ftello` (POSIX) / `_fseeki64/_ftelli64` (Windows), range-check u32 fields in 64-bit before any cast/addition.

### [F8] Later file entry overwrites through an earlier archive-created symlink of the same name — Severity: Low; Category: type confusion / integrity
- Location: lines 494-528 (symlink creation), 538 + 173-176 (`fopen(path,"wb")` follows symlinks).
- Evidence: symlink `a -> b` is created; a subsequent regular entry also named `a` is written with `fopen`, which truncates/writes `b`, leaving `a` a symlink.
- Why wrong: extracted tree differs from the archive contents (b's content replaced, no regular file `a`) yet extraction succeeds. The same applies to a file entry whose final component is a symlink generally (see S1 for the pre-existing/outside variant). Directory-vs-file and file-vs-symlink sequences are handled inconsistently (`remove` for symlinks, ignored mkdir for dirs per F4, fopen failure for file-over-dir).
- Trigger: entries `b` (file), `a -> b` (symlink), `a` (file) in that order on POSIX.
- Effect: silent content substitution within the destination; surprising install tree.
- Suggested fix: `lstat` the final component before writing; unlink an existing symlink (or reject duplicate names / type changes) so a regular entry always creates a regular file. Rejecting duplicate entry names outright is simplest for release archives.

## Suspected issues / needs runtime test
### [S1] Pre-existing symlinks/FIFOs in destination are followed — Severity: Medium (suspected); Category: path traversal via destination state
- Location: lines 82-110, 173-188, 487-492, 538.
- Evidence: no `lstat`/`O_NOFOLLOW` anywhere; `zip_make_directories`, `fopen("wb")`, and `chmod` all follow symlinks in parent and final components. Archive-created links alone cannot escape (targets have no `..`/absolute, and depth only increases), but a link already in `dest_dir` can: entry `link/evil` or file entry `link` writes/chmods the link target outside.
- Why suspected: the sole caller snippet passes a `staging` dir that was apparently just emptied (updater.c:1753-1756), which may mitigate this in integration; `zip.h`'s contract ("must never write outside", zip.h:32-34) does not state the destination must be pristine, and emptying thoroughness/races were not verified.
- Test: pre-plant `dest/link -> /tmp/outside`, extract archive containing `link/evil.txt` and one containing file `link`; check `/tmp/outside`. Also pre-plant a FIFO at an entry path — `fopen("wb")` may block indefinitely. And place the archive itself inside `dest_dir` with an entry of the same name to test self-truncation mid-read.
- Suggested fix: require/verify empty destination, or open components with `openat`+`O_NOFOLLOW` (POSIX) / reparse-point checks (Windows); unlink final component before create.

### [S2] Partial extraction on error; no pre-validation pass — Severity: Medium (suspected); Category: atomicity
- Location: lines 331-545 (entries written as parsed; `break` on first error), 177-182 (truncate-then-write).
- Evidence: an unsafe/corrupt last entry, ENOSPC, or decompression failure leaves all earlier entries written and the failing file possibly truncated/partial; there is no rollback.
- Why suspected: caller uses a staging directory and checks the return value (updater.c:1756-1760), so a partial tree may simply be discarded; whether staging is ever promoted after failure, or reused without cleaning (compounding S1/F8), was not verified.
- Test: archive with valid first entry + unsafe last entry into a populated dir; confirm first entry remains and pre-existing same-name file was truncated. Check updater promotion path.
- Suggested fix: validate all entries (names, sizes, methods, CRCs) in a first pass before writing, or document/enforce staging+discard-on-error; write files to temp names and rename.

### [S3] Parser differentials: overlapping data, multi-disk fields, front-to-back EOCD scan — Severity: Low (suspected); Category: malformed archive handling
- Location: lines 259-275, 283-285, 411-417.
- Evidence: EOCD disk numbers / entries-on-this-disk (+4/+6/+8) are ignored while total count (+10) is trusted; entry data may overlap the central directory/EOCD/other entries (only checked against EOF); EOCD scan takes the first signature satisfying comment-length and CD-end equations rather than the last.
- Why suspected: a crafted archive could be interpreted differently here than by the tool that produced/verified it (e.g. multi-disk set, or a fake EOCD embedded in CD/file data meeting both equations, or entries whose data is the CD itself). No memory-safety consequence was found — all reads remain bounds-checked — so impact is content confusion only. Also unverified: whether libdeflate rejects trailing garbage after the deflate stream within `compressed_size`.
- Test: craft multi-disk EOCD, overlapping local/central data, embedded fake EOCD, and deflate stream with trailing junk; compare extraction vs `unzip -t`.
- Suggested fix: reject non-zero disk fields / count mismatch; require `data_offset+compressed_size <= directory_offset`; keep front scan (documented rationale is sound) but consider also verifying CD signature at `directory_offset` before accepting an EOCD candidate.

### [S4] TOCTOU races on destination paths — Severity: Low (suspected); Category: race condition
- Location: lines 487-538 and helpers.
- Evidence: path safety is lexical; directory creation, symlink check, and file write are separate pathname operations with no fd-relative traversal.
- Why suspected: a local attacker able to write to the staging dir during extraction could swap a created directory/file for a symlink between check and write. Requires local write access to a presumably user-owned staging dir, hence low.
- Test: inotify-style swap of `dest/sub` for a symlink mid-extraction (hard to time; mainly a design review point).
- Suggested fix: fd-relative `openat` traversal as in S1 if the threat model includes local attackers; otherwise document staging must be private.

## Gameplay / physics / feel risks
N/A directly — no gameplay, physics, rendering, or input code. Indirect player-facing risk is update integrity/availability: F1/F3/S2 can produce a corrupt or partially-updated install (crashes/missing assets on next launch), and F2 can fail updates by filling the disk. No frame-rate/hot-path concerns; extraction is a one-off updater operation, though per-entry full buffering (F2) can hitch/OOM on low-end machines during update.

## Suggestions (not bugs)
1. Cache created parent directories instead of `mkdir`-ing every component for every file (lines 487-492 + 89-100): O(entries×depth) syscalls become O(directories); low risk, faster large updates.
2. Apply archived directory permissions (currently dirs always `0755 & ~umask`, lines 97/107; only file mode is honoured): preserves private/executable dirs; must clamp like files (`&0777`) and apply after extraction so read-only dirs don't block writes.
3. Explicitly reject ZIP64 sentinels in directory offset/size and per-entry sizes/local offset with the clear ZIP64 message (currently some fall through to "not a zip"/"too large"/fseek failure, lines 270/293/403): better diagnostics, trivial effort.
4. Windows long-path/Unicode support (`\\?\` prefix + wide APIs, or at least document limits): names are capped at 511 and paths at 1023 here, but `fopen`/`_mkdir` still fail around 260 chars and mangle non-ANSI names; medium effort, only if release paths grow.
5. Sanitise entry names in error messages (lines 368, 382, 404…): archive-controlled newlines/control/ANSI sequences flow into `err` and thence the updater log — log-forging nuisance; strip non-printables when formatting.
6. Relax POSIX over-rejections for compatibility: leading `\` in a name/target is rejected even where backslash is an ordinary character (lines 136, 162), and DOS directory attribute (external attrs low byte `0x10`) without trailing slash is treated as a file (line 391): only matters for non-release archives; low priority.
7. `fsync` files/directories before reporting success if the updater immediately execs/replaces the game: avoids a crash leaving a "successfully extracted" but torn install; small perf cost during update only.

## Cross-file checks
- `src/zip.h:25-38` — contract consulted: stored/deflate only, traversal rejection promised, 0/negative return with `err` text. Used to judge F1/F5/S1.
- `src/updater.c:1753-1760` (grep context only) — sole caller found: `zip_extract(archive_path, staging, err, sizeof(err))`, preceded by emptying the update folder and followed by failure state + log of `err`. Used to judge S1/S2 mitigation. The emptying implementation, archive download/hash verification, size caps, and staging promotion were NOT read, so no claim is made about them.
- No other callers of `zip_extract` exist in `src/` per grep.

## Coverage statement
Read all of `src/zip.c`, lines 1-570 (570 lines, 17878 bytes), in one numbered pass; block table tiles 1-570 contiguously. Cross-file: only the grep snippets and `zip.h` listed above; no other file was read in full. Could not verify: Windows runtime behaviour (F1/F5 normalisation and reserved-name claims are from Win32 path rules, not executed here), libdeflate trailing-garbage acceptance (S3), updater-side hash/size checks and staging lifecycle, and actual release-archive contents (symlinks, backslash names, sizes). Memory-safety paths (bounds, frees on every error branch, name/target/path buffers) were checked by inspection only, not by fuzzing or sanitizer runs.
