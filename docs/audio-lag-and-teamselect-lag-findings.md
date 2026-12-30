# Findings: recording audio delay, and team-select lag after a map load

Status: fixed (see "Fixes applied" at the end). Investigation evidence below
was produced before the changes; line numbers refer to the pre-fix tree.

Evidence used: `build/KyroSpades/logs/2026-12-29.log`,
`build/KyroSpades/videos/recordings/KyroSpades_2026-12-29_19-16-02.mp4`
(mp4 container parsed directly), `build/CMakeCache.txt` (`ENABLE_OPENGL_CORE=OFF`),
`build/KyroSpades/config.ini`, and the source lines named below.

---

## 1. Recording / replay audio is seconds late

### What the log says

```
recorder.c: tested 3 s (19:16:02 -> 19:16:05), 60 video frames
recorder.c:752: PCM start offset 1.980s, captured audio 0.683s
```

MP4 container: video `mdhd` duration 2.417 s, audio `mdhd` duration 0.704 s but the
audio track `tkhd` duration is 2.685 s — i.e. the 0.704 s of audio was written starting
at ~1.98 s, near the end of a 2.42 s video, with no audio for the first 2 s.

### Root cause chain

1. `src/recorder.c:910` — `pa_simple_new(..., PA_STREAM_RECORD, dev, "replay-buffer", &ss, NULL, NULL, &error)`.
   The 8th argument (`attr`, the `pa_buffer_attr`) is `NULL`, so PulseAudio uses its
   defaults, whose record `fragsize` is the server default (about 2 s). PulseAudio starts
   recording at stream creation and the first `pa_simple_read()` of one 1024-frame block
   blocks until the buffer is filled, then returns the **oldest** 21 ms of that ~2 s
   backlog. From then on the thread reads at real-time pace, so a ~2 s backlog is kept
   for the whole recording (and the last ~2 s is never read — that is why a 3 s
   recording only captured 0.683 s of audio).
2. `src/recorder.c:933` — `chunk_start_us = av_gettime() - 1024 * 1000000 / 48000`.
   This assumes the block that just returned was captured ~21 ms ago. With the
   PulseAudio backlog it was actually captured ~2 s ago, so `rec_audio_start_us`
   (line 957) is recorded ~2 s too late.
3. `src/recorder.c:437` `recorder_audio_lead_us()` / line 750-752: the muxer then
   *adds* that ~1.98 s as a positive audio lead to the audio interleaving and PTS.
   The estimate error and the mux shift therefore compound: audio that really belongs
   at video time 0 is written at 1.98 s, and the tail is truncated.

So both the `pa_simple_new` default buffer (~2 s latency, oldest-first read) and the
wrong timestamp estimate in `audio_capture_thread` are at fault; the `+1.98 s`
shift is the direct visible symptom. `audio_monitor_source` in the tested config is a
Bluetooth monitor (`bluez_output.*.monitor`), which adds further device latency on top.

### Replay (F8) — same family, worse

- `src/recorder.c:1147`: the PCM ring is sized `(replay_duration + 5)` seconds while the
  video ring holds `replay_duration`. `src/recorder.c:1490` normalises both tracks to
  their own first packet, so the saved replay starts its audio ~5 s before its first
  video frame.
- The shared `audio_capture_thread` feeds it, so the ~2 s PulseAudio backlog applies
  here too. Net: reply audio lands roughly 5 s + buffer latency behind the video
  (and the last ~2 s of audio is missing). There is no `pcm_start`/lead logic at all
  on the replay path (`rec_audio_start_us` is recording-only).

Fix direction (later): give `pa_simple_new` an explicit small `pa_buffer_attr`
(`fragsize`/`maxlength`, `PA_STREAM_ADJUST_LATENCY`), and derive the block timestamp
from `pa_simple_get_latency()` (or move to the `pa_stream` API with real sample
timestamps) instead of `av_gettime() - one block`. For replay, align the audio ring to
the video ring's window instead of keeping +5 s of unaligned history.

### Live reproduction (this machine's PulseAudio/PipeWire)

A test program calling `pa_simple_new(..., NULL attr, ...)` exactly like the recorder,
recording the default monitor source:

