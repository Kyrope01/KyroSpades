# Audit: src/recorder.c
- Lines/bytes: 1959 lines, 79200 bytes. Role: two largely independent FFmpeg pipelines — F7 recording (raw RGBA queue → x264 worker → in-RAM packets/PCM → async AAC+MP4 save) and F8 replay buffer (x264 packet ring + PCM ring → synchronous AAC+MP4 save) — sharing one PulseAudio capture thread, one frame-capture gate, and a pooled RGBA buffer cache. A `NO_FFMPEG` stub build is included. Overall risk verdict: **moderate** — the code is unusually well hardened against allocation failure and timestamp non-monotonicity, but encoder parameters are unvalidated, capture timing can drift from audio, a minimized window bypasses the recording cap while PCM grows, and several failures are reported to the player as success or not at all. No confirmed memory-corruption path was found in normal operation; the worst confirmed issue is unbounded growth in an edge state.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-41 | Includes + `NO_FFMPEG` stubs | System headers; stub API returning disabled/0/fixed fps+bitrate | Mostly OK; S7, F13 (stub `audio_detect_monitor` does not clear buf) |
| 42-70 | FFmpeg/Pulse includes, profile shim, project headers | libav*/swscale/swresample, optional PulseAudio | OK; portability note S7 |
| 71-124 | `RawFrame`, frame buffer pool | Locked pool of ≤8 RGBA buffers, drops wrong-size buffers on acquire | OK; pool too small for two queues (Suggestions) |
| 125-165 | Recording state | Flags, encoder, raw queue, packet vector, growing PCM, 600 s cap constant | F4 |
| 166-203 | Replay-buffer state | Encoder, raw queue, 65536-packet ring, PCM ring, dims/pts | F12, S8 |
| 204-283 | Shared state, audio event/running helpers, forward decls | Mutex-guarded audio events; running-flag setters under PCM mutexes | Good event deferral; running-flag ownership checked (Verification pass 1) |
| 284-343 | `audio_detect_monitor`, flash timers, fps/bitrate accessors, `recorder_init` | `pactl` monitor detection, 0.5 s flashes, unvalidated setters, creates `videos/` dirs | F2, F10, F13 |
| 344-406 | Replay ring helpers `oldest_idx`/`vbuf_push`/`vbuf_drop_oldest`/`vbuf_has_keyframe`/`vbuf_trim` | Duration-accounted ring, trims to keyframe boundary | Sound in normal case; F11, F12, S8 |
| 407-467 | `ensure_rec_encoder` | Reuse-or-recreate libx264 encoder/YUV420P frame/sws context | F1, F2, S3 |
| 468-547 | `recorder_encode_audio`, audio-lead helper, resource-free helpers | Bounded AAC encode from 1024-frame PCM blocks; frees rec/buffer resources | Encode bounded well; S7 (free helpers incomplete latently) |
| 548-637 | `recorder_start_recording` | Timestamped filename, encoder, buffers, encode+audio threads | F1, F6, F9, S7 (no already-running guard) |
| 638-680 | `RecSaveJob`, job free, encoder finalize | Snapshot ownership for async save | OK |
| 681-852 | `rec_save_worker` | AAC encode + interleaved MP4 mux on worker thread | F6, F7; otherwise careful cleanup |
| 853-993 | `recorder_stop_recording`, toggle | Join encode thread, drain, snapshot clones/PCM, spawn save worker | F7, F9, F16; snapshot lock hold (F8 note) |
| 994-1074 | `rec_encode_worker_thread` | Flip+scale RGBA→YUV420P, strictly-increasing pts, packet vector append | F3, F11, S3 |
| 1075-1183 | `audio_capture_thread` | PulseAudio monitor read, latency estimate, writes PCM ring + rec PCM | F4, S2, S6; growth strategy in Suggestions |
| 1184-1252 | `encode_worker_thread` (replay) | Same encode loop into packet ring + trim | F3, F11, S3 |
| 1253-1424 | `replay_buffer_seconds`, `recorder_buffer_start` | Fresh encoder, codecpar snapshot, rings, audio+encode threads | F1, F2, F9; duration clamp only at 5 s floor |
| 1425-1497 | `recorder_buffer_stop`, toggle | Join threads, drain (then discard), free rings/encoder | OK; drain work is wasted (Suggestions) |
| 1498-1538 | `recorder_replay_audio_align` | Blocks of pre-video audio to drop + residual lead | Careful; stale-audio case in S6 |
| 1539-1856 | `recorder_save_replay` | Snapshot ring/PCM, align, AAC encode, mux MP4, all synchronous | F6, F7, F8, F12 |
| 1857-1944 | `recorder_capture_frame` | Resize/max-length stops, fps gate, GL readback, fan-out to both queues | F3, F4, S1, S9 |
| 1945-1959 | `recorder_shutdown`, `#endif` | Stop both, join save worker, clear pool | OK; S2 hang risk inherited |

