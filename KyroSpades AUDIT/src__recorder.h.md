# Audit: src/recorder.h
- Lines/bytes: 33 lines, 881 bytes. Role: public C API (18 declarations, no types/constants) for FFmpeg-backed recording, rolling replay buffer, replay save + flash feedback, per-frame capture, and fps/bitrate settings. Implemented in `recorder.c` (incl. `NO_FFMPEG` stubs); included only by `main.c`, `hud.c`, `recorder.c` (grep).
- Overall risk verdict: **Low as code (declarations only), Medium as a contract** — ranges, errors, lifecycle/thread/GL preconditions, blocking semantics, and disabled-build behaviour are unspecified; segment comments describe a superseded design. Nothing Critical/High provable from this file. Findings: 5 confirmed (F1-F5), 5 suspected (S1, S2, S4-S6; S3 removed in verification pass 1).

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-3 | blank + include guard | `RECORDER_H` guard | OK; S1 |
| 4-6 | `recorder_init/shutdown` | Lifecycle, both `void` | F4, S5 |
| 7-10 | Recording (F7): `toggle_recording`, `is_recording_active` | Single-file toggle + predicate | F4; F7 is default binding (`config.c:1044`), rebindable (F3) |
| 11-16 | Buffer (UI): `buffer_start/stop`, `toggle_buffer`, `is_buffer_active` | RAM-ring buffer (comment says "rolling segments") + predicate | F2, F3, F4 |
| 17-23 | Save (F8): `save_replay`, replay/error flash trigger+query | Save + flash feedback | F3, F5, S6 |
| 24-26 | `recorder_capture_frame` | Capture pixels to "active pipes" (= pipelines) | S2 |
| 27-31 | `set/get_fps`, `set/get_bitrate` | `int` accessors, no ranges | F1, F2, S4 |
| 32-33 | blank + `#endif` | Guard close | OK |

## Confirmed bugs
### [F1] fps/bitrate setters: no documented range, stored unchecked — Severity: Medium; Category: input validation/contract; Location: 28-31
Evidence: `void recorder_set_fps(int fps); void recorder_set_bitrate(int kbps);`, no limits/constants. Impl is a bare store (`recorder.c:327,329`). Callers pass `settings.recording_fps/bitrate_kbps` (`hud.c:9645-46,9692,9700`); UI ranges exist elsewhere (fps toggle 30/60, bitrate slider 500-50000 `hud.c:9691,9698`; config table 30-60/500-50000 `config.c:2724-25,2735-36`) but config import is bare `atoi` (`config.c:754-55`) and `main.c:2809-10` only repairs `==0`, so negative/huge hand-edited values reach the setters (clamp-on-apply unverified). Why wrong: contract permits 0/negative/`INT_MAX`. Consumers verified: `time_base={1,target_fps}`, `gop_size=target_fps`, `bit_rate/rc_max_rate=kbps*1000`, `rc_buffer_size=kbps*1000*2` (`recorder.c:429-35,1299-1305`) — fps<=0 gives invalid rational/gop, kbps>~1.07M signed-overflows `rc_buffer_size`; capture pacing div is guarded (`target_fps<=0` short-circuit, 1887) but then never captures. Trigger: corrupt/hand-edited settings or future caller. Effect: encoder misconfiguration/silent start failure, UB on extreme bitrate. Fix: publish `RECORDER_FPS/BITRATE_MIN/MAX` here and clamp in setters to UI limits.

### [F2] `NO_FFMPEG` build silently diverges; no availability query — Severity: Medium; Category: silently-not-working feature; Location: 5-31
Evidence: header never mentions disabled mode. Stub (`recorder.c:22-39`): `buffer_start` silent no-op (26) vs toggles posting chat errors (24,27); setters discard values (36,38) yet getters return constants 60/10000 (37,39), unlike real build returning stored values (328,330). Why wrong: "unavailable" indistinguishable from "inactive/failed"; `main.c:2872` auto-starts buffer at startup (silently nothing in stub). Trigger: stub build + replay enabled. Effect: user believes replay protection is on; F8 saves nothing (`save_replay` returns 0, so `main.c:3096-99` flashes error then). Mitigations: stub `init` logs disabled (22) and HUD status shows Buffer Off — not wholly silent, but persisted setting + silent auto-start still mislead. Fix: add `recorder_is_available()`, store values in stub too, report from stub `buffer_start` like toggles.

