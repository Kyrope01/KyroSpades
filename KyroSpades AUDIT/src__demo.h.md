# Audit: src/demo.h
- Lines/bytes: 136 lines, 5585 bytes. Role: public contract for aos_replay-compatible demo recording and preloaded in-memory playback (seeking, map snapshots, effect muting, demo-aware game clock) plus demo-file listing. Overall risk: **Low–Medium** — no memory-unsafe declaration by itself and the implementation (spot-checked) validates most inputs, but several header contracts are stale/unspecified and all state/owning pointers are publicly mutable, so correctness depends on callers following unwritten rules.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1–11 | File header comment | Design summary: preloaded packets, bootstrap end, seeking flag, VXL snapshot | F1 (stale vs 88–121) |
| 12–18 | `#pragma once`, includes | `stdbool/stddef/stdio`, `enet/enet.h` | OK; Suggestions |
| 19–25 | Recording banner, `struct Demo` | `FILE* fp; float start_time;` | F2 |
| 26–41 | `CurrentDemo`, recording prototypes | create/register/start/stop, protocol-version rewrite, initial-state write | F2, F3, S2 |
| 42–59 | Playback banner, `DemoPacketEntry`, `DemoMapSnapshot` | timestamp/length/data; map timestamp/index/data/size | S2; invariants undocumented |
| 60–86 | `struct DemoPlayback`, `DemoPlaybackState` | clock/speed/bootstrap, packet array, protocol, map array | F2 |
| 87–98 | `demo_seeking`, `demo_playback_open/close` | Backward-replay flag; open/close playback | F1, F2, F5, S3 |
| 99–115 | update/seek/fast-forward/pause/resume/toggle/set_speed | Per-frame dispatch and transport controls; speed clamp [0.25,8] | OK; Suggestions (seek bounds) |
| 116–127 | `demo_is_playing/is_seeking/mute_effects`, `game_time`, `demo_is_frozen` | Query/clock semantics | F1; Suggestions |
| 128–136 | `demo_list_files`, `demo_playback_save_initial_map` | Heap filename list; save VXL copy for backward seek | F1, F4, S3 |

## Confirmed bugs
### [F1] Stale/contradictory seeking and map-snapshot contracts — Severity: Medium; Category: documentation/integration; Location: lines 9–10, 78–83, 88–92, 119–121, 134–136
Evidence: line 9 `demo_seeking flag suppresses sound/particles/chat`; lines 90–91 `Effect-muting is handled separately by demo_mute_effects()`; lines 120–121 `still replay chat / join / leave`. Line 10/135 `Initial decompressed VXL snapshot` / `when the map is first decompressed` vs lines 78–80 `one per map load (StateData)`.
Why wrong: the top summary and `save_initial_map` name/comment describe the older single-snapshot/design; the detailed comments describe per-map snapshots and separate muting. Cross-check: `demo.c:602` appends `maps[map_count++]`, `demo.c:296` mutes on `demo_seeking || demo_muting`, sole snapshot caller is `network.c:627`.
Trigger/effect: a maintainer following lines 9–10/134–136 guards snapshot saving to the first map or checks `demo_seeking` for chat suppression → backward seek after a map change restores the wrong map, or chat is wrongly suppressed/duplicated.
Suggested fix: rewrite lines 9–10 to match 88–121; rename/document as `demo_playback_save_map_snapshot()` — "call on every StateData map decompression; copies data; no-op when inactive/seeking; duplicates handled internally" (keep old name as alias if needed).

### [F2] Mutable globals contradict read-only/invariant contracts — Severity: Low; Category: encapsulation/memory safety; Location: lines 22–27, 61–86, 88–92
Evidence: `extern struct Demo CurrentDemo;`, `extern struct DemoPlayback DemoPlaybackState;` (exposes owning `packets/maps`, counts, capacities, indices), `extern bool demo_seeking;` under `Read-only outside demo.c.`
Why wrong: nothing enforces read-only or invariants (`0<=current_packet_index<=packet_count`, counts<=capacities, speed clamp, `length>=1`, sorted timestamps). Cross-check: `CurrentDemo` and `demo_seeking` have no uses outside `demo.c` (16 and 9 hits, all internal; `demo_is_seeking()` already exists), while `hud.c` reads `DemoPlaybackState.current_time/duration/speed/paused/finished` directly (e.g. 1763–1803, 5193–5196).
Trigger/effect: any includer writing `packet_count`, `speed=NaN`, `CurrentDemo.fp` (double-`fclose`) or `demo_seeking` bypasses the defensive API and can cause OOB dispatch in update/seek or stuck muting. No such write was found in sampled hits — risk is latent.
Suggested fix: make `CurrentDemo`/`demo_seeking` file-static; expose `const struct DemoPlayback* demo_playback_state(void)` or field getters; keep the struct definition private if feasible.