## Confirmed bugs

### [F1] Odd window dimensions make both pipelines fail — Severity: Medium; Category: logic/edge case; Location: 427-442, 1297-1315, 548-556, 1276-1283
Evidence: only `if(w <= 0 || h <= 0)` is checked, then `rec_venc_ctx->width = width; ... pix_fmt = AV_PIX_FMT_YUV420P` with libx264.
Why wrong: H.264 YUV420P requires even width and height; no crop/pad/round-down is applied anywhere (capture, sws, and frame all use raw settings dims).
Trigger: resize window to e.g. 1365×767 (common when dragging) and press F7/F8.
Effect: `avcodec_open2` fails; recording reports the misleading "libx264 encoder not found" (573), replay buffer fails silently (F9). Feature appears broken until window is resized to even dims.
Suggested fix: at start, use `w &= ~1; h &= ~1;` for encoder/capture dims (and store those as `rec_buf_w/h`, `buf_w/h`, capturing the top-left even sub-rect), or pad in sws. Reject only if result < 2.

### [F2] fps/bitrate setters unvalidated; signed overflow in encoder setup — Severity: Medium; Category: overflow/input validation; Location: 327-330, 429-435, 1299-1305
Evidence: `void recorder_set_fps(int fps) { target_fps = fps; }`, `rec_venc_ctx->rc_buffer_size = target_bitrate_kbps * 1000 * 2;`
Why wrong: no clamp in the setters and none at use. `target_bitrate_kbps > 1073741` overflows signed int in `*1000*2` (UB); `>2147483` overflows even `*1000`. fps ≤ 0 gives `time_base={1,0}`/`gop_size<=0`; huge fps gives absurd GOP/time_base. UI sliders may clamp, but any config-file value reaching the setter (cross-file: hud.c passes `settings.recording_fps/bitrate` straight through) is trusted. Changing fps mid-recording also desyncs the capture gate (1887, new fps) from the encoder time_base fixed at start, aggravating F3.
Trigger: hand-edited config with extreme `recording_bitrate_kbps`/`recording_fps`, then start recording/buffer.
Effect: UB, encoder open failure, or nonsensical rate control; possibly crash under sanitizers/UB.
Suggested fix: clamp in setters, e.g. fps 1..240, bitrate 100..100000 kbps, and compute rates in `int64_t`. Ignore/restart on fps change while a pipeline runs.

### [F3] Capture gate admits >target fps; forced pts increments stretch video vs audio — Severity: Medium; Category: timing/sync; Location: 1887, 1024-1036, 1218-1227
Evidence: `if(now - last_capture_time < 0.9 / target_fps) return;` then `if(rec_vframe->pts <= rec_last_pts) rec_vframe->pts = rec_last_pts + 1;`
Why wrong: the 0.9 factor admits up to ~1.11×target fps sustained (e.g. uncapped/high-refresh rendering capturing every ~15 ms at target 60). Wall-clock pts then collide repeatedly and the strictly-increasing bump pushes the timeline ahead of real time without bound; audio is real-time, so A/V sync drifts (~6 s per minute at 66 vs 60 fps) and playback is slow-motion. The bump is correct as a guard; the gate makes it load-bearing.
Trigger: vsync off / render loop ≫60 fps (or fps raised mid-recording, F2) while recording with audio.
Effect: progressively lip-sync-off, longer-than-real video; replay ring also holds less real time than configured.
Suggested fix: gate at `1.0/target_fps` with small epsilon (e.g. `0.98/`), or drop frames whose rounded pts ≤ last instead of bumping, keeping pts = wall clock.

