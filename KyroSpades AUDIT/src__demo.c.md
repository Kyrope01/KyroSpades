# Audit: src/demo.c
- Lines/bytes: 813 lines, 32527 bytes.
- Role: Demo recording (raw server-to-client packets in the aos_replay v1 container: 2-byte header, then float timestamp + uint16 length + packet records), demo file listing, and playback: preload-all-packets loading, frame update dispatch through the network handler table, pause/speed, forward/backward seeking with per-map VXL snapshots and silent fast-replay, plus the freeze-aware `game_time()` clock. Playback is adapted from ZeroSpades (per header comment, lines 2-7); the rest appears project-original, with heavy integration into teamplay/daytime/flashlight/VR/edit-mode state.
- Overall risk verdict: **Medium.** The loader validation (monotonic finite timestamps, non-zero length, truncated-tail tolerance, capacity-overflow guard) and recorder write-failure handling are unusually careful. The real risks are state-consistency bugs around seeking across map changes (snapshot duplication, pre-StateData teamplay state skipped, failed seek still moving the clock, backward seek into a map-load window permanently skipping MapStart, stale map-transfer-end flag across open), an unchecked-allocation crash in the Windows list path, unclamped frame dt causing packet bursts, and no size/duration cap on untrusted demo files. No critical/high confirmed issue found in this file alone.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-37 | Header comment, includes | Design note; stdio/stdlib/string/time/math/limits/stat, dirent non-Windows, project headers | OK; redundant extern at 290 (Sug.7) |
| 38-66 | `demo_list_ctx`, `demo_list_cb` | POSIX list callback: `.demo` suffix filter, doubling realloc (checked), `demos/<name>` strdup (checked) | F10, S1 |
| 67-111 | `demo_list_files` | Windows FindFirstFile branch or `file_dir_list`, insertion sort, returns count | F1, F10, S1 |
| 112-174 | `CurrentDemo`, `create_demo_file` | mkdir demos, timestamped unique name (attempt suffixes), write 2-byte header {1,3} | F8; TOCTOU note in Sug. |
| 175-200 | `register_demo_packet`, `demo_record_teamplay_packet` | Validate packet, write ts/len/data, stop recording on any failure | OK; S7 (>64KiB packet) |
| 201-237 | `g_initial_state_pending`, `demo_set_protocol_version` | Seek-patch header byte 1, restore position, stop on restore failure | OK |
| 238-271 | `demo_record_initial_state`, `demo_start_record`, `demo_stop_record` | Synthesized teamplay/sky initial packets after first StateData; start/stop lifecycle | F8, S2 |
| 272-296 | Playback globals, `demo_seeking/demo_muting`, helpers | `DemoPlaybackState`, seeking vs muting flags, `packets[256]` extern, is_playing/seeking/mute | OK |
| 297-339 | Game clock: `demo_is_frozen`, `game_clock_sync`, `game_time` | Freeze-aware monotonic clock via paused-total bookkeeping | F9, Sug.6 |
| 340-365 | `free_packets`, `dispatch_packet` | Free packet+map arrays; dispatch by id byte with len-1 | OK given loader invariants; S5 |
| 366-389 | `detect_bootstrap_end` | Last contiguous MapStart/MapChunk/StateData/ExistingPlayer/teamplay-bootstrap timestamp | S3 |
| 390-507 | `demo_playback_open` | Close prior, validate header, preload all records, reject invalid, keep truncated tail, set network globals | F6, F12, S6, S8 |
| 508-527 | `demo_playback_close` | Reset teamplay/edit/VR, free, zero state/clock/network globals | F12, S4, S6 |
| 528-568 | `demo_playback_update` | Advance current_time by dt*speed, dispatch due packets, teamplay_tick deltas, finish detection | F5, F7 |
| 569-611 | `demo_playback_save_initial_map` | Snapshot decompressed VXL per StateData, dedup vs last snapshot only | F2, S8 |
| 612-627 | `demo_map_for_time` | Latest snapshot at/before time, break on first future, fallback first | F2 |
| 628-666 | `demo_reset_world` | Restore snapshot VXL, rebuild chunks, reset players/effects/chat/daytime, return StateData index | F3, F4, F11, S4 |
| 667-716 | `demo_fast_replay_to` | Silent replay from index to target, skip MapStart/MapChunk, pending-mark special case | F3, F11, S4, S5 |
| 717-778 | `demo_playback_seek` | Clamp to [bootstrap,duration], backward reset+replay or forward muted dispatch, binary-search index | F3, F4, F7, F9, F11 |
| 779-813 | fast_forward/pause/resume/toggle/set_speed | Thin controls; speed clamped 0.25-8, NaN rejected | F7, Sug.4 |

