# Audit: src/updater.c
- Lines/bytes: 1975 lines, 69642 bytes.
- Role: Background GitHub-release checker and self-updater. A worker thread polls the rolling `release` tag, identifies the published build via the closest matching workflow run/commit, downloads the platform asset, verifies its API-published SHA-256, unpacks it, and installs/relaunches per platform (Windows copy+spawn, Linux copy+`execv`, macOS deferred shell helper, Android APK hand-off).
- Overall risk verdict: **High.** The code is unusually defensive about checksums, path truncation in joins, rollback copies, and not re-offering the running build, but install success is declared/discarded-rollback before the new client is proven runnable on Linux/Windows/macOS, rollback is incomplete for newly-added/silently-skipped files, and several lifecycle races can silently disable or resurrect the game. No memory-safety critical was confirmed in-file; the danger is bricking/mixing an installation and silent update failure.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-49 | License, includes | Project/platform headers, pthread, Win32 vs POSIX | OK; S5 |
| 50-89 | Repo/timing/staging defines, `updater_release` | GitHub repo, check intervals, asset/url/digest buffers | F11 |
| 90-134 | Shared state, `updater_set_state`, `updater_mark_installed` | Mutex-guarded status/release/installed digest | F5, F6, F9 |
| 135-180 | ASCII ci helpers | contains/equals/ends-with, empty-digest guard | OK (no OOB: scan stops at NUL) |
| 181-205 | `updater_days_from_civil`, `updater_parse_timestamp` | Hinnant date algorithm, `sscanf` ISO-ish parse | F14 |
| 206-222 | `updater_asset_matches_platform` | Extension + platform substring match | S1 |
| 223-255 | Local identity, platform key, `updater_can_install` | Exposes static identity; iOS cannot install | S6 |
| 256-283 | `updater_release_is_newer` | Same-commit guard, then commit/build-time compare | S4 |
| 284-333 | User-agent, abort callback, HTTP options, timestamp format | GitHub UA; abort only when thread stopping | F4, S7 |
| 334-381 | `updater_fetch_commit_time` | GET commit, parse committer date | F11, S7 |
| 382-500 | `updater_fetch_remote_commit` | Finds closest completed release-workflow run in window | S4 |
| 501-603 | `updater_fetch_release` | Picks first platform asset, digest/size/timestamps | F11, S1 |
| 604-661 | Commit cache + `updater_lookup_remote_commit` | Caches commit by asset/digest/time key | OK |
| 662-747 | `updater_run_check` | Fetch, identify, newer/installed guards, publish status | F5, S4 |
| 748-798 | Path join/suffix, `updater_copy_file` | Checked joins; 64KiB streaming copy | F12 |
| 799-862 | `updater_replace_file`, mkdir tree | POSIX temp+rename; recursive mkdir | F12 |
| 863-996 | `updater_copy_tree` (Win32/POSIX) | Recursive copy with `.prev` backups, symlink recreation | F2, F10, S5 |
| 997-1085 | Walk staged, backup discard/restore | Visits staged files, deletes/restores `.prev` | F2 |
| 1086-1156 | `updater_prune_unused` | Deletes installed `resources`/`lib` files absent from staged | F3, S8 |
| 1157-1238 | Executable path, absolute path, install dir | Win32/macOS/`/proc/self/exe`; `(deleted)` handling | F8, F11, S5 |
| 1239-1268 | `updater_staged_root` | Finds `KyroSpades` or `KyroSpades.app` | F7 |
| 1269-1341 | `updater_remove_tree` | Recursive delete, reports failure | S3, S5 |
| 1342-1408 | `updater_install_windows` | Rename running exe, copy, spawn new, discard/prune | F3, F8, F13 |
| 1409-1501 | `updater_install_linux` | Validate staged `client`, copy, discard/prune, `execv` | F1, F8, F13 |
| 1502-1605 | macOS bundle + deferred helper | Fork `/bin/sh` helper: wait PID, ditto, swap, codesign, open | F7, F13 |
| 1606-1624 | Android install | Hands APK to `window_install_apk` | F6 |
| 1625-1820 | Progress + `updater_run_update` | HTTPS/digest gates, download, verify, extract, dispatch install | F4, F5, F16, S2, S6 |
| 1821-1896 | Sleep + worker thread | Spread first check, 15-min poll, check/update flags | F5, F9, F15 |
| 1897-1975 | Init/deinit/request/status/exit API | Thread lifecycle and flag setters/getters | F9 |

