# Audit: src/file.c
- Lines/bytes: 325 lines, 9153 bytes.
- Role: Platform file abstraction for KyroSpades: directory listing (real FS + Android APK assets via JNI/AAssetManager), open/printf/close over `FILE*` or SDL `RWops`, whole-file loading, existence/size helpers, URL forwarding, and little-endian buffer readers used by model parsing. Most logic is small and recently hardened (size caps at `INT_MAX`, short-read checks, NUL termination, shell-free URL path), but the API surface is precondition-heavy: no NULL/bounds checking, void error reporting, and Android fallback semantics that can silently shadow packaged assets.
- Overall risk verdict: **Medium.** No remotely-triggerable crash is proven from this file alone; main risks are unsafe buffer-reader contract on untrusted model data, silent persistence failures, and Android asset shadowing/truncation fallbacks.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-19 | License header | GPL notice | OK |
| 20-37 | Includes | stdlib/stdio/string, POSIX dirent/unistd/stat, common/log/file/window headers | S1, F11 (no direct `<stdarg.h>`, unused fcntl/log) |
| 38-69 | `file_asset_manager` (Android JNI) | Lazily gets `AAssetManager` via SDL JNI, pins Java object with global ref | F7, F10 suspected |
| 70-111 | `file_dir_list` | `opendir/readdir` first, AAssetDir fallback on Android; skips `.`/`..` | F3, F2, F14 |
| 112-121 | `struct file_handle`, type enum | Opaque Android handle wrapping `FILE*`/`SDL_RWops*` | OK; corrupt-type fallthrough noted in F5 |
| 122-130 | `file_url` | Forwards to `window_open_url` (no shell) | OK as far as visible; NULL handling delegated, unverified |
| 131-140 | `file_dir_exists` | `opendir` probe | F8 suspected (permission/asset blindness) |
| 141-150 | `file_dir_create` | Single-level `mkdir`, `EEXIST`+exists check; Windows/POSIX variants | OK for literal callers; F8 |
| 151-162 | `file_exists` | Android: open+close probe; else `access(F_OK)` | F8 suspected (FIFO block) |
| 163-181 | `file_handle_size` | `SDL_RWsize` or seek-END/ftell/seek-SET, rejects `<0`/`>INT_MAX` | Mostly good; position reset, F6 |
| 182-189 | `file_size` | Open/size/close, errors collapse to 0 | F12 low |
| 190-222 | `file_load_sized` | Whole-file load, `size+1` malloc, partial-read loop (SDL) / exact `fread` check, NUL-terminates | F6 |
| 223-226 | `file_load` | Wrapper without size out-param | OK |
| 227-258 | `file_open` | Android: fopen, SDL asset fallback for read modes, `/sdcard/KyroSpades/` legacy fallback; else fopen | F4, F13, F9 suspected |
| 259-291 | `file_printf` | `vfprintf`, or format-to-heap + `SDL_RWwrite` loop for SDL handles | F5, F2 |
| 292-306 | `file_close` | `SDL_RWclose`/`fclose`, frees handle | F5, F2 |
| 307-325 | `buffer_readf/32/16/8` | Byte-wise little-endian reads, float via memcpy | F1 |

## Confirmed bugs
### [F1] Buffer readers have no bounds contract — OOB read and signed overflow on bad index — Severity: Medium; Category: memory safety / untrusted input; Location: lines 308-325
Evidence: `return ((unsigned int)buffer[index + 3] << 24) | ... | (unsigned int)buffer[index];` and `return buffer[index];` — no length parameter exists in `file.h:37-40` either.
Why wrong: Negative `index`, `index` past end, or `index` near `INT_MAX` (so `index+3` itself is signed-overflow UB before any access) all read out of bounds. The function cannot check even if it wanted to; safety depends entirely on every caller pre-validating. Cross-file grep shows the sole caller family is KV6 model parsing (`model.c:261-339`) on file bytes, i.e. potentially downloaded/untrusted models; a validation block exists around `model.c:323-339`, but the earlier parse path at `model.c:261-304` could not be verified as fully guarded from grep context alone, so exploitability is unproven — hence Medium, not High. Byte-wise reads are at least alignment/endian safe, and `buffer_readf` correctly uses memcpy.
Trigger: truncated/corrupt `.kv6` whose header counts drive `index` past the loaded buffer, if any parse path skips validation.
Effect: heap OOB read, crash, or garbage voxel counts feeding later allocations.
Suggested fix: add length-aware variants, e.g. `bool buffer_read32_checked(const unsigned char* b, size_t len, size_t index, uint32_t* out)` with `index <= len-4` check, migrate model parsing, keep old symbols only as wrappers for proven-internal uses. At minimum document precondition in `file.h` and assert `index >= 0`.