## Confirmed bugs

### [F1] Windows demo listing: unchecked realloc/strdup -> NULL deref / NULL entries — Severity: Medium; Category: crash/memory (OOM path); Location: lines 81-87, 98-108
Evidence: `*out = realloc(*out, cap * sizeof(char*));` then `(*out)[count++] = strdup(path);` with no NULL check on either (contrast the POSIX callback at 54-64, which checks both).
Why wrong: realloc failure overwrites `*out` with NULL (leaking the old array) and the next line writes through NULL. strdup failure stores NULL, which the insertion sort then passes to `strcmp((*out)[j], key)` (line 103) and the caller later passes to open/free logic.
Trigger/specific case: Windows, demos directory with enough entries (or memory pressure) that the 16/32/64... growth realloc or a strdup fails.
In-game/runtime effect: crash opening the demo browser; lost list allocation.
Suggested fix: mirror `demo_list_cb`: `char** grown=realloc(...); if(!grown) break/return count-so-far;` check strdup and skip/stop; also guard `cap` doubling against int overflow while there.

### [F2] Map-snapshot dedup only checks the last snapshot: duplicate VXL copies accumulate and list becomes unsorted — Severity: Medium; Category: logic/memory growth; Location: lines 584-587, 602-608, 614-621
Evidence: `if (DemoPlaybackState.maps[DemoPlaybackState.map_count - 1].packet_index == pkt) return;` — no search of earlier snapshots; appends at `maps[map_count++]`. `demo_map_for_time` meanwhile `break`s on the first snapshot with `timestamp > time`, i.e. assumes timestamp-sorted order.
Why wrong: with snapshots [A,B,C], seek back before B then forward across B's StateData: last is C, so a second copy of B is appended -> [A,B,C,B'], violating the sorted invariant `demo_map_for_time` relies on. Repeated scrub cycles across map boundaries (back before B, forward past C, back before B, forward across B...) append further full VXL copies each cycle, unbounded for the session. Correct-map selection currently survives only because crossing a map re-appends its snapshot last; if that re-save allocation fails (lines 592-599 silently return), the stale duplicate B' can shadow C in `demo_map_for_time` and a backward seek restores the wrong map geometry while replaying C's packets.
Trigger/specific case: multi-map demo, repeated backward/forward seeks across a map change.
In-game/runtime effect: memory growth of one decompressed VXL (MBs) per cycle; potential wrong-map restore in the alloc-failure corner.
Suggested fix: dedup by scanning all snapshots for `packet_index == pkt` (map counts are small), or insert keeping timestamp order; log when a snapshot cannot be saved.

### [F3] Backward seek replays from StateData, skipping pre-StateData teamplay config/marks it just reset — Severity: Medium; Category: state consistency/gameplay; Location: lines 635-665, 676-709, 737-740
Evidence: `demo_reset_world` calls `teamplay_reset_connection()` (line 645) and returns `m->packet_index`, documented in demo.h as "index of that StateData packet"; `demo_fast_replay_to(from, time)` therefore starts at StateData. Yet the file itself notes teamplay config/active-mark packets "precede the map packets" (lines 378-381) and fast-replay even has a special case for subtype-2 marks arriving while `map_loading` (lines 698-702) — packets that are before `from_index` and thus never replayed. The synthesized initial-state recording (lines 244-251) only compensates on the first map: `g_initial_state_pending` is set once at record start and cleared after the first StateData, so for map 2+ the server-sent config/marks before MapStart are the only copy.
Trigger/specific case: demo spanning a map change where teamplay marks/config were sent before the second map's MapStart; seek backward to any time in the second map.
In-game/runtime effect: teamplay features/north reference and active marks silently gone after the seek until the server happens to send fresh ones; same mechanism may drop a pre-StateData sky/daytime packet after `daytime_weather_reset_world()` (line 655) if the server sends it before StateData.
Suggested fix: start replay from the beginning of the map's bootstrap run (e.g. record in the snapshot the index of the first preceding MapStart/teamplay-bootstrap packet), or snapshot teamplay/daytime state alongside the VXL; at minimum replay the contiguous teamplay-bootstrap packets immediately preceding the StateData index.