## Confirmed bugs

### [F1] Linux discards rollback and staging before proving `execv` works — Severity: High; Category: install atomicity/data loss; Location: 1472-1499, 1770
Evidence: `updater_backups_discard(...); updater_prune_unused(...); updater_remove_tree(staging_parent); ... execv(executable, argv); snprintf(err,...,"could not start the updated client");`
Why wrong: Archive already removed at 1770; `.prev` rollback copies and staged tree are deleted before the only proof the new binary runs. `execv` can still fail (wrong arch `ENOEXEC`, missing ELF interpreter, `ETXTBSY`, permission/FS change, file removed).
Trigger: Release asset is for another Linux arch (see S1) or otherwise non-execable despite `X_OK`.
Effect: Old installation is gone/mixed, update reports failure with `has_update` cleared, re-download is required and may not even be re-offered promptly (F5). Potentially unbootable game.
Suggested fix: Validate ELF class/machine/interpreter before discarding; better, fork a child that execs the new client and have the parent wait briefly for a readiness handshake/exit, restoring `.prev` on failure; keep archive until success.

### [F2] Rollback does not remove newly-added files, and restore failures are ignored — Severity: Medium; Category: incomplete rollback; Location: 906-919, 951-990, 1055-1085, 1376-1382, 1452-1456
Evidence: Backup is made only `if(had_previous...)` / `if(lstat(to,...)==0 && S_ISREG(...))`; restore only acts `if(GetFileAttributesA(previous)!=INVALID...)` / after `lstat(previous)==0`, and ignores `remove`/`rename`/`MoveFileExA` results.
Why wrong: A file/directory/symlink that did not exist before a partially-failed copy remains afterward; a replaced symlink/non-regular file has no restorable copy; restore itself can fail silently after `remove(destination)`.
Trigger: Copy fails midway (disk full, locked file) after adding new DLL/resource/helper files.
Effect: Mixed-version installation despite comments promising no broken install; new files may be loaded by the old client.
Suggested fix: Record a manifest (added vs replaced vs type) before copying; rollback deletes added paths, restores replaced ones, and propagates/reports restore errors; fsync manifest/backups.

### [F3] Windows starts the new client before pruning/discarding and never health-checks it — Severity: High; Category: race/install atomicity; Location: 1393-1406, 1804-1814
Evidence: `CreateProcessA(...)` succeeds, handles closed, then `updater_backups_discard(); updater_prune_unused("resources"); updater_prune_unused("lib");` and only later state/exit are set.
Why wrong: New process can load resources/DLLs while the old process deletes `.prev` and prunes files; if the new client crashes immediately (missing DLL, wrong arch), old process still marks installed and exits, backups already discarded.
Trigger: Slow first load, antivirus delay, missing/corrupt new DLL.
Effect: Two instances contend for config/cache/ports; possible missing-resource crash with no rollback.
Suggested fix: Prune/discard before spawn where possible, or spawn with a readiness pipe/event and wait with timeout; on early exit restore backups and keep old client alive. At minimum do not discard `.prev` until new client signals healthy start.

### [F4] Quitting during extract/copy/install still relaunches the game; shutdown blocks on install — Severity: Medium; Category: lifecycle/UX; Location: 292-304, 1756-1818, 1924-1933
Evidence: Abort callback checks only `updater_thread_running`; no running/exit check before `CreateProcessA` (1393), mac helper fork (1572), or `execv` (1496). `updater_deinit` joins the worker.
Why wrong: HTTP can abort on quit, but zip extraction, tree copy, prune and spawn/exec cannot. Deinit waits for all of it, then the update completes and starts a new client even though the user quit.
Trigger: User closes game during a long install on a slow disk.
Effect: Apparent hang on exit followed by the game resurrecting itself.
Suggested fix: Check a stopping flag between phases and immediately before spawn/exec/helper; if stopping after files are replaced, leave a pending-restart marker instead of launching.