### [F2] NULL arguments crash instead of failing cleanly — Severity: Low; Category: robustness; Location: lines 78-86, 260-288, 293-305 (also 132-160, 228-256)
Evidence: `cb(entry->d_name, user);` with no `cb`/`path` check; `if(f->type == FILE_SDL)` dereferences `file` unchecked; desktop `fclose((FILE*)file);` — `fclose(NULL)` is UB (glibc segfaults), unlike `free(NULL)`.
Why wrong: `file_open` returns NULL on failure, so `file_close(f)` / `file_printf(f,...)` on a failed open is the single most likely caller mistake, and this API makes it a crash rather than a no-op. Same for `file_open(NULL,mode)`, `strchr(mode,'r')` with NULL mode, and `file_printf(f,NULL)` (`vfprintf`/`vsnprintf` with NULL fmt is UB); NULL `path` to the dir helpers is platform-dependent (`opendir(NULL)` may merely fail on desktop, but the Android asset fallback would receive it unchecked). Grep shows current callers pass literals and (unverified) presumably check opens, so this is latent, not proven live.
Trigger: any future/edge caller forgetting an open check, e.g. disk-full config save path.
Effect: crash during error handling, masking the original failure.
Suggested fix: guard at entry: `if(!file || !fmt) return;` in printf, `if(!file) return;` in close, `if(!path || !cb) return -1;` in dir_list, `if(!name || !mode) return NULL;` in open, `if(!path) return 0;` in dir helpers.

### [F3] Android directory listing: empty/partial real directory permanently shadows APK assets; missing dir returns 0, not documented -1 — Severity: Medium; Category: logic / feature silently not working; Location: lines 78-111
Evidence: `if(dir) { ... return count; }` — asset fallback only runs if `opendir` fails entirely. Comment at 95-97 admits AAssetDir returns empty listing for missing dirs, so `return count;` yields 0, contradicting the header comment at 72-73 ("-1 if the directory could not be opened anywhere").
Why wrong: Once anything creates e.g. `png/bg/` in the writable CWD (user custom background, `file_dir_create`, unpacker), packaged backgrounds in the APK become invisible — empty dir means zero backgrounds, one custom file means only that file. This is the same silent-degradation class the comment says the fallback was added to fix. Of the callers found, only `texture.c:593,668` test `<=0`; `skins.c:297` and `hud.c:7739` ignore the return and `demo.c:93` stores it (later use unverified), so the 0-vs--1 contract break is mostly masked today but traps future callers. The same precedence exists per-file in `file_open` (234-241): an empty/stale regular file shadows the packaged asset entirely, with no fallback on later parse failure. Related: asset lookup uses `path` verbatim, so `./png/bg`, trailing-slash, or absolute paths that work on desktop likely miss in AAssetDir (needs runtime test, see Suspected).
Trigger: Android install where `png/bg` exists in external storage but is empty/partial.
Effect: menu backgrounds / skin / map rosters silently missing packaged entries.
Suggested fix: merge both sources (list real dir, then asset dir, dedupe by name in caller or via a small seen-set), or fall back to assets when real count is 0; return -1 when both yield nothing and neither opened. Normalize path (strip `./`, trailing `/`) before `AAssetManager_openDir`.