### [F3] Stale comments: "rolling segments" / "concatenate buffer segments" — Severity: Low; Category: misleading docs; Location: 12, 18
Evidence: lines 12/18 as quoted; impl says save is "mux from RAM buffers" (`recorder.c:1499`, snapshot 1546), buffer is a RAM ring — no segment files. (Line 25 "active pipes" is NOT stale: shorthand for pipelines, cf. `recorder.c:1859` "pushes to both pipelines".) Why wrong: maintainers will hunt nonexistent segment files and misjudge save I/O cost. F7/F8 are correct defaults (`config.c:1044-45`) but rebindable via `WINDOW_KEY_RECORDING/REPLAY_SAVE` (`main.c:2175,3094`), so hard-coded key names go stale after rebind; "UI toggle" is accurate (`hud.c:9780`). Fix: "rolling RAM ring" / "mux RAM ring to file", soften key names to "(default F7/F8)".

### [F4] `void` mutators swallow all failures — Severity: Low; Category: ignored errors; Location: 5-6, 9, 13-15, 26
Evidence: all mutators except `save_replay` return `void`; `buffer_start` is `void` for both "already running" (log only, `recorder.c:1269-72`) and "invalid window dimensions" (chat error, 1276-79), `init` only logs dir failures (334-42). Worse, `hud.c:9779-81` sets `settings.replay_enabled = !recorder_is_buffer_active()` BEFORE `recorder_toggle_buffer()` and `config_save()`s unconditionally — a failed start persists replay_enabled=1. Why wrong: benign vs fatal vs disabled (F2) indistinguishable; UI/settings can desync from reality. Trigger: 0-size window/encoder failure on start. Effect: settings show replay on, nothing records. Fix: return status enum from init/start/toggles, or document "poll `is_*`; chat is the only error channel".

### [F5] `save_replay` blocks caller synchronously; return value undocumented — Severity: Low; Category: jank/contract; Location: 19
Evidence: header gives no blocking/return contract. Impl `recorder.c:1540-1856` muxes inline (no thread creation; `rec_save_thread` at 976-985 belongs to recording-stop finalize, not replay save): `avio_open` 1754, `avformat_write_header` 1769, returns 0 on failures (1543,1557,1568,1578,1690,1710,1728,1767,1783), 1 only at end (1855). Sole caller `main.c:3096-99` runs it in the frame loop and flashes success/error on return. Why wrong: F8 hitch scales with replay size/disk speed, undisclosed here; 0 conflates "no buffer" (1541-43) with write failure. Trigger: F8 with long replay/slow disk. Effect: frame stall; indistinguishable error causes. Fix: document "synchronous, 1=written, 0=no-buffer-or-write-failed", or move mux to a worker (shutdown already joins a save thread, 1951-55).

## Suspected issues / needs runtime test
### [S1] No `extern "C"`, generic guard — Severity: Low; Category: portability; Location: 2-3
Latent only (all includers are `.c`): C++ TU inclusion would break linkage; another `RECORDER_H` guard would silently skip this header. Test/fix: add `extern "C"` wrapper, project-prefixed guard.

### [S2] `capture_frame` preconditions unspecified — Severity: Medium (suspected); Category: GL/thread contract; Location: 25-26
Impl reads `settings.window_width/height`, calls `audio_notify_events()` even when idle, stops recording/buffer on resize (`recorder.c:1862-74`); one call site (`main.c:3108`). Header omits main-thread-only, finished-frame-in-framebuffer, once-per-frame/before-swap, resize-kills-capture. Test: call pre-draw/post-swap/twice, resize mid-record; check blank/duplicate frames, unexpected stop. Fix: document contract at line 25.

### [S4] When fps/bitrate changes apply is unspecified — Severity: Low (suspected); Category: inert setting; Location: 28-31
Setters only store `target_*`, but consumers split: bitrate is read only at encoder setup (`recorder.c:432-34,1302-04`), so mid-session bitrate changes (`hud.c:9700`) silently do nothing until restart; fps is ALSO read live for capture pacing (`0.9/target_fps`, 1887) while encoder `time_base/gop_size` stay at start values (429-35,1299-1305) — mid-session fps change thus mismatches capture rate vs stream timing (timestamp effect unverified). Test: buffer at 60fps, set 30 mid-buffer, save, inspect duration/playback speed; same bitrate. Fix: document per-setting timing, or restart encoders / snapshot fps at start for pacing too.

### [S5] Lifecycle/thread-safety/idempotency unspecified — Severity: Low (suspected); Category: state machine; Location: 5-6, all
No statement of init-before-use, double init/shutdown, use-after-shutdown, or calling thread vs encode workers. Impl hints at care (shutdown checks flags, joins save thread, 1946-57; predicates return plain `rec_running/buf_running`, 331-32) but race-freedom unverified. Test: double init/shutdown, use before/after lifecycle, TSan with recording+buffer active.

### [S6] Flash queries secretly mutating, time-0-fragile — Severity: Low (suspected); Category: hidden side effect; Location: 20-23
`is_flashing/is_error_flashing` look pure; impl lazily expires/resets on poll with `0` as idle sentinel (`recorder.c:305-25`), so triggering at `window_time()==0` reads as never-triggered. Test: trigger before first frame time advances. Fix: document polling/expiry or add active flag. Relatedly, predicates are only promised truthy/falsy by usage — header should say so (`==1` unguaranteed).