### [F4] Failed backward seek still moves the playback clock and packet index — Severity: Medium; Category: logic/state consistency; Location: lines 737-740, 764-777
Evidence: `int from = demo_reset_world(time); if(from >= 0) demo_fast_replay_to(from, time);` — on `from == -1` (no snapshot, line 637, or `map_vxl_load` failure, lines 639-642) execution falls through to `DemoPlaybackState.current_time = time; finished = false;` and the binary search repositions `current_packet_index`.
Why wrong: the world was not reset (and on VXL-load failure may be partially mutated, which this file cannot see), but playback now continues from the target time applying future packets on top of the un-reset future world.
Trigger/specific case: backward seek in a demo with no StateData snapshot yet (e.g. recording without a map load, snapshot save failed at lines 593/599, or corrupt snapshot VXL), or any `map_vxl_load` failure during restore.
In-game/runtime effect: ghost players/blocks from the future state, desynced world for the rest of playback, no error surfaced to the user beyond a log line.
Suggested fix: on `from < 0`, abort the seek (keep current_time/index/finished unchanged) and log/notify; only commit clock+index after successful reset+replay.

### [F5] Frame dt unclamped and current_time unclamped: hitch/alt-tab dispatches a packet burst with effects unmuted — Severity: Medium; Category: gameplay/feel/performance; Location: lines 536-567
Evidence: `float dt = (float)(now - DemoPlaybackState.last_real_time); current_time += dt * speed;` with no dt cap and no clamp to `duration`; the dispatch loop then runs every due packet, and unlike seeks, `demo_muting` is false here.
Why wrong: any stall (window drag, alt-tab, debugger, slow map load in a handler, OS hiccup) is converted into demo-time advance at up to 8x speed, dispatching seconds-to-minutes of packets in one frame: sounds/particles/chat all fire at once, teamplay_tick gets one huge delta, and `current_time` overshoots `duration` (progress UI >100%, finished only set afterwards).
Trigger/specific case: pause-like stall of 10s at speed 8 -> 80s of demo dispatched in one frame; longer stall finishes the demo outright.
In-game/runtime effect: freeze + wall of noise, skipped content the user never saw, possible multi-second handler stall compounding itself.
Suggested fix: clamp dt to e.g. 0.25s (or auto-pause on large gaps), clamp `current_time` to `duration`, and mute effects when the catch-up span exceeds a threshold.

### [F6] Untrusted demo preload has no file-size, packet-count, or duration cap — Severity: Medium; Category: memory/DoS-by-file, malformed input; Location: lines 421-468, 443-450
Evidence: loop reads records until EOF; only per-record checks are `!len || !isfinite(ts) || ts < 0 || ts < last_ts`. No bound on count, total bytes, or ts magnitude; each record does a separate `malloc(len)`.
Why wrong: minimum record is 7 file bytes (4 ts + 2 len + 1 data) but costs a 16-byte entry plus a heap allocation with overhead — roughly 5-7x memory amplification — so a crafted/shared .demo can exhaust RAM or freeze the client for a long preload with no progress/cancel. A final timestamp near FLT_MAX is accepted: duration becomes ~3.4e38, normal playback can never finish, and seek-to-end calls `teamplay_tick(~FLT_MAX)`.
Trigger/specific case: user opens a large or crafted .demo from another player.
In-game/runtime effect: OOM crash / long hang on open; unfinishable demo with broken scrub bar.
Suggested fix: stat the file and cap size/records (or stream), cap ts to a sane maximum (e.g. 7 days) as invalid, and consider one arena allocation for packet data.