### [F3] `create_demo_file()` exported with no ownership/registration contract — Severity: Low; Category: API/resource leak; Location: line 29
Evidence: `FILE* create_demo_file(void);` with no comment, unlike neighbouring prototypes.
Why wrong: header does not say who closes the `FILE*`, whether it registers into `CurrentDemo`, writes a header, or must be paired with `demo_start_record()`. Sole caller found is internal: `demo.c:258 CurrentDemo.fp = create_demo_file();`.
Trigger/effect: an external caller reasonably calls it to "start a demo" → orphan file/handle never recorded into, never version-rewritten (cf. lines 33–36), leaked until process exit; or double-close if caller also calls `demo_stop_record()`.
Suggested fix: remove from header (make static in `demo.c`); if it must stay, document ownership, header written, and that it does not activate recording.

### [F4] `demo_list_files()` failure/NULL semantics unspecified — Severity: Low; Category: contract/error handling; Location: lines 129–132
Evidence: `Returns the number of entries.` / `caller must free each string and the array` — no failure value, no `out!=NULL` precondition, no statement of `*out` on 0/failure.
Why wrong: cross-check `demo.c:70 *out = NULL;` dereferences `out` unchecked, and `hud.c:9226–9228` had to special-case "reported entries but allocation failed", i.e. return>0 with `*out==NULL` is a real state the header never mentions. Empty folder vs missing folder vs OOM are indistinguishable from the contract.
Trigger/effect: new caller loops `for i<count: use/free(out[i])` after OOM, or passes NULL → crash/leak.
Suggested fix: document "`out` must be non-NULL; on return `*out` is NULL iff count==0 or allocation failed (then count may be >0)…" — better, make failure return 0/-1 with `*out=NULL` always.

### [F5] Failed `demo_playback_open()` destructively closes current playback, undocumented — Severity: Low; Category: contract/state; Location: lines 94–98
Evidence: header only says `Open a .demo file and start playback. Returns false on error.` Implementation calls `demo_playback_close()` before `fopen(filename,"rb")` (`demo.c:393–396`); close frees packets and memsets playback state (`demo.c:511–517`).
Why wrong: a missing/corrupt file therefore destroys any demo already playing (and resets connection-adjacent state via close) even though the open failed; the header never states failure leaves no playback.
Trigger/effect: user selects a stale/corrupt entry from `demo_list_files()` while a demo is playing → current playback is lost and cannot be resumed, despite the `false` return.
Suggested fix: document "any current playback is closed first; on failure no demo is playing", or preferably attempt to open/validate the new file before closing the current playback.

## Suspected issues / needs runtime test
### [S2] 16-bit packet length cap and stop-on-oversize undocumented — Severity: Low; Category: format/edge case; Location: lines 30, 46–50
Evidence: `unsigned short length; /* total length including the packet-id byte */`, `data[0] is the packet type id` (implies length>=1, data non-NULL — unstated); `register_demo_packet()` itself has no header contract.
Why suspected: implementation behaviour is known — `demo.c:179–182` rejects null/empty/`>USHRT_MAX` packets, logs an error, and calls `demo_stop_record()` (recording terminates, packet is not merely dropped); load also rejects zero/non-finite/negative/non-monotonic timestamps (`demo.c:443`). What remains unverified is whether a legitimate server packet (e.g. a large MapChunk >65535 bytes) can reach this path in practice.
Test: feed `register_demo_packet` a 65536-byte packet (expect log + recording stop) and check large-map server sessions for packets over the cap.
Fix: document cap + termination behaviour in the header; the log/notify already exists in the implementation.

### [S3] NULL arguments to open/save-map not excluded — Severity: Low; Category: crash/contract; Location: lines 95, 136
Evidence: `bool demo_playback_open(const char* filename);`, `void demo_playback_save_initial_map(const void* data, size_t size);` — no preconditions.
Why suspected: `demo.c:393–396` goes straight to `fopen(filename,"rb")` with no NULL check in between, so NULL filename is UB/crash on many libcs; NULL/0-size map data behaviour was not verified. Current callers pass non-NULL (`hud.c:9267`, `network.c:627`).
Test: call both with NULL/0 in a debug build.
Fix: guard `if(!filename||!*filename) return false;` and document; same for data/size.



## Gameplay / physics / feel risks
Cross-ref only: F1 (wrong map/chat after backward seek if docs followed), F2 (direct `speed` field writes would bypass the [0.25,8] clamp), F5 (failed open loses current playback), and the float-epoch suggestion below (steppy timers after long uptime, upstream of this header). No physics, collision, dt or interpolation code exists in this header itself.