### [F4] Legacy `/sdcard` fallback truncates long names and honours `../` traversal — Severity: Low; Category: path handling / security; Location: lines 243-249
Evidence: `char str[256]; snprintf(str, sizeof(str), "/sdcard/KyroSpades/%s", name); handle->internal = fopen(str, mode);`
Why wrong: (a) Names longer than 236 chars (19-char prefix + NUL in the 256-byte buffer) are silently truncated, so a *different* file than requested can be opened — in a write mode that means truncating/writing the wrong file. Current write callers use short literals, but `file_load_sized` callers pass variable paths (`hud.c:6456,6784`, `network.c:881`, `model.c:346`). (b) `name` containing `../` escapes both CWD-relative intent and the `/sdcard/KyroSpades/` prefix; combined with the primary `fopen(name, mode)` at 234, a server-influenced map/file name could read arbitrary readable local files into a parser. Whether any name is actually attacker-controlled was not verified — truncation is confirmed, traversal exploitability is suspected; severity is Low because the fallback only runs after the primary fopen and SDL asset open have both failed and no long/attacker-controlled name was verified. (c) In a read mode, a directory at `name` makes `fopen` succeed on Linux, so the SDL asset fallback is skipped and the load later fails instead of using the packaged file.
Trigger: long path >236 chars; or `../../` in a downloaded map name on Android.
Effect: wrong-file read/write; potential local-file disclosure into parsers/logs.
Suggested fix: check `snprintf` return `>= (int)sizeof(str)` and fail; reject absolute names and `..` components for asset/legacy fallbacks (or canonicalize and prefix-check); `stat`+`S_ISREG` before accepting the fopen result for read modes.

### [F5] All write/flush errors are silently swallowed — Severity: Medium; Category: ignored errors / data loss; Location: lines 260-306
Evidence: `vfprintf((FILE*)f->internal, fmt, args);` return ignored; SDL branch `if(!n) break;` then frees and returns void; `fclose(...)`/`SDL_RWclose(...)` returns ignored at 297-304; `file_printf`/`file_close` are `void` in `file.h:27-28`.
Why wrong: Disk-full, quota, or I/O errors during config (`config.c:561-569`), pinned servers (`hud.c:6743`), skin flips (`skins.c:92-98`), and especially client keys (`client_key.c:121-128`) produce truncated files that callers believe saved successfully; the failure only surfaces next launch as lost settings/keys. Also: if the second `vsnprintf` at 273 fails (encoding error) after the sizing call succeeded, `length` bytes of uninitialized heap are written; and a corrupt `type` (neither enum) silently drops output and leaks `internal` in close.
Trigger: full storage on Android while saving config/keys.
Effect: silent data loss, possibly corrupt config parsed next start.
Suggested fix: make `file_printf` return `int` (bytes or -1) and `file_close` return fclose status; check `vsnprintf` second return; at minimum `log_warn` on failure (log.h is already included but unused). Note the SDL printf branch is near-dead: `file_open` only creates `FILE_SDL` for read modes, so it only fires for `r+`-style opens no caller uses.

### [F6] Whole-file load has no size cap and races file growth — Severity: Medium; Category: resource exhaustion / TOCTOU; Location: lines 166-222
Evidence: size accepted up to `INT_MAX` (171, 179), then `malloc((size_t)size + 1)` and full read; no per-caller limit.
Why wrong: A crafted/corrupt multi-hundred-MB map, model, or news file forces a matching allocation (plus parser copies) — OOM kill on low-RAM Android rather than a clean error. If the file grows between `file_handle_size` and `fread`, the tail is silently truncated and `size_out` reports the old size (parser sees a cut file with no error); if it shrinks, load fails outright. `file_handle_size` also resets position to 0 rather than restoring it (177-180) — harmless for current fresh-handle uses, surprising as a helper. Positives: `>INT_MAX` rejected before allocation, short reads checked, empty file returns valid `""`, `size_out` zeroed on failure.
Trigger: oversized downloaded map/model in cache; concurrent writer appending config/log.
Effect: OOM/crash or silently truncated parse.
Suggested fix: add `file_load_sized_limit(name, size_out, max)` with sane caps per caller (config/news small, maps/models bounded); after reading, probe one extra byte to detect growth and either retry or fail.

### [F12] `file_size` collapses missing/empty/error/oversize to 0 — Severity: Low; Category: API ambiguity; Location: lines 183-189
Evidence: `if(!f) return 0; ... return n < 0 ? 0 : n;`
Why wrong: Callers cannot distinguish "empty file" from "does not exist" or ">2GB". Grep found no external caller of the function (only unrelated locals), so impact today is nil; it is dead, misleading API.
Trigger: a future caller using `file_size(...)==0` to mean "missing" (or "empty").
Effect: wrong branch on empty vs missing vs >2GB files; none today (no caller).
Suggested fix: return -1 on error, or delete the function.