## Gameplay / physics / feel risks
No physics. Feel: undocumented blocking joins on stop/shutdown (`buffer_stop` joins encode thread, `recorder.c:1433-38`; recording-stop joins previous save thread, 976-78) can hitch F7/UI toggles and exit (F4/S5); capture cost/readback stall + resize-stops-recording undocumented (S2); synchronous F8 mux hitch (F5); inert/mismatched settings (S4); replay silently absent in stub builds (F2).

## Suggestions (not bugs)
1. `bool`/`<stdbool.h>` for predicates+`save_replay`, or document 0/1 — kills `==1` ambiguity (S6); trivial.
2. Rename `is_flashing`→`is_replay_flashing` (symmetry with trigger/error pair).
3. Add `recorder_is_available()` + short contract block (thread, lifecycle, blocking, settings timing) — dissolves most of F2/F4/F5/S2/S4/S5.
4. Publish fps/bitrate limit constants, clamp in setters (F1) — one source of truth for UI/config.
5. `get_fps/get_bitrate` have no callers outside `recorder.c`; `buffer_stop` none externally — keep deliberately or remove to shrink surface.
6. `audio_detect_monitor` is non-static in `recorder.c:40,286` but undeclared here — declare it or make it `static`.
7. Drop leading blank line 1; optional `#pragma once`. Cosmetic.

## Cross-file checks
One batched grep over `src/**.{c,h,cpp,hpp}` for all 18 symbols + `recorder.h`, with `recorder.c` definition context. Consulted: `recorder.c:22-40` stubs (F2), `301-343` flash/setters/predicates/init (F1/S4/S6), `988-93`, `1267-79` (F4), `1426-38` join, `1492-99` (F3), `1540-52`, `1862-74` (S2), `1946-57` (S3/S5); `main.c:2176,2328,2868,2872,3096-99,3108,3118,3129,3141`; `hud.c:9645-46,9692,9700,9721,9777-94`. Verification pass 1 additionally checked `recorder.c:955-90` (save-thread owner), save/capture key lines 1540-1945, fps/bitrate consumers, `config.c:754-55,1044-45,2714-42`, `main.c:2805-18`. No other file read in full.

## Coverage statement
Read all 33 lines (1-33). Verified in pass 1: fps/bitrate consumers + overflow sites (F1), F7/F8 defaults, save is synchronous (F5). Not verified: config clamp-on-apply for `settings.recording_*`, `hud_recording_init` timing vs buffer auto-start at `main.c:2872` (defaults 60/10000 if HUD init runs later), flag thread-safety (S5), mid-session fps timestamp effect (S4), `window_time()` origin (S6) — need stated runtime tests or `recorder.c`/`hud.c`/`config.c` audit.

## Verification pass 1
- Source lines re-read: 33; findings checked: 10 (F1-F4, S1-S6); corrections: (1) header verdict/counts (5 confirmed F1-F5, 5 suspected); (2) coverage rows 7-10/11-16/17-23/24-26 finding IDs + F7-default note; (3) F1 evidence — consumers/overflow sites verified (`recorder.c:429-35,1299-1305,1887`), bare-`atoi` import + `==0`-only repair, UI ranges located; (4) F2 mitigations noted (stub init log, HUD Buffer Off, F8 error flash); (5) F3 narrowed/extended — added line 12 "rolling segments", removed "active pipes" stale claim (=pipelines, `recorder.c:1859`), F7/F8 verified as rebindable defaults (`config.c:1044-45`); (6) F4 precision — invalid-dims posts chat vs already-running log-only, `hud.c:9779-81` sets/persists replay_enabled before toggle; (7) S3 removed (see false positives); (8) S4 premise corrected — bitrate next-start-only but fps pacing is live (`recorder.c:1887`) vs fixed encoder timing; (9) gameplay/suggestions/cross-file/coverage statements updated for F5/S3-removal.
- False positives removed/downgraded: S3 removed — `rec_save_thread` (`recorder.c:976-985`, joined 1951-55) belongs to recording-stop finalize, not `save_replay`, which is synchronous (1540-1856, returns 1 only at 1855); immediate flash in `main.c:3096-99` is therefore correct. F3 "pipes" sub-claim removed (finding retained for segments).
- Missed findings added: F5 (synchronous blocking `save_replay` + undocumented 0/1 return, Low).
- Coverage fixes: table already tiled 1-33 contiguously; only per-row finding IDs/descriptions corrected as in (2).
- Remaining unverified: config clamp-on-apply for recording fps/bitrate; `hud_recording_init` call timing vs auto-start `main.c:2872`; S2 misuse effects, S4 timestamp effect, S5 flag races, S6 `window_time()==0` reachability.