### [F5] A failed update cannot be retried for ~10 minutes — Severity: Medium; Category: state machine/UX; Location: 114-121, 1696-1715, 1781-1785, 1877-1883, 1942-1947
Evidence: Failure sets `UPDATER_FAILED`, so `has_update=0`; `updater_request_update` requires `has_update`; worker sets `next_check = time(NULL)+UPDATER_AFTER_UPDATE_DELAY_SECONDS` after *any* `updater_run_update()`, success or failure.
Why wrong: The after-install delay is applied to transient download/install failures too, and the still-offerable release is gated off by status.
Trigger: One network hiccup during download.
Effect: Update button disappears/dead for 10 minutes; same after Android cancel (F6). A periodic check starting between seeing AVAILABLE and clicking also clears `has_update` (`UPDATER_CHECKING`) and silently drops the click.
Suggested fix: On failure restore `UPDATER_AVAILABLE` if still offerable (or allow request when `updater_release_offerable`), and only apply the 10-minute delay after a successful install; preserve `has_update` through CHECKING when a prior offer stands.

### [F6] Android marks the release installed when the installer is merely opened — Severity: Medium; Category: state machine; Location: 1618-1622, 1723-1733, 710-714
Evidence: `updater_mark_installed(release.sha256); updater_set_state(UPDATER_INSTALLED, "the update was sent to the system installer");`
Why wrong: User can cancel/deny the system installer; in-memory installed-digest suppression then hides that exact release for the rest of the session, compounded by F5.
Trigger: Tap update, cancel installer, return to game.
Effect: No way to retry that release until process restart.
Suggested fix: Do not mark installed on hand-off; rely on new version identity after real install, or re-check on resume and only suppress after version/commit changes.

### [F7] macOS declares success before the helper does anything, helper failures are silent, and `--updated` is not passed — Severity: Medium; Category: install atomicity/UX; Location: 1539-1551, 1572-1603, 1775-1817
Evidence: Script ends with unconditional `/usr/bin/open "$1"` even if `ditto` failed; codesign is `|| true`; old bundle is `rm -rf "$1.old"` before `open` is proven; parent `return 0` right after fork, then marks installed and requests exit. `open` has no `--args --updated` (contrast Windows 1387, Linux 1494).
Why wrong: Read-only `/Applications`, ditto/mv/codesign/open failure all look like success and reopen the old bundle; if swap succeeded but open/Gatekeeper fails, old bundle already deleted. Without `--updated`, the new client does not delay its first check, defeating the stated anti-reoffer mechanism if commit identification fails.
Trigger: Bundle owned by admin, disk full during ditto, ad-hoc signature rejected.
Effect: Silent no-op update loop or unlaunchable app, reported as installed.
Suggested fix: Helper writes a result file/log, keeps `.old` until new bundle launches successfully, `open --args --updated`, and parent/UI surfaces helper failure on next start; validate staged bundle contains an executable before forking. Also note staged-root picks plain `KyroSpades` before `.app` (1242-1265) with no macOS executable check, so a wrong-layout archive can be swapped in as the bundle.

### [F8] Windows/Linux install assumes the running executable has the packaged name — Severity: Medium; Category: portability/identity; Location: 1355-1374, 1419-1450, 1492-1496
Evidence: Windows renames `install_dir/client.exe` regardless of the actual module path; Linux copies staged `client` to `install_dir/client` but `execv`s the actual `executable` path.
Why wrong: If the user renamed the binary (e.g. `KyroSpades.exe`/`kyrospades`), Windows either fails to rename a nonexistent `client.exe` or renames an unrelated file; Linux updates `client` then re-execs the old renamed binary with `--updated`.
Trigger: Renamed executable, common for portable installs/shortcuts.
Effect: Update impossible, or old version relaunches and later re-offers the same update.
Suggested fix: Derive the destination name from the actual executable basename and require/rename the staged client to that name; fail early with a clear message if unsupported.