### [F4] Minimized window bypasses max-length/resize stops while PCM grows unbounded — Severity: Medium; Category: resource exhaustion/state machine; Location: 1865-1884, 1154-1172
Evidence: `if(cur_w <= 0 || cur_h <= 0) return;` at 1866 precedes the resize checks (1870-1879) and `REC_MAX_SECONDS` check (1880-1884); audio thread meanwhile appends PCM whenever `rec_running` (1155-1167), reallocating +5 s at a time with no cap.
Why wrong: the 600 s cap exists precisely because in-RAM packets+PCM are unbounded (comment 130-132), but the only enforcement is in `recorder_capture_frame` after the minimized early-return. Same bypass if capture simply stops being called (pause/menu path that skips it).
Trigger: start recording, minimize window (dims 0) or otherwise stop capture calls, leave it for hours.
Effect: PCM grows ~192 kB/s (~690 MB/hour) until realloc failure truncates audio (handled, so growth ends at allocation failure) or memory pressure/OOM kills the game; on restore, recording finally stops and tries to save a huge file. Replay PCM ring is bounded, so only F7 is affected.
Suggested fix: move max-length (and ideally a PCM byte cap in the audio thread, e.g. `rec_pcm_frames > REC_MAX_SECONDS*48000` → truncate/stop flag) before the dims check; enforce cap in audio thread independent of capture.

### [F6] Second-resolution filenames overwrite earlier clips — Severity: Medium; Category: data loss; Location: 563-568, 976-985, 1678-1693
Evidence: `"KyroSpades_%Y-%m-%d_%H-%M-%S"` / `"Replay_%Y-%m-%d_%H-%M-%S.mp4"`, opened with `avio_open(..., AVIO_FLAG_WRITE)` (truncate).
Why wrong: two recordings started in the same second, two replay saves in the same second (F8 mashing), or stop→start→stop quickly (second save targets same name; the join at 976-979 serializes recording saves and replay save is synchronous, so this is sequential overwrite, not concurrent interleaving) truncate/overwrite.
Trigger: save replay twice within 1 s; or short recording, restart same second.
Effect: earlier clip silently destroyed, while UI reports success.
Suggested fix: append a monotonic counter and/or check existence with `_1`, `_2` suffix; generate replay name before encoding from trigger time.

### [F7] Mux/write/trailer failures still reported as saved — Severity: Medium; Category: ignored errors; Location: 816-838, 832, 1817-1855, 1850
Evidence: write failures only `log_error(...)` and loop continues; `av_write_trailer(oc); avio_closep(&oc->pb);` returns ignored; then `log_info("...saved recording...")` / replay `return 1;`.
Why wrong: disk-full, quota, or I/O error mid-mux produces a truncated/unplayable MP4 (missing moov if trailer fails) but caller flashes success (cross-file: main.c:3096 branches on the return value).
Trigger: fill disk / remove `videos/` mid-save / exceed file-size limit.
Effect: player trusts a corrupt clip; error flash never fires. Also `av_packet_ref` returns ignored (808, 821, 1809, 1824) — a failed ref writes a data-less packet and continues.
Suggested fix: track first write error, check trailer/close returns, return 0 / set an error flag the main thread turns into `recorder_trigger_error_flash()`; delete partial file on failure.

### [F8] Replay save (AAC encode + mux) runs synchronously on the calling thread — Severity: Medium; Category: performance/feel; Location: 1540-1856 (esp. 1629-1671, 1793-1836)
Evidence: `recorder_save_replay` snapshots, encodes up to `replay_duration` seconds of AAC and muxes inline; no worker thread, unlike recording save (638-643 comment explicitly fixes this for F7 only).
Why wrong: at the UI max 120 s (cross-file hud slider 10-120) this is 120 s of AAC + up to ~150 MB muxing on the game thread; snapshot also holds `vbuf_mutex` while cloning and `pcm_mutex` during PCM memcpy (1547-1601), stalling encode/audio threads (Pulse overrun → audio gap in the continuing buffer).
Trigger: press F8 with a long replay duration.
Effect: multi-second freeze, possible network timeout/disconnect in a multiplayer game, hitch in the ongoing replay audio.
Suggested fix: reuse the `RecSaveJob` pattern: snapshot (already done) then hand clones/PCM/codecpar to a worker; return immediately and flash on completion via an event flag like `audio_events`.