```
default(attr=NULL): open=38ms  first_read=2290ms  latency_after_first=2027ms
                     reads=49 in 3.31s  (only ~1.05 s of audio)
attr fragsize=4096:  open=43ms  first_read=63ms    latency_after_first=0ms
                     reads=142 in 3.06s
```

So the ~2 s in the log's "PCM start offset 1.980s" is a standing **buffer backlog**, not a
slow device open: `pa_simple_new` returns in 38 ms, the first read blocks 2.29 s and the
latency reported by `pa_simple_get_latency` is 2027 ms. The first block is audio from
about 2 s earlier, so the mux's +1.98 s lead is a pure shift of that stale audio.

---

## 2. "Insane lag" in the team-select screen on connect / map switch

The team-select screen is entered in `read_PacketStateData()` (`camera_mode =
CAMERAMODE_SELECTION`, `screen_current = SCREEN_TEAM_SELECT`, `network_map_transfer_end
= 1`), and `main.c:3150` clears `network_map_transfer` 0.5 s later so the world is
drawn from the fixed overhead camera at `(256, 79, 256)`
(`src/cameracontroller.c:998`, straight down, FOV up to 110° from the config).

### Main cause: the legacy renderer re-meshes and re-uploads the whole visible water surface every frame

- `build/CMakeCache.txt:321 ENABLE_OPENGL_CORE=BOOL=OFF`, so `src/water.c` compiles the
  **legacy branch** at `src/water.c:1351`: `bool rebuild_mesh = true;` — the complete
  water mesh is rebuilt from the map on the main thread and re-uploaded
  (`tesselator_glx` → `glx_displaylist_update`, `src/water.c:1456`) **every frame**.
  The Core branch (line 1337) caches the mesh and lets the vertex shader displace it.
- The team-select camera (`src/cameracontroller.c:998`: x = 256, y = 79, straight down;
  the user's `camera_fov = 110`, far plane 256) sees the water disc of radius
  `render_distance = 128` almost in full. The in-game view only sees the ground-level
  frustum, about half of it.
- Measured with the engine's own headless bench (`tools/bench`, real `water.c`, real
  `chunk.c`, 512×512 map extracted from the recorded demo — a water map: **all 262,144
  columns are water at y = 1**):
  - team-select (all tiles in view): **51,992 quads, 15.1–17.3 ms/frame** CPU
    (min 11.1), ~3.9 MB VBO re-uploaded per frame;
  - ground-level view (front half-plane): 25,996 quads, 9.1 ms/frame.
  So the menu alone costs ~2× the CPU of the ground view, plus the larger GPU fill/draw
  and the fixed 4 MB/frame upload. On the logged map the team-select frustum covers
  ~58,900 water cells. It is not the whole span (69,700), the vertical FOV trims it.
- `water_invalidate()` on map load (`src/water.c:459`) also clears the snapshot, so the
  first frames after a switch take the per-cell untrusted fallback in
  `water_sample_surface_cell()` (`src/water.c:989`, lines 1015/1027: `map_isair_nolock`
  + `water_seabed_color_no_cache` per visible cell). With `WATER_LEVEL = 1` that scan is
  only one voxel, so this adds little; the worker sweep (16,384 cells per slice,
  `WATER_CELL_BUDGET`) mostly keeps the main thread off the hook. It is *not* the big
  cost here — the full rebuild is.

### Secondary cost, same window: the 50 ms chunk upload budget + per-chunk shadow rebuild

- `src/chunk.c:1572` `chunk_rebuild_all()` queues all 256 chunks after every map load
  (cache-hit path too), and `chunk_update_all()` (`src/chunk.c:1471`) allows a
  **50 ms** upload budget per frame while `chunk_bulk_pending > 0` — a 20 fps floor for
  the duration of the drain, on top of whatever else the frame does (water above).
- `src/chunk.c:1563` calls `shadow_invalidate()` for every batch of uploaded chunks,
  so during that drain the 2048² shadow map (all chunks within ~176 units, no frustum
  culling, `chunk_draw_shadow`) is redrawn every frame as well.
- Ruled out as the main cause: chunk meshing itself. On the real recorded map the
  bench measures **0.306 ms/chunk, 313 ms total on one core** for the default naive+AO
  mesher (561,166 terrain quads) — ~45 ms wall over the 7 worker threads. The VXL load
  is 68 ms. Neither explains a multi-second menu stall.