### [F13] Android write fallback silently relocates writes to shared legacy `/sdcard/KyroSpades/` — Severity: Medium; Category: path handling / secret exposure; Location: lines 243-249
Evidence: the legacy fallback `snprintf(str, sizeof(str), "/sdcard/KyroSpades/%s", name); handle->internal = fopen(str, mode);` runs for every mode, not only reads; verified write callers include `client_key.c:116` (`file_open(CLIENT_KEY_FILE,"w")`, secret written at `client_key.c:126`), `config.c:538`, `hud.c:6740`, `skins.c:89`.
Why wrong: if the primary `fopen(name, mode)` at 234 fails (missing/unwritable CWD directory) but the legacy shared-storage directory exists and is writable, config/client-key data is written there — following any symlink planted in that shared directory — instead of the open failing where the caller can report it. Later reads check CWD, then SDL assets, then legacy, so once a CWD copy exists the legacy copy is shadowed and the two copies silently diverge.
Trigger: Android/legacy install where the CWD target directory is missing or unwritable while `/sdcard/KyroSpades/` exists and is writable, then saving config or client keys.
Effect: secret-bearing file in shared storage (compounds F9), or settings/keys apparently lost when a CWD copy later shadows the legacy one.
Suggested fix: restrict the legacy fallback to pure read modes (`"r"`/`"rb"` only, not `w`/`a`/`r+`); a failed primary write open must fail. Never route secret files through it.

### [F14] `file_dir_list` swallows `readdir` errors and returns a partial count as success — Severity: Low; Category: ignored errors; Location: lines 80-90
Evidence: `while((entry = readdir(dir)) != NULL) { ... } closedir(dir); return count;` — `errno` is never cleared or checked, so NULL-for-error is indistinguishable from NULL-for-EOF in this code.
Why wrong: a mid-scan error returns a partial count >= 0 as if the listing were complete, and because `opendir` succeeded the Android asset fallback is never tried; an immediate error returns 0, indistinguishable from an empty directory (compounding F3).
Trigger: I/O error or directory mutation/permissions change during the scan.
Effect: silently incomplete background/skin/map roster treated as authoritative (only callers testing `<=0` with count 0 fall back).
Suggested fix: clear `errno` before each `readdir` call and, if it is set when NULL is returned, log and return -1; note callbacks have already fired for the partial entries, so cleanly falling back to assets requires collecting names first and deduping rather than invoking `cb` inline.

## Suspected issues / needs runtime test
### [F7] JNI asset-manager bootstrap: unchecked class/exceptions, global-ref leak on failure — Severity: Medium (suspected); Category: JNI robustness; Location: lines 47-68
Evidence: `jclass cls = (*env)->GetObjectClass(env, activity); jmethodID mid = (*env)->GetMethodID(env, cls, ...)` — `cls` never NULL-checked; no `ExceptionCheck`/`ExceptionClear` anywhere; `jobject global = NewGlobalRef(...); mgr = AAssetManager_fromJava(env, global);` — if `global` is NULL (OOM) it is passed straight in, and if `mgr` ends NULL the global ref is leaked and every retry leaks another.
Why suspected: triggers need OOM or a throwing `getAssets()`, unlikely on the SDL activity; but further JNI calls / returning to Java with a pending exception is unsafe (`DeleteLocalRef` at 65-66 is among the calls permitted with a pending exception, so those two are not themselves the problem).
Test: fault-inject by stubbing `getAssets` to throw / return null in a debug build; watch logcat for JNI warnings and check ref counts over repeated `file_dir_list` calls.
Fix sketch: NULL-check `cls`, check+clear exceptions after each call, only `NewGlobalRef` once `mgr` creation is known-good, delete global ref if `fromJava` returns NULL.