### [F9] Several failures silent or misattributed — Severity: Medium; Category: UX/error reporting; Location: 571-574, 1294-1378, 952-965, 1363-1367, 942-946, 966-968, 1589-1599
Evidence: buffer start alloc/open/frame/sws/ring/PCM/invalid-duration failures only `log_error` and return; recording encoder failure always chats "libx264 encoder not found" even for odd dims/OOM (F1); stop with 0 frames / no encoder / clone failure discards with no chat (952-965, 902-930). PCM snapshot malloc failure silently drops all audio (942-946, 1589-1599) and codecpar alloc/from-context failure is unchecked/silent (966-968).
Why wrong: player presses F8/F7, nothing visibly happens (or wrong reason), buffer silently not running so a later F8 save also fails mysteriously.
Trigger: odd dims, huge `replay_duration` in config (rejected only >11179 s; 1363), OOM, encoder open failure.
Effect: feature appears randomly broken; support reports unactionable.
Suggested fix: `chat_add` on every user-initiated start/stop failure path with the actual reason; clamp `replay_duration` to a sane max (e.g. 600) instead of only overflow-checking.

### [F10] `recorder_init` overwrites configured audio monitor source — Severity: Medium; Category: logic/config; Location: 341, 286-298
Evidence: `audio_detect_monitor(settings.audio_monitor_source, sizeof(...));` unconditionally; cross-file: config.c imports/persists `audio_monitor_source` (759/509) and config.h:216 defines it as a user setting.
Why wrong: a user-chosen monitor source is replaced at every startup by the default sink's monitor (or empty string if `pactl` fails), then persisted back. Also blocks init on `popen("pactl ...")` with no timeout.
Trigger: set a non-default monitor in config/UI, restart.
Effect: recordings capture the wrong device's audio (or none) despite correct config; setting appears to not save.
Suggested fix: only auto-detect when `settings.audio_monitor_source[0] == '\0'`.

### [F11] Packet duration = gap *before* the packet; stalls inflate file/ring duration — Severity: Low; Category: timing/container; Location: 1035-1045, 1226-1237, 878, 1453
Evidence: `pkt->duration = rec_gap;` where gap is pts minus previous pts; drained final packets get `duration = 1`.
Why wrong: duration semantics are "how long this packet displays", i.e. gap to the *next* packet. After a stall (minimize/pause/queue drops), the first post-stall frame claims the whole stall as its duration; if it's the last frame, MP4 duration extends by the stall with a frozen frame, and ring trim accounting (390) treats that packet as minutes long and evicts everything else.
Trigger: minimize/pause 60 s mid-buffer, resume, save replay immediately.
Effect: replay with a long frozen tail / ring suddenly emptied to ~1 packet; duration metadata wrong.
Suggested fix: assign duration when the next packet arrives (patch previous), or set duration=1 and let pts carry timing; cap gap contribution to ring accounting.

### [F12] Replay save never skips to a keyframe — Severity: Low; Category: logic; Location: 1546-1571, 388-406
Evidence: snapshot clones from `oldest_idx` unconditionally; trim tries to preserve a keyframe start but explicitly gives up when none exists (398 `vbuf_has_keyframe()` guard), and ring wrap at `MAX_PACKETS` (354-365) can overwrite the leading keyframe when duration config is huge.
Trigger: stall-trim leaves a P-frame-headed ring (F11), or `replay_duration` ≫ 65536/fps seconds via config; save in that window.
Effect: replay starts with undecodable P-frames — garbage/grey until next keyframe (~1 s GOP), or player rejects.
Suggested fix: in save, advance start index to first `AV_PKT_FLAG_KEY` packet (adjust pts offset and audio align accordingly); if none, return 0 with error flash.

### [F13] `audio_detect_monitor` contract unsafe; truncation silent — Severity: Low; Category: API robustness; Location: 286-298 (stub 40)
Evidence: `buf[0] = '\0';` with no NULL/len check; `snprintf(buf, len, ...)` with `len` int→size_t (negative = huge); sink read into 128 B and written into caller's 64 B settings field with silent truncation; `NO_FFMPEG` stub doesn't even clear buf.
Trigger: any future caller with small/NULL buffer; long Pulse sink names (>56 chars → `.monitor` suffix truncated off).
Effect: crash/overflow in theory; in practice wrong/nonexistent source name → no audio, no diagnostic.
Suggested fix: `if(!buf || len<=0) return;` check snprintf return ≥ len and clear+log on truncation; make stub clear buf too.