### [F9] Init/deinit lifecycle is not restart-safe and double-init races — Severity: Medium; Category: threading; Location: 1898-1934, 1840-1875, 1957-1975
Evidence: `updater_local` is rewritten before the started check; started is checked, lock dropped, `pthread_create`, then started set; deinit sets `started=0` before `pthread_join`; `updater_exit_wanted` and `updater_delay_first_check` are never reset.
Why wrong: Concurrent init can create two workers and overwrite the thread handle (one unjoinable); init during deinit's join can create a worker that deinit joins instead of the old one; re-init after an exit-requested shutdown spawns a worker that immediately breaks on stale `exit_wanted` while `started=1`, silently disabling updates. Rewriting `updater_local` races worker reads.
Trigger: Embedder/tests restart subsystems in-process, or init called from two threads despite header promise “calling it twice is harmless”.
Effect: Leaked/duplicate workers, data race (UB), or updater permanently dead for the session.
Suggested fix: Single state machine under lock (`stopped/starting/running/stopping`), set started before create or create under lock, join before clearing, reset per-run flags on init, write identity only once.

### [F10] Copy-tree silently skips some files and can destroy the only old copy on Windows — Severity: Medium; Category: ignored errors; Location: 894-919, 941-990
Evidence: POSIX `if(lstat(from,&info)!=0) continue;` and readlink failure `continue;` without `result=-1`; non-regular/dir/link entries fall through silently; symlink backup path-too-long/rename failures ignored. Windows: `if(had_previous && !MoveFileExA(to,previous,...)) had_previous=0;` then `updater_copy_file(from,to)` truncates destination anyway.
Why wrong: Missing/unreadable staged files produce a “successful” incomplete install; on Windows a failed backup move converts a safe replace into an in-place truncate with no rollback if the copy then fails.
Trigger: Permission error, file vanishing, FIFO/device in archive, locked destination that cannot be renamed but can be truncated.
Effect: Mixed/broken install reported as success, or old file destroyed.
Suggested fix: Propagate every lstat/readlink/backup error as copy failure; on Windows abort that file if backup move fails; explicitly reject unsupported entry types.

### [F11] Several network/path strings are silently truncated instead of rejected — Severity: Low; Category: untrusted input/buffers; Location: 347, 476, 559-568, 1208-1210, 1236, 1244-1264, 1387
Evidence: `snprintf(release->asset_name,...)`, `snprintf(release->download_url,...)`, digest copy into `sha256[65]`, absolute-path/install-dir/staged-root copies, commit URL — none check the return value, unlike `updater_join_path`.
Why wrong: Asset name >255 or URL >1023 is cut and then used for staging/download; a digest longer than 64 hex chars is accepted if its first 64 match; a truncated absolute staged path is handed to the mac helper as if valid.
Trigger: Long GitHub asset names/URLs (signed/redirecting URLs), malformed digest field.
Effect: Wrong filename, failed/wrong download, wrong directory operated on; fail-safe mostly via checksum, hence Low.
Suggested fix: Check every `snprintf` length and fail the check/install with a clear error; validate digest is exactly 64 hex chars.

### [F12] `updater_replace_file` preserves the source mode, not the replaced file's, via a predictable symlink-followed temp — Severity: Low; Category: permissions/security; Location: 769-822
Evidence: Comment: “Keep the permissions of the file that is being replaced.” Code: `stat(source,&info); chmod(destination, info.st_mode & 07777);` Temp is `destination + ".new"` created by `fopen(...,"wb")`.
Why wrong: A private `0600` installed file becomes whatever mode the archive shipped (possibly `0644/0777`, including setuid bits via `07777`); conversely a staged `0600` client loses exec (special-cased only for the main Linux exe). A pre-planted symlink at `<dest>.new` is followed and truncated, then renamed over the destination. No `fsync` before rename, so power loss can leave a torn/zero file with backups later discarded.
Trigger: Archive modes differ from install; local attacker with install-dir write plants `.new` symlink; crash during install.
Effect: Permission widening/narrowing, symlink-target overwrite, corrupt-after-crash installs.
Suggested fix: Stat destination for mode (OR in exec only where needed), strip setuid/setgid, create temp with `open(O_CREAT|O_EXCL|O_NOFOLLOW)`, `fchmod` before rename, `fsync` file and directory.

### [F13] Relaunch drops original command-line arguments; Windows leaves `client.exe.old` forever — Severity: Low; Category: UX/cleanup; Location: 1360-1406, 1492-1496, 1551
Evidence: New argv is only `--updated` (Win/Linux) or nothing (macOS); `.old` is created at 1371 and never deleted in this file (discard only removes `.prev`).
Why wrong: Server-connect/config/window flags from the original launch are lost after update. The renamed old executable permanently consumes disk and confuses antivirus/manual cleanup; next update silently replaces it.
Trigger: Any update launched with arguments; every Windows update.
Effect: User lands in menu instead of their server/session; stale executable remains.
Suggested fix: Thread original argv through to the relauncher (append `--updated`); delete `.old` on next startup once not running, or document it as the rollback copy and clean it after healthy start (F3).