### [F8] Existence probes misreport special files and permissions — Severity: Low (suspected); Category: edge cases; Location: lines 132-162
Evidence: `file_dir_exists` is pure `opendir` (fails without read permission, and never sees APK asset dirs, unlike `file_exists`/`file_dir_list`); Android `file_exists` does `file_open(name,"rb")`, and `fopen` on a FIFO blocks until a writer appears, whereas desktop `access(F_OK)` returns instantly. Android `file_exists` also returns 0 for an existing but unreadable (e.g. write-only) file because the probe needs read permission, where desktop `access(F_OK)` returns 1.
Test: `chmod 000` a dir and check `file_dir_exists`/`file_dir_create` result; `mkfifo` in CWD on Android and call `file_exists` (expect hang); check `file_dir_exists("png/bg")` on Android with assets-only dir.
Fix sketch: use `stat`+`S_ISDIR` for dir_exists; for Android exists, prefer `AAssetManager_open`/stat-style probe over fopen, or `stat` first and reject non-regular files.

### [F9] Secret-bearing files created with default umask permissions — Severity: Medium (suspected); Category: security integration; Location: lines 234, 247, 256 (fopen with no mode restriction)
Evidence: cross-file grep shows `client_key.c:116` opens the Ed25519 seed file via `file_open(CLIENT_KEY_FILE,"w")` and writes secrets at `client_key.c:126`; this file offers no restrictive-permission open variant.
Why suspected: on Android app-private storage this is fine; on desktop with umask 022 the key file is world-readable. Actual CWD/permissions unverified.
Test: run desktop build, save a client key, `ls -l` the file.
Fix sketch: add `file_open_private` using `open(O_CREAT|O_WRONLY|O_TRUNC, 0600)` + `fdopen`, use it for keys; chmod existing file on load.

### [F10] `file_asset_manager` static cache is a data race if called off the SDL thread — Severity: Low (suspected); Category: concurrency; Location: lines 48-67
Evidence: unsynchronized `static AAssetManager* mgr` check-then-set; comment asserts SDLThread-only, but nothing enforces it and `file_dir_list` is a public API.
Test: call `file_dir_list` concurrently from two threads under TSan/ASan on Android; look for double global-ref / torn pointer.
Fix sketch: initialize once during startup on the main thread, or guard with `pthread_once`/atomic.

### [F11] Build-configuration portability: `USE_ANDROID_FILE` vs `__ANDROID__` vs SDL/stdarg assumptions — Severity: Low (suspected); Category: portability; Location: lines 21-41, 152-305
Evidence: JNI/asset code requires both `USE_ANDROID_FILE && __ANDROID__` (38, 92), but handle/SDL code requires only `USE_ANDROID_FILE` (167, 200, 229, 263, 294); `va_list` used at 261 with no direct `<stdarg.h>`; SDL types used with no direct SDL include (relies on `common.h:86` under `USE_SDL`); unconditional `<dirent.h>/<unistd.h>` excludes MSVC.
Why suspected: defining `USE_ANDROID_FILE` without `USE_SDL` (or a non-SDL backend, which `window.h:143-147` suggests exists) likely fails to compile; `/sdcard` fallback would also activate on non-Android SDL builds. Build matrix not inspected.
Test: compile file.c with `-DUSE_ANDROID_FILE` and without `USE_SDL`; compile with MSVC/`/std:c11` if that target is claimed.
Fix sketch: include `<stdarg.h>` directly; `#error` if `USE_ANDROID_FILE && !USE_SDL`; align the Android guards.

## Gameplay / physics / feel risks
N/A directly — no gameplay, physics, timing, or rendering code. Indirect feel risks only: F3 (missing menu backgrounds/rosters on Android), F6 (load hitches/OOM on big maps; whole-file synchronous load on caller thread), and F5 (settings silently not persisting). `buffer_read*` and per-byte `file_printf` in skins are load/save-time, not per-frame hot paths.