### [F15] Wall clock (`av_gettime`) used for all durations/pts — Severity: Low; Category: timing/portability; Location: 604, 787, 1024, 1131, 1218, 1392, 1880, 1914
Evidence: start times, capture timestamps, audio chunk times, max-length check all `av_gettime()` (gettimeofday-based, not monotonic; `av_gettime_relative` is the monotonic one), while capture gate uses `window_time()`.
Trigger: NTP/manual clock step during recording/buffer.
Effect: pts jump/negative (bump guard masks small steps), premature max-length stop, A/V misalignment by the step size.
Suggested fix: switch all internal timestamps to `av_gettime_relative()` consistently.

### [F16] Stopping a recording blocks on the previous async save — Severity: Medium; Category: performance/feel; Location: 976-985
Evidence: `if(rec_save_thread_running) { pthread_join(rec_save_thread, NULL); ... }` on the main thread before spawning the new save worker; shutdown's join (1952-1955) is intentional, this one is in the stop path.
Why wrong: the async save (638-643) only defers one save; a second stop waits for the first save's remaining AAC encode + mux inline, reintroducing the freeze it was meant to remove.
Trigger: stop a long recording, start and stop another (even a short one) while the first MP4 is still muxing.
Effect: game freeze on the second stop proportional to the first save's remaining work; in multiplayer, possible timeout.
Suggested fix: keep a small queue of save jobs drained by one persistent worker, or allow concurrent workers with distinct filenames (F6); never join on the stop path except at shutdown.

## Suspected issues / needs runtime test

### [S1] Pixel-pack state and framebuffer-size mismatch — Severity: High if present; Location: 1905-1907, 1865
`glReadPixels` assumes tight `w*4` rows and that `settings.window_width/height` equals the default framebuffer size. No `GL_PACK_*` setter was found in src/ (verification grep), so pack-state overflow is not evidenced in-tree; on HiDPI/Wayland-scaled displays, logical size ≠ framebuffer size → cropped bottom-left capture. Test: grep/run with pack state set; run at 150% scaling and compare captured vs on-screen framing. Fix regardless: set/restore `GL_PACK_ALIGNMENT=1, ROW_LENGTH=0` around readback (with F5), and source dims from the actual framebuffer size.

### [S2] Audio thread join can hang stop/shutdown — Severity: High if present; Location: 1115-1122, 896, 1412, 1444
Stop paths set running=0 then `pthread_join` while thread may block in `pa_simple_read` on a suspended/silent monitor source; no timeout/cancel. Test: suspend the sink (`pactl suspend-sink`) mid-recording, press F7/stop, watch for freeze. Fix: `pa_simple_flush`/drain semantics don't interrupt read; consider async Pulse API or detach-with-lifetime-management.

### [S3] Encoder API assumptions: level 4.1, frame reuse, EAGAIN drop — Severity: Medium; Location: 437-438, 1018-1066, 1212-1244
(a) Fixed `level=41` with >1080p or high fps may make libx264 refuse/warn — test 2560×1440 and 3840×2160 starts. (b) `rec_vframe`/`vframe` overwritten by sws each frame without `av_frame_make_writable`; if encoder holds a reference (delay), in-flight frames corrupt — test with preset without zerolatency or check refcounts. (c) `avcodec_send_frame` failure (incl. EAGAIN after a packet-alloc failure mid-drain) drops the frame but `rec_last_pts` already advanced, so following P-frames reference a missing frame (smear to next keyframe) — the exact failure the pts comment tries to avoid. Fix: level 0/auto or scale by resolution; make-writable before sws; on EAGAIN drain then resend once.

### [S4] `log_*` and settings read from worker threads — Severity: Low; Location: 999, 1039, 1118, 1105
Chat is carefully deferred to main thread (231 comment) but `log_info/error/warn` are called from encode/audio/save threads, and audio thread reads `settings.audio_monitor_source` while UI/config could rewrite it. Verify log implementation is thread-safe and source string can't be torn/unterminated. Test: TSan + spam F7/F8 with failing audio.