### [F14] Timestamp parser accepts invalid/offset dates and overflows 32-bit `long` — Severity: Low; Category: input validation/portability; Location: 185-205, 88, 269-275
Evidence: `sscanf("%d-%d-%dT%d:%d:%d")`, day only checked `1..31`, no year range, no trailing/`Z`/offset check; result computed in `long` (32-bit on Windows).
Why wrong: Feb 31 rolls into March, `+05:00` offsets are treated as UTC, trailing garbage is accepted, huge years overflow signed `long` on Windows (UB) and post-2038 times wrap.
Trigger: Malformed/compromised API timestamp; calendar time after 2038 on Windows.
Effect: Wrong newer/older decision, update offered/suppressed incorrectly.
Suggested fix: Strict fixed-format parse with real month lengths, require `Z`, bound year (e.g. 1970-2100), use `int64_t` for all release/commit/build times.

### [F15] Manual checks are unthrottled against a 60/hour shared API budget — Severity: Low; Category: rate limiting; Location: 1886-1889, 1936-1940, 689-695
Evidence: `updater_request_check` just sets a flag; worker immediately rechecks whenever requested. A check is 1 request cached, but 2-3 when commit lookup keeps failing.
Why wrong: The file's own comments stress the 60/hour/IP limit and NAT sharing, yet UI/manual spam (or a retry loop in HUD) can burn it, after which all clients behind the address fail checks.
Trigger: Repeatedly clicking check while lookup fails.
Effect: Self-inflicted rate-limit lockout.
Suggested fix: Minimum interval between manual checks (e.g. 60s) and exponential backoff on 403/429.

### [F16] Download has no size cap and no host pinning; size is only checked after the fact — Severity: Medium; Category: untrusted input/resource exhaustion; Location: 1651-1715
Evidence: Only `strncmp(url,"https://",8)` is required; `release.size` is compared after download only `if(release.size>0 && response.content_length>0 && ...)`; no cap is passed to `httpclient_download`.
Why wrong: Any HTTPS host in the API response is fetched (SSRF-ish GET to intranet HTTPS services, redirect behaviour unknown S7), and a huge/chunked body can fill the disk before the SHA check rejects it. Digest+URL both come from the same API response, so SHA-256 here is corruption integrity, not publisher authenticity beyond GitHub/TLS account trust.
Trigger: Compromised release/API response or malicious redirect to an endless stream.
Effect: Disk exhaustion in `cache/update`, requests to unintended hosts.
Suggested fix: Pin hosts to `github.com`/`*.githubusercontent.com`, pass `release.size` (with a hard ceiling) as a download cap aborting when exceeded, verify on-disk size, and consider a pinned release-signing key.

## Suspected issues / needs runtime test

### [S1] First matching asset wins; architecture is never matched — Severity: Medium (suspected); Category: asset selection; Location: 207-222, 547-581
Evidence: Match is extension + `windows`/`linux`/`macos` substring; loop `break`s on first match.
Why suspected: If a release ships e.g. `windows-x64.zip` and `windows-arm64.zip` (or debug/symbols zip containing “windows”), API order decides. Combined with F1/F3 this can brick the install.
Test: Publish a test release with two windows/linux assets in both orders; check which is downloaded on each arch. Fix by matching an arch token from the build.

### [S2] Zip symlink/hardlink entries may write outside staging or install links to absolute targets — Severity: High (suspected); Category: archive extraction; Location: 1756-1766, 945-967
Evidence: This file trusts `zip_extract` (header promises `..`/absolute rejection) and later faithfully recreates staged symlinks in the install dir, including absolute targets.
Why suspected: If `zip.c` creates symlink entries and a later entry traverses one, extraction escapes `cache/update/extracted`; an installed `client -> /elsewhere` or `lib/x.so -> ...` link persists.
Test: Craft a checksum-matching test archive (locally stubbed release) with `KyroSpades/link -> /tmp/evil` plus `KyroSpades/link/pwn`, and with absolute symlink payloads; observe writes. Fix in extractor (reject links) and/or reject absolute/escaping links in copy-tree.