### [F7] Finished/paused state machine: seek-to-end not finished; pause-after-finish sticks — Severity: Low; Category: logic/state machine; Location: lines 562-567, 764-765, 784-806
Evidence: seek unconditionally sets `finished = false` even when `time == duration` and index == packet_count; `demo_playback_pause` sets `paused=true` even when finished, while `demo_playback_resume` returns early when finished, so toggle-pause can never clear that paused flag until a seek happens.
Trigger/specific case: scrub to the very end (UI shows playing, clock then overshoots per F5 before finishing); or press pause key after finish, then toggle again — nothing happens, and a subsequent seek lands paused unexpectedly.
In-game/runtime effect: minor UI/state confusion, physics freeze state depends on next update rather than the seek.
Suggested fix: in seek, set `finished = (time >= duration && index >= packet_count)` and call `game_clock_sync()`; make pause a no-op when finished (or resume clear paused before the finished check).

### [F8] Recording error paths lose data silently / leave junk file — Severity: Low; Category: ignored errors; Location: lines 167-172, 265-271
Evidence: header-write failure `fclose(file); return NULL;` leaves the created (empty/partial) .demo on disk, where it appears in the demo list and fails to open; `demo_stop_record` ignores `fclose` result entirely.
Why wrong: final flush failure (disk full, network FS) discards the tail of the recording with "Demo Recording ended" logged as success; the leftover headerless file also consumes the timestamped name, pushing later recordings to `-1` suffixes.
Trigger/specific case: disk fills during recording or exactly at stop.
In-game/runtime effect: silently truncated/unplayable demo; junk entry in demo browser.
Suggested fix: `remove(file_name)` on header failure; check `fclose`/`fflush` in stop and log_error on failure.

### [F9] Seek does not sync the game clock despite the documented invariant — Severity: Low; Category: logic/clock; Location: lines 308-311, 725-778
Evidence: comment says `game_clock_sync()` "is called at every state transition (pause/resume/finish/open/close)"; seek clears `finished` (line 765) but never calls it.
Why wrong: after seeking out of the finished state, `demo_is_frozen()` is false but `g_is_frozen` remains true until the next `demo_playback_update`, so anything querying `game_time()` after the seek returns, before the next update, sees a frozen clock while `demo_is_frozen()` already reports resumed (handlers dispatched during the replay itself still consistently see the pre-seek frozen state, since `finished` is only cleared at line 765, after replay). Effect is bounded to one frame plus seek-dispatched handlers (which arguably benefit from a constant timestamp), hence Low.
Trigger/specific case: demo finishes, user seeks backward; handlers timestamp effects/timers with the stale frozen time.
In-game/runtime effect: one-frame timer/animation offset; timers set during replay expire relative to resume, not seek moment.
Suggested fix: call `game_clock_sync()` at the end of seek (after finished/paused are final), or document seek as exempt.

### [F10] POSIX listing includes directories named *.demo; extension match is case-sensitive — Severity: Low; Category: logic/portability; Location: lines 47-66 vs 79-88
Evidence: `demo_list_cb` receives only a name and accepts any `*.demo`; the Windows branch explicitly skips `FILE_ATTRIBUTE_DIRECTORY`. `strcmp(name + n - 5, ".demo")` rejects `.DEMO`, which Windows pattern matching accepts.
Trigger/specific case: a `foo.demo` directory in demos/ is listed on Linux/macOS and fails to open; a `MATCH.DEMO` copied from Windows is invisible on POSIX.
In-game/runtime effect: dead entry in demo browser / missing demo, platform-dependent list.
Suggested fix: stat entries in the callback (or extend file_dir_list with type info) and compare the suffix case-insensitively.