## Suggestions (not bugs)
- S1: Drop unused `<fcntl.h>` and `log.h` (or use log.h per F5); add `<stdarg.h>`. Benefit: IWYU hygiene, fewer transitive-include surprises. Risk/effort: trivial.
- S2: Document in `file.h` that `file_dir_list` callback names are borrowed (invalid after next iteration — `readdir`/`AAssetDir` storage) and must be copied if retained. Benefit: prevents a classic use-after-invalidate in roster collectors. Effort: comment only; verify collectors copy.
- S3: Dedupe `file_dir_create` Windows/POSIX branches with a macro; support parent creation or document single-level. Callers (`main.c:2711-2719`, `recorder.c:335-339`) currently create parents manually and mostly ignore results. Effort: small.
- S4: `_Static_assert(sizeof(float)==4)` for `buffer_readf`; consider `static inline` buffer readers in the header to cut per-voxel call overhead in KV6 parsing. Effort: small; measure first.
- S5: Avoid `file_exists`+`file_load_sized` double-open pattern seen at `model.c:344-346`, `network.c:879-881`, `hud.c:6782-6784` (TOCTOU + extra I/O, and on Android an extra asset open). Just attempt the load. Effort: small per caller.
- S6: Log once on asset-manager failure (do not permanently cache a negative result — an early transient failure before SDL/JNI is ready would then disable assets for the process lifetime); currently a broken JNI path retries the full reflection dance on every `file_dir_list` call. Effort: small.

## Cross-file checks
- `file.h:26-41` — public contract: no NULL/bounds/error documentation; `void` printf/close; buffer readers take no length (F1, F2, F5).
- `window.h:181` — `window_open_url(const char*)` declaration only; its NULL/URL validation (window.c:1743+) not read, so `file_url` safety is delegated/unverified.
- `common.h:30,75-86` (grep) — SDL included only under `USE_SDL`; basis for F11.
- Grep (capped 25 hits/symbol): `buffer_read*` only in `model.c:261-339` incl. validation at 323-339 (F1); `file_load*` callers in config/font/hud/map/model/network/sound/skins/td_server incl. variable paths (F4, F6); `file_open` write callers all literals incl. `client_key.c:116,126` secrets (F9); `file_dir_list` callers `demo.c:93`, `hud.c:7739`, `skins.c:297`, `texture.c:593,668` (F3); `file_size` no external caller (F12); `USE_ANDROID_FILE` also in `sound.c:905`, `texture.c:654`.
- No other file was read in full; caller bodies (open-result checks, callback name copying, path provenance) were not verified.

## Coverage statement
Read lines 1-325 of 325 (whole file, numbered) in one pass; block table tiles 1-EOF contiguously. Cross-file evidence is grep-level only as listed above, capped per symbol. Not verified: Android/JNI runtime behaviour, SDL_RWops semantics on each platform, build-flag matrix (which of USE_ANDROID_FILE/USE_SDL/OS_WINDOWS combos actually ship), caller-side NULL checks and path provenance, and `window_open_url` internals. Findings depending on those are labelled suspected with tests.

## Verification pass 1
- Source lines re-read: 325; findings checked: 12 original findings (7 confirmed incl. F12, 5 suspected) plus 6 suggestions; corrections: 8 — (1) coverage-table ID fixes (see below); (2) F2 qualified NULL-path crash claim as platform-dependent and added NULL `fmt` to `file_printf`; (3) F3 corrected caller return-check claim (only texture.c tests `<=0`; skins/hud ignore it) and noted per-file asset shadowing in `file_open`; (4) F4 exact truncation threshold 238→236 chars, directory-`fopen` claim restricted to read modes, severity Medium→Low with rationale; (5) F7 corrected pending-exception claim (`DeleteLocalRef` is permitted with a pending exception); (6) F8 added Android `file_exists` false negative for existing-but-unreadable files; (7) F12 added missing Trigger/Effect fields; (8) S6 qualified to log-once only, not permanently cache a negative asset-manager result.
- False positives removed/downgraded: none removed; F4 severity downgraded Medium→Low (not a false positive — truncation confirmed, traversal exploitability unverified).
- Missed findings added: F13 (Android write fallback relocates writes, incl. client keys, to shared legacy `/sdcard/KyroSpades/`), F14 (`file_dir_list` swallows `readdir` errors, returns partial count as success).
- Coverage fixes: includes block S5→F11; handle/enum block F5/F6→F5; added F14 to `file_dir_list` row and F13 to `file_open` row. Table otherwise tiles 1-325 contiguously with correct ranges.
- Remaining unverified: Android/JNI and `/sdcard` writability at runtime, caller bodies beyond grep (open-result checks, callback name copying, path provenance, demo.c return use, model.c parse-vs-validator call order behind F1), `window_open_url` internals, and the shipped build-flag matrix.