### [S3] `updater_remove_tree` treats a file or symlink-to-dir staging path unsafely — Severity: Medium (suspected); Category: deletion safety; Location: 1277-1341, 1741-1755
Evidence: `if(!file_dir_exists(path)) return 0;` then `opendir(path)` and recursive delete; only the declaration of `file_dir_exists` was consulted.
Why suspected: If it is `stat`+`S_ISDIR`, a regular file at `extracted` is reported “gone” and extraction then fails/confuses; a symlink to a directory is followed and its target's contents deleted before `rmdir` fails. Same for a symlinked `cache` component.
Test: Plant file and symlink-to-scratch-dir at `cache/update/extracted`, run update, see what survives. Fix with `lstat`, refuse symlinks, unlink plain files explicitly.

### [S4] Workflow-run identification can pick the wrong run or miss the right one — Severity: Medium (suspected); Category: update identity; Location: 395-500, 532-588
Evidence: `branch=main&per_page=100`, created window −6h..+2h, closest `updated_at` within 2h, name substring match, no conclusion/event/asset linkage; pagination ignored; `release_time` is the asset's `updated_at`.
Why suspected: A retry/failed release run nearer the publish time, >100 runs in the window, a >6h queued build, a renamed workflow/branch, or a re-uploaded asset hours later all yield wrong/unknown commit — offering the running/older build or failing with “could not be identified” for identified clients (717-728). Short-vs-full local commit hash has the same effect when commit-time fetch fails and run-finish time is used as build time (493-497).
Test: Mock API responses for each scenario; assert offer/suppress. Fix by embedding commit+digest manifest in the release/asset itself.

### [S5] Deep trees, Windows reparse points, and ANSI paths — Severity: Medium (suspected); Category: stack/portability; Location: 875-996, 1003-1156, 1161, 1277-1341
Evidence: Unbounded recursion with ~1-4KiB of path buffers per frame; path cap 1024 still allows ~500 levels of `a/a/...`; Windows directory test is only `FILE_ATTRIBUTE_DIRECTORY` (junctions qualify) and all APIs are `*A`.
Why suspected: Crafted archive depth can overflow the worker thread stack (especially Windows ~1MiB); a junction cycle in install/staged trees can recurse forever or copy/delete outside the install; install paths with characters outside the ANSI code page are mangled by `GetModuleFileNameA`/`FindFirstFileA`/`CreateProcessA`.
Test: Deep-nested test archive; junction loop under `resources`; install under a Unicode-named folder on Windows. Fix depth limit, reparse-point rejection, wide-char APIs.

### [S6] iOS/desktop dispatch guard and `--updated` delay race — Severity: Low (suspected); Category: platform/lifecycle; Location: 250-255, 1720-1779, 1840-1857, 1957-1962
Evidence: `updater_can_install()` excludes iOS, but `updater_run_update` never checks it; non-Android dispatch is Win32/macOS/Linux by preprocessor, so an iOS build without `OS_APPLE` would call the Linux installer. Worker reads `updater_delay_first_check` once at start.
Why suspected: Depends on build defines and on main calling `updater_delay_check_after_update()` before `updater_init()` (grep shows both in main.c but ordering/context was not read). If delay is set after worker start, first check uses the 0-180s spread instead of 600s.
Test: Inspect iOS build defines; log timestamps for `--updated` launch. Fix by gating `run_update` on `can_install` and passing delay into init.

### [S7] HTTP/JSON contract assumptions not verifiable in this file — Severity: Low (suspected); Category: ignored errors; Location: 353-374, 424-480, 514-590, 1695-1715
Evidence: `json_parse_string((const char*)response.body)` without NULL/body-size/status check; parson getters called on possibly-NULL objects; `release.size=(long long)json_object_get_number(...)` unchecked for negative/huge/NaN.
Why suspected: Safety depends on `httpclient_get` failing on non-2xx, NUL-terminating body even when empty, redirect scheme policy, and parson's NULL tolerance — none verified here. A huge `size` double-to-`long long` conversion is UB if out of range.
Test: Stub server returning 403/empty/array JSON, redirect https→http, `size:1e30`. Fix by checking status/body and clamping size in this file regardless.