### [F11] Backward seek into a map-load window permanently skips MapStart: following map never loads — Severity: Medium; Category: state consistency/gameplay; Location: lines 635-665, 676-710, 737-740, 764-777
Evidence: for a target after map 2's MapStart but before its StateData, `demo_map_for_time` selects map 1's snapshot (map 2's snapshot timestamp is its StateData, still in the future), `demo_reset_world` sets `network_map_transfer = 0` (line 664), and `demo_fast_replay_to` crosses map 2's MapStart/MapChunks only to `continue` past them (lines 692-697) without dispatching the MapStart handler. The seek then sets `current_packet_index` to the first packet after the target (lines 768-776), so that MapStart is never dispatched in this timeline. Cross-file: read_PacketMapStart is what sets `network_map_transfer = 1` and allocates/zeroes the compressed-chunk buffer (network.c:843-859), read_PacketMapChunk drops chunks when `!network_map_transfer` (network.c:181), and read_PacketStateData only decompresses when `compressed_chunk_data_offset > 0` (network.c:595).
Why wrong: on resume, the remaining MapChunks are dropped for lack of a transfer, StateData finds no accumulated chunk data and loads nothing, yet gamestate/player state from StateData is applied on top of map 1's geometry. The skipped MapStart also skips its seeking-mode extension resets (flashlight/dust/snow/VR/outfit, network.c:831-837), of which demo_reset_world only redoes some. Forward seeks into the same window are fine (MapStart is dispatched normally), as are backward seeks landing before MapStart.
Trigger/specific case: multi-map demo; play into map 2, then scrub backward to a moment during map 2's load (between its MapStart and StateData timestamps) and resume.
In-game/runtime effect: stuck on the previous map's geometry with the new map's players/gamestate for the rest of playback (until another map change whose MapStart is dispatched normally); no snapshot is saved for map 2 either, so later backward seeks into map 2 also restore map 1 (compounding F4).
Suggested fix: detect a target inside a load window (a MapStart at/before target whose StateData is after it) and either clamp the seek to that map's StateData/snapshot time, or replay the transfer for real: dispatch MapStart+MapChunks from the MapStart index with muting but not seeking so the transfer state and chunk buffer are rebuilt, then continue silent replay from StateData.

### [F12] `network_map_transfer_end` (and cached flag) not reset on open/close: stale end-of-transfer leaks into next demo — Severity: Low; Category: state consistency; Location: lines 500-502, 524-526
Evidence: `demo_playback_open` sets `network_connected/logged_in/map_transfer` and `demo_playback_close` zeroes the same three, but neither touches `network_map_transfer_end` or `network_map_cached`. Cross-file: MapStart sets transfer=1/end=0/cached=0 (network.c:857-859), StateData sets `network_map_transfer_end = 1` (network.c:591), and the teamplay packet handler computes its map_loading/pending-marks flag from `network_map_transfer && (!demo_is_playing() || !network_map_transfer_end)` (network.c:2831-2833).
Why wrong: after any demo (or live session) that reached StateData, end stays 1 across close+open, so during the next demo's pre-MapStart window the handler treats the transfer as already ended: pre-MapStart teamplay marks are applied immediately instead of queued pending, and the following MapStart's `teamplay_reset_map()` (network.c:838) then clears those active marks. Loading-screen logic keyed on transfer_end likewise sees a finished transfer before the new map's MapStart arrives.
Trigger/specific case: open demo A, play past first StateData, close, open demo B whose recording has teamplay marks before its first MapStart (the F3 bootstrap pattern).
In-game/runtime effect: bootstrap marks lost in demo B; possible one-window loading UI misstate. Self-heals at demo B's MapStart, hence Low.
Suggested fix: reset `network_map_transfer_end = 0` and `network_map_cached = 0` in both open (with the other globals at lines 500-502) and close (lines 524-526); consider the same in `demo_reset_world`.

## Suspected issues / needs runtime test

### [S1] Long listed names silently truncate in the 512-byte path buffer — Severity: Low (suspected); Category: buffer; Location: lines 60-65
Evidence: `char path[512]; snprintf(path,...,"demos/%s",name)` silently truncates names over ~505 chars, and the truncated path is what gets strdup'd/listed (only possible via packaged-asset listing, since dirent names are <=255). The originally suspected partial-list leak on `file_dir_list` error is disproved: file.c:78-111 only invokes the callback on paths that return a count >= 0, and returns -1 only when opendir (and any Android asset dir) failed before any callback.
How to test: list a demos dir via Android assets containing an entry with a >505-char name and check the listed path opens.

### [S2] Initial-state pending flag cleared before recorders confirm they wrote anything — Severity: Medium (suspected); Category: silently-not-working feature; Location: lines 244-251
Evidence: `g_initial_state_pending = false;` runs before `teamplay_record_initial(...)` / `daytime_weather_record_initial(...)`, both of which no-op if their extension is not yet negotiated/known (daytime_weather.c:152 `if(!record || !negotiated || time_of_day == TIME_UNKNOWN) return;`).
Why suspected: the design assumes ExtInfo/Sky are known by first StateData; if a server sends them after StateData, the initial teamplay/sky state is never synthesized into the recording and playback of that demo lacks it until the next update packet, with no log.
How to test: record against a server that delays ExtInfo/Sky past StateData; inspect whether the .demo contains the synthesized config/sky packets after StateData.

### [S3] Bootstrap detection breaks on any interleaved non-bootstrap packet — Severity: Low (suspected); Category: logic; Location: lines 373-389
Evidence: loop `break`s at the first packet that is not MapStart/MapChunk/StateData/ExistingPlayer/teamplay-subtype-0/2. The synthesized sky packet written after StateData (line 250) already terminates the run before ExistingPlayer packets, so bootstrap_end can precede player spawns; an ExtInfo or other packet before MapStart would make bootstrap_end 0.
Why suspected: seek(0) then lands before the world/player bootstrap the comment (lines 367-372) says it must not; playback self-heals as update dispatches the remaining packets, but seek-and-pause at 0 shows a map with no players/sky, and backward-seek replay may dispatch zero packets leaving `network_logged_in=0` (line 663) until time advances.
How to test: dump packet-id order of real recordings (0.75/0.76, with extensions) and check the prefix contiguity assumption; seek(0)+pause and inspect world state.

### [S4] Backward-seek/close reset set may be incomplete (edit mode, live effects) — Severity: Medium (suspected); Category: state consistency; Location: lines 511-527, 635-666, 668-672
Evidence: `demo_playback_close` resets edit mode (line 513) but `demo_reset_world` does not, and edit_mode_reset_connection (edit_mode.c:9-12) is the only clear of the editing[]/negotiated state. The chat question is resolved: read_PacketChatMessage (network.c:227+) has no demo_seeking suppression, so reset_world's clear-and-rebuild (lines 657-660) is what happens and fast-replay's comment claiming seeking suppresses chat (lines 670-672) is simply stale. Neither reset path obviously stops already-playing sounds/particles/projectiles from the pre-seek future; muting only prevents new ones, and close does not reset daytime/flashlight state either.
Why suspected: edit-mode state enabled later in the demo may survive a backward seek to before it was enabled (no replayed packet turns it off); future sounds may bleed over the seek point.
How to test: enable edit mode late in a demo, seek back before it and check editing indicators; seek back during loud combat and listen for orphaned sounds.

### [S5] Dispatch loops are not reentrancy-safe if a handler closes/opens/seeks the demo — Severity: Medium (suspected); Category: UAF/logic; Location: lines 547-558, 682-710, 748-759
Evidence: loops hold `e = &packets[index]` / iterate by index over `DemoPlaybackState.packets` across `dispatch_packet(e)`; a handler calling `demo_playback_close/open` would free/replace that array mid-loop (fast-replay would then read `packets[i]` from freed/new storage; update would increment the new demo's index). Cross-file grep found no packet handler calling close/open/seek today (only hud.c/network.c main paths), and StateData's handler only saves a snapshot, so this is latent, not live.
How to test: audit handlers reachable from packets[] for disconnect/menu transitions (e.g. a crafted demo containing a disconnect/kick packet id); fuzz a demo with every packet id and watch for state corruption.

### [S6] Open destroys prior state before validating the new file; no recording guard — Severity: Low (suspected); Category: logic/UX; Location: lines 393-419, 500-502
Evidence: `demo_playback_close()` runs first (zeroing network globals, resetting teamplay/edit/VR); if fopen/header validation then fails, the previous demo/world state is already gone. Nothing in this file stops an active recording or refuses playback while `CurrentDemo.fp` is open; mutual exclusion depends entirely on callers.
How to test: open a corrupt .demo from the browser while a demo is loaded/paused; check whether any UI path can open playback while connected/recording.

### [S7] Recording format/clock limits: >64KiB packet kills recording; float timestamps — Severity: Low (suspected); Category: format/portability; Location: lines 179-192, 258-259; demo.h:24 `float start_time`
Evidence: any packet with `dataLength > USHRT_MAX` stops the whole recording (log only); timestamps are native-endian float/uint16 written raw (lines 187-188) and read raw (439-442), and `window_time()` itself returns float (window.h:172), so after ~24h uptime float spacing is ~7.8ms and recorded timestamps quantize/coarsen; a non-monotonic window_time would produce decreasing ts that playback rejects wholesale (line 443).
How to test: check maximum ENet packet size the servers actually send (MapChunk); play a demo recorded on a big-endian host; record after long client uptime and inspect timestamp granularity.

### [S8] Snapshot saved before map-load validation; crafted packets fully trusted — Severity: Medium (suspected); Category: untrusted input; Location: lines 578-611, 361-365; network.c:627-628
Evidence: network.c calls `demo_playback_save_initial_map(decompressed, ...)` before `map_vxl_load` success is known, and this file stores the bytes unchecked (also `malloc(size)`/`memcpy` with no data/size validation at lines 598-600 — size 0/NULL data is UB-adjacent). Playback dispatches arbitrary packet ids/payloads into the live network handlers with only len>=1 guaranteed; a shared .demo is therefore exactly as trusted as a malicious server.
How to test: demo whose StateData VXL fails to load, then backward seek (feeds F4); fuzz packet payloads per handler for length validation, since demo.c provides none beyond the id byte.

## Gameplay / physics / feel risks
- Seek/hitch bursts and unmuted catch-up: F5. At speed 8 normal update also fires all effects (only seeks mute), so fast-forward-by-speed is a wall of sped-up sounds versus muted scrubbing — inconsistent feel.
- Long backward/forward seeks replay synchronously in one frame (lines 682-710, 748-759): a seek across tens of thousands of packets, each potentially touching chunks/particles/teamplay, freezes the client with no progress indication; repeated scrubbing multiplies this (and F2's snapshot copies). Chunked/amortized replay or a loading indicator would help.
- State loss on seek: F3 (teamplay marks/config, possibly sky), F11 (seek into a map-load window breaks that map load entirely), F12 (bootstrap marks lost on the second demo opened), S3 (seek(0) before players/sky applied), S4 (edit mode/effects). These read to the player as "the demo forgot things after I scrubbed".
- Clock: F9 plus float `game_time()`/`current_time` accumulation (lines 334-339, 540-541) gives frame-time quantization on long demos/uptimes (S7); physics gated on `demo_is_frozen()` inherits the one-frame mismatch after seek-from-finished.
- No interpolation concerns in this file itself: packet timestamps are dispatched at frame granularity, so at low fps/speed 8 multiple movement packets collapse into one frame — inherent to the design, visible as judder when scrubbing slowly if timestamps quantize (S7).

## Suggestions (not bugs)
1. Binary-search midpoint `int mid = (lo + hi) / 2;` (line 770) -> `lo + (hi - lo) / 2`; same for capacity doublings (lines 53, 82, 590). Practically unreachable given F6 memory limits, but free to fix. Low effort/risk.
2. Serialize records explicitly little-endian (and consider a v2 header with packet count/duration/checksum) instead of raw float/uint16 fwrite/fread; fixes cross-endian demos and enables preallocation + F6 caps. Medium effort, needs compat read path for v1.
3. Replace insertion sort (lines 98-109, O(n^2) strcmp) with qsort and document/centralize list ownership (free helper); benefit only with very many demos. Low effort.
4. `demo_playback_set_speed`: clamp +/-Inf to 8/0.25 instead of ignoring (line 809 `isfinite` rejects them); make `demo_playback_resume` a no-op if not paused so it cannot discard frame dt by resetting `last_real_time` (line 798) if a caller ever polls it. Low effort.
5. Log snapshot-save failures (lines 593, 599) and validate `data && size` in `demo_playback_save_initial_map`; cap total snapshot memory and share identical VXL bytes. Low-medium effort, makes F2/F4 diagnosable.
6. Sample `window_time()` once in `game_time()` (lines 335/337 call it twice, so the frozen value is not perfectly constant); store recorder start as double. Low effort.
7. Drop the redundant `extern void (*packets[256])(...)` at line 290 — network.h (already included, network.h:104) declares it; a duplicate declaration can silently diverge. Also remove the stale duplicate comment blocks at lines 570-577. Low effort.
8. In `create_demo_file`, the file_exists-then-fopen sequence (lines 151-158) is a TOCTOU race: two processes in the same second can still truncate each other despite the comment's intent; use `fopen(..., "wbx")` where available and retry on EEXIST. Low effort.
9. Initialise `teamplay_cursor` in `demo_fast_replay_to` to the from-index packet's timestamp instead of 0 (line 679): currently harmless only because `demo_reset_world` just cleared all pings/marks/overlay (teamplay.c:89-103,152-166), so the huge first tick for later maps lands on empty state; any future teamplay state that survives reset would be instantly expired. Low effort.

## Cross-file checks
- demo.h:22-25, 46-84 — `struct Demo{FILE* fp; float start_time}`, packet/snapshot/playback struct layouts and field types; confirmed snapshot `packet_index` is the StateData index (basis for F3) and entry size for F6.
- demo.h:88-136 — seeking/muting contract and public API surface.
- hud.c:5192-5196, 5852, 5896-5904, 9210-9228, 9267 — seek/pause/speed callers, scrub seek, demo list caller (notes allocation-failure handling) and open caller; no handler-side close/open found (S5/S6).
- network.c:84, 181, 358-647 (grep hits), 627-628, 647, 787, 836-857, 2200-2206, 2280-2611, 2638, 2817-2878 — packets table, seeking/muting checks in handlers, snapshot save before map load (S8), record start/stop/register/initial-state call sites, update caller, handler registration; verification pass additionally checked network.c:181 (MapChunk transfer guard), 227+ (chat handler has no seeking suppression, S4), 591/595 (StateData transfer_end/decompress gating, F11/F12), 824-875 (MapStart resets + transfer setup, F11/F12), 2831-2833 (teamplay map_loading flag, F12).
- network.h:104-113, 160, 280, 300, 395 — packets extern (Sug.7), network globals, packet ids used by bootstrap/fast-replay.
- teamplay.h:14, 32-65; teamplay.c:89-103, 144-185, 263-271 — TEAMPLAY_PACKET_ID, reset_map vs reset_connection semantics, tick finite/dt guard and ping/mark expiry, receive negotiated/demo-playing guard, record_initial config packet (F3/S2, Sug.9).
- daytime_weather.c:150-157 — record_initial no-op conditions (S2).
- file.c:78-111, 152-160; file.h:31-34 — file_dir_list full body: callbacks only on non-negative-return paths, -1 only before any callback (disproves S1 leak); file_exists.
- window.h:172; window.c:457, 1019 — `window_time()` returns float (S7).
- common.h:114-122 — ks_mkdir wrapper; map.h:70 / map.c:1077 — map_vxl_load signature only, failure atomicity not verified (F4/S8); player.h:245, edit_mode.h:18 — reset functions referenced by reset paths (S4).

## Coverage statement
Read in full: lines 1-813 of src/demo.c (813 lines, 32527 bytes) from numbered output; every block above was checked. Cross-file verification was limited to the grep snippets listed under Cross-file checks — no other file was read whole, so handler-internal behaviour (map_vxl_load failure atomicity, packet-size maxima, ExtInfo ordering) could not be verified and is labelled suspected where relevant. Windows and Android code paths were audited statically only, not compiled or run; no runtime testing, fuzzing, or demo-file fixtures were executed.

## Verification pass 1
- Source lines re-read: 813; findings checked: 18 (F1-F10, S1-S8); corrections: (1) S1 partial-list leak disproved by file.c:78-111 and removed, leaving only the truncation suspicion; (2) S4 chat uncertainty resolved (chat handler has no seeking suppression; fast-replay comment is stale) and finding narrowed to edit mode/live effects; (3) F9 timing wording corrected (replay handlers see consistent pre-seek frozen state; mismatch is after seek returns until next update); (4) missed F11 added; (5) missed F12 added; (6) header verdict, coverage-table IDs, gameplay bullet, cross-file/coverage-statement lines updated for consistency, Sug.9 (fast-replay teamplay_cursor initialisation) added.
- False positives removed/downgraded: S1 leak claim removed (finding narrowed/downgraded, not deleted); no confirmed F finding was a false positive — all F1-F10 line numbers, evidence, reachability and severities re-verified against source.
- Missed findings added: F11 (backward seek into map-load window skips MapStart, map never loads, Medium), F12 (stale network_map_transfer_end/cached across open/close, Low).
- Coverage fixes: none needed — table already tiles 1-813 contiguously with correct block ranges; only finding IDs in rows updated.
- Remaining unverified: handler-internal behaviour beyond the grepped ranges (map_vxl_load failure atomicity for F4, packet-size maxima for S7, ExtInfo/Sky ordering for S2/S3, edit-mode clearing inside player_init/StateData for S4, reentrancy for S5); Windows/Android paths static only; no runtime testing.