### [S5] No color metadata/range signalling — Severity: Low; Location: 457-459, 1340-1341, encoder setup
sws defaults (BT.601 limited) with no `colorspace/color_range` on context/frame; HD players assume BT.709 → washed/shifted colors vs in-game. Test: capture saturated red/green test scene, compare in player. Fix: set sws colorspace details + `AVCOL_SPC_BT709`/range on encoder.

### [S6] Audio timeline assumes gapless capture; stale audio muxed as current — Severity: Low; Location: 1134-1174, 1504-1538, 1610-1619
PCM timestamps derive from end-time minus total bytes, assuming contiguous samples. Device suspend/underrun gaps compress audio vs video (drift after gap); if capture died long before save, align caps the lead (1532-1535) but still muxes old audio at replay start. Test: kill/suspend Pulse mid-buffer, wait, save replay, check audio content/sync. Fix: drop audio whose end predates video start by >1 block; insert silence for detected gaps.

### [S7] Latent unreachable-state hazards — Severity: Low; Location: 548, 536-546, 1285-1289, 40
`recorder_start_recording` has no already-running guard (buffer start does, 1269): a second call leaks `rec_vbuf`/PCM, orphans the encode thread handle, double-starts. `recorder_free_buffer_resources` frees the `vbuf` array but not packets inside, and doesn't reset count/write/duration. Buffer start frees old encoder but not old `buf_codecpar`/`vbuf`/`pcm_buf`. All appear unreachable via current toggle/stop sequencing (cross-file callers: main/hud toggles only), but one new caller or error path activates them. Also unconditional `<pthread.h>`/`popen` vs `_WIN32` guard only on unistd/signal (6-11) — verify Windows build actually uses MinGW pthreads. Fix: add guard; make free helpers complete and idempotent.

### [S8] `vbuf_trim` quadratic when ring has no keyframe — Severity: Low; Location: 388-406, 1244
Each outer-loop drop re-evaluates `vbuf_has_keyframe()` (O(count), up to 65536) in the inner-loop condition; with regular 1 s GOPs the scan exits early and normal per-frame trim drops few packets, but a keyframe-less ring with duration far over the cap (e.g. F11 stall packet, F12 states) makes that trim O(n²) on the encode thread → raw queue fills → frame drops. Test: force long GOP/no keyframes, profile encode thread. Fix: track keyframe count incrementally in push/drop.

### [S9] Capture clobbers GL framebuffer/read-buffer state and drains the error queue (demoted F5) — Severity: Low/latent; Location: 1904-1913
Evidence: `for(...glGetError()...) {}`; `glBindFramebuffer(GL_FRAMEBUFFER, window_gl_default_framebuffer); glReadBuffer(GL_BACK); glReadPixels(...)` with no save/restore. Demoted because the sole call site (main.c:3108) runs after display() and before screenshot_capture(), which rebinds the default framebuffer itself (main.c:2241), and the flash overlay drawn after capture assumes the default framebuffer — no in-tree caller was found that expects an FBO binding preserved across capture, so the claimed visual corruption is not evidenced. Remaining real cost: pre-existing GL errors are silently eaten while recording, and any future caller/FBO pass around capture would break. Fix: save/restore `GL_FRAMEBUFFER_BINDING`/`GL_READ_BUFFER`, or document the contract; log drained errors.

## Gameplay / physics / feel risks
No physics/gameplay logic in this file. Feel risks are F3 (slow-motion/drifting recordings), F8 (multi-second freeze on replay save — worst in multiplayer), S9 (latent GL-state clobber), hot-path cost: synchronous `glReadPixels` stall + sws + up to two simultaneous veryfast x264 encodes + a full-frame memcpy when both pipelines run (1917-1919), with only 8 pooled buffers for up to 16 queued frames (pool misses fall back to malloc/munmap of multi-MB buffers on the render thread). Queue-full frame drops are silent (1930, 1941) — no counter/log, so players can't tell why a clip stutters. Resize/fullscreen-toggle discards the replay buffer entirely (1875-1879) — intentional but harsh; consider restarting buffer at new size automatically.