### [S8] Prune deletes user files in `resources`/`lib`; copy overwrites colliding user files — Severity: Medium (suspected); Category: data loss/UX; Location: 1087-1156, 1403-1405, 1472-1474
Evidence: Any installed file under `resources`/`lib` absent from staged is deleted; staged files overwrite same-named install-root files (e.g. a shipped `config.ini`) with backups discarded on success.
Why suspected: By-design for renamed assets, but player mods/skins placed in `resources` vanish on update with no warning/quarantine.
Test: Place a custom file in `resources`, update, confirm deletion. Fix by pruning only files listed in a previous-version manifest, or moving pruned files to a dated backup folder.

## Gameplay / physics / feel risks
N/A for physics/gameplay simulation — this file has no movement, collision, or rendering. Player-facing feel risks are the update UX ones above: retry lockout and dropped click (F5), quit-then-relaunch (F4), lost launch arguments/session (F13), silent macOS/Android no-op updates (F6, F7), and two client instances briefly running after a Windows update (F3). Progress can also exceed 1.0 if `transferred > total` (1628-1635) and stale `release`/`progress` values persist across states because `updater_set_state` never clears them (114-121) — clamp progress and reset fields per transition.

## Suggestions (not bugs)
- Embed a signed manifest (commit, per-platform asset name+SHA-256+size) in the release and verify with a pinned public key; removes workflow-run guessing (S4) and gives real publisher authenticity (F16). Effort: medium, release-pipeline change.
- Replace 250ms polling + `time(NULL)` scheduling with a condition variable and monotonic clock; immune to wall-clock jumps and cheaper. Effort: low.
- Use `O_TMPFILE`/unique temp names and `renameat2`-style no-replace where available; add `fsync` of files/dirs before declaring install success (F12). Effort: low-medium.
- Keep the downloaded archive until the new client first launches healthy, enabling offline retry/rollback without re-download (F1, F3). Effort: low.
- Surface structured error codes (rate-limited, read-only install dir, wrong arch) with a “open release page” fallback instead of raw `err` strings; detect read-only install dirs before downloading 80MB. Effort: low.
- Add unit tests around the already-exported pure functions (`updater_parse_timestamp`, `updater_asset_matches_platform`, `updater_release_is_newer`) including Feb-31, offsets, short hashes, and multi-arch asset names. Effort: low.

## Cross-file checks
- `src/updater.h` (full, 152 lines): state enum, `updater_local_build`/`updater_remote_build`/`updater_status` layouts, “calling init twice is harmless” contract (F9), iOS/can-install and identity semantics.
- `src/httpclient.h` (full, 94 lines): options (`should_abort`, `want_sha256`, progress), response (`content_length` may be -1, `sha256[65]`, body ownership) — basis for F16/S7; implementation not read.
- `src/zip.h` (full, 40 lines): extractor promises rejection of absolute/`..` entries; symlink behaviour not stated (S2).
- `src/file.h` (full, 43 lines): only declarations for `file_exists`/`file_dir_exists`; bodies not read (S3).
- Grep hits only (no bodies read): `main.c` calls `updater_init`/`updater_deinit`, parses `--updated`, calls `updater_delay_check_after_update`, polls `updater_exit_requested`; `hud.c` reads status and gates on `updater_can_install`; `window.h:188` declares `window_install_apk` (return convention assumed from this file's use); `KYROSPADES_COMMIT_SHA/TIME`, `KYROSPADES_BUILD_TIME`, `GIT_COMMIT_HASH` have no definitions under `src/` grep, so they come from build/common headers not consulted.

## Coverage statement
Read every line of `src/updater.c`: lines 1-1600 and 1601-1975 (1975 total) from numbered output, plus the cross-file declarations/grep hits listed above. Not verified: bodies of `httpclient.c`, `zip.c`, `file.c`, `window.c` (APK hand-off), parson NULL handling, HUD/main call ordering and argument handling, build defines (`OS_APPLE`/`OS_IOS`/`KYROSPADES_*`), actual release asset naming/architectures, and any platform runtime behaviour (Windows/macOS/Android paths were audited by reading only). Findings depending on those are labelled suspected.