## Suggestions (not bugs)
- Fixed-width/format safety: use `uint16_t` for the on-disk length and `_Static_assert(sizeof(float)==4)`; recording writes native-endian float/ushort (`demo.c:187–189`), so demos are not portable to big-endian/exotic-`unsigned short` platforms. Low effort.
- Clarify line 7: packet lookup may be O(log n), but a backward seek replays O(packets) and map lookup is a linear scan (`demo.c:614–617`, small n) — avoid implying total seek is logarithmic.
- Document idempotence/error silence for `demo_start/stop_record`, `demo_playback_close`, pause/resume/toggle (all `void`); callers already rely on close/start being safe to repeat (`demo.c:256,394`).
- Reduce coupling: only a pointer to `ENetPacket` is needed at line 30 — forward-declare instead of including `enet/enet.h` in 12 translation units; add a classic include guard alongside `#pragma once`. `game_time()` (42 external call-site hits) arguably belongs in a window/clock header. No C++ includers exist in `src/`, so missing `extern "C"` is currently N/A.
- Consider `size_t`/`int32_t` explicitly for counts/indices (lines 56, 72–74, 82–83); overflow needs >2^31 packets/maps, unreachable before OOM, so this is clarity only.
- Float epoch precision is upstream, not introduced here: `window_time()` itself returns `float` (`window.h:172`), so `start_time`/`game_time()` being `float` matches it and changing only this header would not help; the half-ULP negative-first-packet argument does not apply since `start_time` is an exact copy of a returned float. If long-uptime stepping matters (float ULP 0.98ms at 4h, 7.8ms at 24h, 62.5ms at 7d), fix `window_time()`/`game_time()` to `double` together.
- State the finished-state truth table (resolved in implementation, ambiguous in header): `demo_is_playing()` is `active` including finished (`demo.c:294`), `demo_is_frozen()` is `active && (paused || finished)` (`demo.c:317–319`), `game_time()` stops while frozen (`demo.c:298–300,334–338`), and update syncs the clock then returns when finished (`demo.c:532–534`) — no runtime mismatch found.
- Document exact seek bounds (safe in implementation, unspecified in header): seek ignores non-finite targets and clamps to `[bootstrap_end_time, duration]`, not `[0,duration]` (`demo.c:726–733`); `demo_playback_fast_forward(s)` is `seek(current_time+s)` (`demo.c:780–782`), so negative values rewind and NaN/±Inf are ignored as non-finite seek targets.
- State struct invariants in comments: `length>=1`, `data!=NULL`, timestamps finite/non-decreasing, `bootstrap_end_time<=duration`, `current_packet_index` range.

## Cross-file checks
- `demo.c`: 54, 68–83 (list-files alloc/`*out=NULL`), 117, 120–123, 165–191 (header placeholder, packet validation/write), 199, 214–217 (version guard 3–4), 244–269 (initial state, start/stop), 280–296 (seeking/muting), 361–380, 393–396, 404–464 (load validation), 492–493, 511–534, 549–617 (snapshots), 636–639, 670–714, 722–764, 809–812 — to verify which header contracts the implementation actually enforces.
- `network.c`: 627 (snapshot caller), 2200, 2206, 2280, 2338–2457, 2569–2574, 2611, 2638 — recording/playback call sites and ordering.
- `hud.c`: 1763–1803, 5192–5196, 5847–5904, 9210–9228, 9267 — direct state reads, transport keys/scrub, list-files failure handling, open caller.
- `window.h`: 172 (`float window_time(void);`) — basis for the S1 correction.
- Tree scan: 182 source files, no `.cpp/.cc/.hpp`; 12 includers of `demo.h`. Float-ULP arithmetic computed for S1.

## Coverage statement
Read all of `src/demo.h`, lines 1–136 (136 lines, 5585 bytes), in one numbered pass; block table tiles 1–EOF with no gaps. Cross-file evidence is limited to the grep snippets listed above — full bodies of `demo.c`/`network.c`/`hud.c` were not read, so behaviours marked suspected (NULL map data, whether legitimate packets exceed the 16-bit length cap) could not be fully verified from this file alone. No runtime testing was performed.

## Verification pass 1
- Source lines re-read: 136; findings checked: 9 (F1–F4, S1–S5) plus suggestions and coverage table.
- Corrections: (1) S1 mechanism corrected — `window_time()` returns `float` (`window.h:172`), so demo.h float types match upstream and the negative-first-packet half-ULP claim does not apply; (2) S2 corrected — oversize/null/empty packets already log and stop recording (`demo.c:179–182`), not silent/unknown; (3) S4 resolved by implementation (`demo.c:294,317–319,532–534`), no finished-state mismatch; (4) S5 resolved/corrected — seek clamps to `[bootstrap_end_time,duration]`, fast-forward delegates to seek so negative rewinds and NaN/±Inf are ignored (`demo.c:726–733,780–782`); (5) `game_time()` 47 call sites corrected to 42 external call-site hits; (6) 181 source files corrected to 182.
- False positives removed/downgraded: S1 as a demo.h-introduced bug (removed from Suspected, kept as corrected upstream-float suggestion); S4 and S5 downgraded from Suspected to Suggestions with exact semantics. F1–F4 verified against header/impl citations and kept.
- Missed findings added: F5 (failed `demo_playback_open()` destructively closes current playback, undocumented).
- Coverage fixes: none to ranges — table already tiles 1–136 contiguously; only finding-ID references updated for S1/S4/S5 removal and F5 addition.
- Promoted: none. Remaining unverified: NULL/0-size `demo_playback_save_initial_map()` data behaviour; whether legitimate server packets exceed 65535 bytes; linear map-lookup line claim in Suggestions not re-grepped.