## Suggestions (not bugs)
1. Exponential PCM growth (double capacity) instead of +5 s reallocs (1159-1164): avoids copying up to ~115 MB on the audio thread every 5 s, which can overrun the 4-block Pulse buffer and glitch audio. Low effort/risk.
2. Raise frame pool to 2×`MAX_RAW_FRAMES`+2 or per-pipeline pools: matches worst-case queue occupancy, removes mmap churn when both pipelines run. Memory cost ~9 extra frames.
3. Drop the pointless encoder drain in `recorder_buffer_stop` (1448-1458) whose packets are immediately freed, or keep it only if a final save is intended. Saves stop latency.
4. Count/log dropped raw frames (queue full, GL error, alloc fail) once per second: diagnosability for stutter reports.
5. Set x264 `threads` explicitly / consider `superfast` when both pipelines run: two veryfast encoders + game can saturate CPU and cause the very drops in (4). Needs benchmarking.
6. Recreate `videos/` dirs at start/save, not only init (334-343), and report the path on open failure: handles deleted-dir/read-only-CWD cases gracefully.

## Cross-file checks
- hud.c:9645-9646, 9692, 9700 — `recorder_set_fps/bitrate(settings.recording_*)` passed through unclamped (F2); hud.c:9796 replay slider 10-120, 9780 toggle buffer.
- config.c:757 `replay_duration` via `atoi` (unclamped), 576-577 window `xres/yres` via `atoi`, 759/509 `audio_monitor_source` import/persist, config.h:198/216 field types (F9, F10); main.c:2813 `replay_duration==0 → 30`.
- main.c:2176 toggle recording, 2328 shutdown, 2868 init, 2872 buffer start, 3096 `recorder_save_replay()` return branched on (F7), 3108 capture call site.
- window.c:32, 1298-1402 / window.h:163 — `window_gl_default_framebuffer` semantics for F5/S1.
- recorder.h:5-30 — public API surface; `audio_detect_monitor` has no external caller/declaration found (F13). No whole other files were read.

- Verification pass 1: main.c:3108 sole capture call site (after display, before screenshot_capture); no `GL_PACK_*` setter in src/; config.c:2724-2758 editor ranges fps 30-60 / bitrate 500-50000 / replay 1-300, but file import is `atoi` unclamped (config.c:754-759).

## Coverage statement
Read all lines 1-1959 in two chunks (1-1600, 1601-1959) plus the targeted cross-file greps above. Not verified: FFmpeg/PulseAudio library behavior at runtime (level limits, EAGAIN frequency, negative-stride sws, `pa_simple_read` blocking on suspend — S2/S3), thread-safety of `log_*`/`chat_add` implementations, actual framebuffer-vs-settings size relationship (S1), config-file value ranges beyond the `atoi` import sites, and build-variant compilation (`NO_FFMPEG`, `USE_PULSEAUDIO`, Windows). No code was compiled or executed.

## Verification pass 1
- Source lines re-read: 1959; findings checked: 23 (F1-F15, S1-S8); corrections: 9 — (1) F14 removed as false positive: every running flag has a single writer thread (main) for its bare main-thread reads, cross-thread reads/writes go through the PCM/raw/audio-state mutexes or pthread_create happens-before, so no data race is evidenced; (2) F5 demoted to S9 (sole call site main.c:3108 does not preserve/expect FBO state; screenshot path rebinds); (3) F6 concurrent-interleave claim removed (join at 976-979 serializes recording saves, replay save is synchronous; overwrite is sequential); (4) F4 severity High→Medium (PCM realloc failure truncates, growth ends at allocation failure); (5) F9 expanded with silent PCM-snapshot/codecpar failures at 942-946/966-968/1589-1599; (6) missed F16 added; (7) S1 pack-state overflow narrowed (no GL_PACK_* setter in src/); (8) S8 quadratic mechanism corrected to outer-loop re-scan; (9) header verdict moderate-high→moderate and coverage/cross-file references updated for F5/F14/F16/S9.
- False positives removed/downgraded: F14 removed, F5 downgraded/moved to S9.
- Missed findings added: F16 (stop joins previous save worker on main thread).
- Coverage fixes: none needed — table already tiles 1-1959 contiguously; only finding-ID references in rows updated.
- Remaining unverified: FFmpeg/PulseAudio runtime behaviour (S2/S3/S5/S6), log_* thread-safety (S4), framebuffer-vs-settings size on scaled displays (S1), build variants (NO_FFMPEG/USE_PULSEAUDIO/Windows, S7); no code compiled or executed.