- Also not a factor: the lazy font atlas (`2048:2048px [size 79.5]`) happens later, at
  the first big damage number, not on the team-select screen.

Fix direction (later): make the legacy water path cache its mesh the way the Core path
does (animate colour in place / use a colour modulation instead of re-tessellating and
re-uploading ~4 MB of vertices per frame), shrink/split the 50 ms chunk upload budget
and avoid redrawing the shadow map per uploaded chunk.

---

## Fixes applied

### Audio (recording + replay)

- `src/recorder.c` `audio_capture_thread`: `pa_simple_new` now receives an explicit
  `pa_buffer_attr` (fragsize = one 1024-frame block = 4096 bytes, maxlength = 4 blocks)
  instead of `NULL`. Live check on this machine: first read 42 ms after open and a
  standing latency of 10–45 ms instead of 2290 ms / 2027 ms.
- The block timestamp is now measured: `chunk_end = av_gettime() -
  pa_simple_get_latency()`, `chunk_start = chunk_end - block` (was
  `av_gettime() - block`). This is what the recording mux uses for its lead, so the
  +1.98 s shift disappears.
- The capture thread stores the wall-clock end of the newest PCM block
  (`pcm_audio_end_us`) alongside the replay ring. `recorder_save_replay()` computes the
  video's first-frame wall time from `buffer_start_time + v_pts[0]` and aligns the audio
  to it: whole 1024-frame blocks that pre-date the first video frame are dropped, the
  remainder is applied as a small positive lead (`recorder_replay_audio_align()`).
  This removes the ~5 s ring mismatch and the ~2 s buffer lag from replays.

### Team-select lag

- `src/water.c`: per-cell `water_sunlit_color()` no longer calls
  `lighting_sunlight_scale()` (~5.5 ms/frame on the team-select view); the scale is
  read once per frame and passed in.
- `src/water.c`: the CPU vertex waves now compute each shared corner height once per
  row instead of four times per quad (~4 ms/frame saved). A fixed-time comparison of
  the uploaded vertex/colour buffers against the pre-change build is byte-identical
  (three maps: 5579, 2588 and 27895 quads). Team-select water cost: 17.3 → 9.3 ms/frame
  (ground view 9.1 → 4.5 ms).
- `src/chunk.c`: the bulk upload budget during a map load dropped from 50 ms to 10 ms
  per frame, so the chunk drain no longer caps the whole team-select screen at ~20 fps.

Not changed: the legacy renderer still rebuilds the water mesh every frame (the CPU
wave path has no shader to displace vertices). Eliminating that completely needs a
GPU wave path for the non-Core renderer, which was judged too invasive to do blind.


### Follow-up recorder fixes

- Stopping a recording (F7) used to encode the AAC track and mux the MP4 on the main
  thread, freezing the game for about a second per stop. The snapshot is still taken on
  the main thread (packet clones plus one PCM memcpy); the encode and the mux now run in
  `rec_save_worker()` on a private `RecSaveJob` (packets, PCM, codec parameters, time
  base, start time, file name). The worker is joined before the next save and in
  `recorder_shutdown()`. Verified end to end against real libx264/libavformat: the MP4
  reopens, all frames decode, timestamps are monotonic and the audio stream starts at the
  expected offset.
- The multi-megabyte capture buffers are recycled through a small locked pool instead of
  being `malloc`/`free`d per frame on the render thread (glibc serves those with
  `mmap`/`munmap`, so every captured frame faulted in new pages).
- Recording now stops itself after 10 minutes (`REC_MAX_SECONDS`); packets stay in memory
  until the file is written, so a long recording was an unbounded allocation.
- The replay window has a 5 s floor (`replay_buffer_seconds()`): the ring is trimmed to a
  keyframe and its GOP is one second, so a 1-2 s window from the config file could not
  hold a whole GOP.
- Leaks fixed: the PCM/video snapshot when the replay file cannot be named, and the queued
  packets in `recorder_free_recording_resources()`.

Not changed: `glReadPixels` is still a synchronous readback on the draw thread (a PBO or
async readback is a larger change), and the saved video still uses bilinear `sws_scale`
for its chroma planes.
