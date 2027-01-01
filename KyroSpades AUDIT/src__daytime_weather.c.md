# Audit: src/daytime_weather.c
- Lines/bytes: 157 lines, 5667 bytes.
- Role: Client state machine for the Daytime and Weather extension (packet 0x73, Sky sub-packet): tracks negotiation and day/night, holds world drawing until the first Sky (bounded by a 3 s timeout), exposes a binary sunlight scale, parses/encodes Sky packets, triggers a full chunk remesh on baked-lighting paths when the sun flips, and writes initial state into demo recordings.
- Overall risk verdict: Low. Small, bounds-checked, no allocation; no memory-safety bug found in the file as configured. Confirmed: F1 (needless first-day remesh, Low), F2 (unthrottled server-driven remesh/log flips, Medium), F3 (stale baked shadows when shader world lighting is supported but the live shadow path is not, Low). Suspected: S1 (misleading Map Start documentation, Low), S5 (negotiation-reset remesh reconciliation, Low).

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-15 | Prologue, includes, `DAYTIME_WEATHER_SKY_TIMEOUT` | Documents extension, 3.0 s Sky-wait bound | OK; header wording vs. 44-49: S1 |
| 16-26 | `TIME_*` enum, static state | `negotiated`, `time_of_day`, `wait_started=-1`, `wait_timed_out` | OK |
| 27-35 | `read_u16`/`write_u16` | Little-endian, alignment-safe u16 access | OK |
| 36-49 | `daytime_weather_reset_connection`, `daytime_weather_reset_world` | Clear state; world reset keeps negotiation, forgets Time | S1, S5 |
| 50-62 | `daytime_weather_set_negotiated`, `daytime_weather_negotiated` | Set negotiation; clearing it also clears Time/wait | S5 |
| 63-90 | `daytime_weather_world_entered`, `daytime_weather_awaiting_sky` | Start wait clock; decide world hold, demo exemption, one-shot timeout log | OK; sole caller fires once per map transfer |
| 91-98 | `daytime_weather_is_night`, `daytime_weather_sunlight` | Night query; sunlight 0.0 night / 1.0 otherwise (incl. unknown) | OK; unknown==day is basis of F1 |
| 99-111 | `daytime_weather_parse_sky` | Validate sub-id and length, read Time, ignore Reserved/Weather | OK bounds; leniency noted in Suggestions |
| 112-124 | `daytime_weather_encode_sky` | Write whole 8-byte Sky packet if capacity suffices | OK with `SKY_BYTES=6`; fragile offsets, Suggestions |
| 125-148 | `daytime_weather_receive` | Gate on negotiation, parse, dedupe, flip state, remesh baked path, log | F1, F2, F3 |
| 149-157 | `daytime_weather_record_initial` | Encode current Sky into demo recording via callback | OK in the in-tree auto-record flow |

## Confirmed bugs
### [F1] First Sky saying "day" triggers a needless full chunk rebuild — Severity: Low; Category: performance / wasted work
- Location: lines 137-146 (with 92-98).
- Evidence: `int new_time = (time == DAYTIME_WEATHER_TIME_NIGHT) ? TIME_NIGHT : TIME_DAY; if(new_time == time_of_day) return;` … `if(!lighting_world_supported()) chunk_rebuild_all();` while `daytime_weather_sunlight()` returns `1.0F` for both `TIME_UNKNOWN` and `TIME_DAY`, and `is_night()` is 0 for both.
- Why wrong: The dedupe compares tri-state Time, not the visual state actually baked into vertices. `UNKNOWN -> DAY` (the common join case, and also Sky arriving after the 3 s timeout already drew the world as day) changes neither sunlight nor night, yet discards/rebuilds all chunks on the baked path.
- Trigger/specific case: Negotiated server, fallback (non-shader) lighting, first Sky has Time=720 (noon). Any chunks meshed during map load are invalidated and remeshed identically.
- In-game/runtime effect: Extra loading hitch / delayed world readiness on day servers in fallback lighting mode; no visual difference.
- Suggested fix: Rebuild only when night-ness flips: capture `int was_night = daytime_weather_is_night();` before assigning, then `if(was_night != daytime_weather_is_night() && !lighting_world_supported()) chunk_rebuild_all();`

### [F2] Alternating Sky packets cause unthrottled full-world remesh + log spam — Severity: Medium; Category: untrusted-input amplification / performance
- Location: lines 137-147.
- Evidence: Every state change runs `chunk_rebuild_all()` (baked path) and `log_info(...)`; the only filter is exact-duplicate suppression at 138-139. No cooldown, coalescing, or rate limit exists in this file.
- Why wrong: A 7-byte body packet (sub-id + 6 bytes) is amplified into a whole-world remesh. Cross-file, `chunk.c:1574-1576` shows `chunk_rebuild_all()` clears the chunk work queue and increments the generation, so repeated calls can perpetually invalidate in-flight meshing. `lighting.c:49-57` shows the codebase throttles baked rebuilds for gradual light changes; this path bypasses any such throttle.
- Trigger/specific case: Buggy/malicious negotiated server alternates Time 0 / 720 at, say, 20-60 packets/s on a client without shader world lighting.
- In-game/runtime effect: CPU saturation, terrain meshes never completing (holes/flicker), frame hitches, and one info log line per flip filling the log. A server is semi-trusted, which caps severity, but packet-rate amplification is real.
- Suggested fix: Debounce/coalesce: record the latest Time immediately (shader paths stay correct) but schedule the baked remesh at most e.g. 2-4 times/s, or ignore flips arriving <250 ms after the previous applied flip while keeping the newest pending state; rate-limit the log line similarly.

### [F3] Baked-shadow path misses the remesh when shader world lighting is supported but live shadows are not ready — Severity: Low; Category: stale baked lighting
- Location: lines 142-146.
- Evidence: Remesh condition is only `if(!lighting_world_supported())`. Cross-file, `shadow.c:210-215` makes `shadow_baked_enabled()` true when shadow quality/intensity are on and `(!shadow_ready || !lighting_world_supported())`; `chunk.c:1045-1047,1294-1296` bake shadows only when `snap->baked_shadows && sun > 0.0F`, so a day/night flip changes the meshing output in the `lighting_world_supported() && !shadow_ready` case. `hud.c:8222-8223` uses exactly the predicate `(!lighting_world_supported() || shadow_baked_enabled())` for baked-sunlight remeshes, and the automatic throttle in `lighting.c:51-61` also only rebuilds when `!lighting_world_supported()` (otherwise it just updates `last_baked_level`), so no other path covers this case.
- Why wrong: With world lighting supported but the live shadow map unavailable, baked sun/shadow darkening is in the vertices and depends on night-ness, yet `receive` requests no remesh on a flip.
- Trigger/specific case: Shadow quality/intensity enabled, forward world program supported, live shadow path not ready; server flips day<->night.
- In-game/runtime effect: Stale baked shadow darkening at night (or missing baked shadows by day) until some unrelated remesh. Visual only, configuration-specific.
- Suggested fix: Mirror the HUD predicate: rebuild when `!lighting_world_supported() || shadow_baked_enabled()` (needs the corresponding header/state accessor), subject to F1/F2 gating.

## Suspected issues / needs runtime test
### [S1] Header says Map Start forgets the Time, but no Map Start caller does so — Severity: Low (suspected); Category: documentation / protocol contract
- Location: lines 1-4 vs. 44-49; header `daytime_weather.h:29-33`.
- Evidence: File prologue and header (for `reset_connection`) say the Time survives Map Start, while the header comment for `reset_world` says "Map Start and demo seeks forget the Time" and line 45 calls the Time "per map". A full grep shows the only `reset_world` caller is demo seek (`demo.c:655`); the Map Start handler (`network.c:824-834`) resets other extensions but not this one, and `world_entered` (`main.c:3166-3178`, once per map transfer) only re-arms the wait clock, which `awaiting_sky` ignores while the Time is known (line 70).
- Why suspected: Runtime behaviour matches the prologue (night survives a map change; no renewed 3 s hold once known), so this is not a live night-loss bug. The risk is a future maintainer wiring `reset_world` into Map Start per the header comment, which would then clear night and re-hold the world.
- How to test: No runtime test needed for current behaviour; confirm the intended contract with the extension spec.
- Suggested fix: Make prologue/header/code comments agree that only demo seeks forget the Time; drop "per map" wording at line 45 / `demo.c:654`.

### [S5] Negotiation/state transitions do not reconcile baked lighting — Severity: Low (suspected); Category: state hygiene
- Location: lines 37-58, 138-141.
- Evidence: `set_negotiated(0)`, `reset_connection`, and `reset_world` clear night->unknown (sunlight 0->1) with no `chunk_rebuild_all()`; `set_negotiated(1)` neither clears a pre-existing Time nor arms/clears the wait clock. (Two sub-points in the original report are harmless and removed: a duplicate Sky not clearing `wait_started`, and a late Sky not clearing `wait_timed_out` — `awaiting_sky` short-circuits while the Time is known, and every reset/`world_entered` path clears the flag.)
- Why suspected: Most paths are masked by callers (five `reset_connection` teardown sites: `network.c:2184, 2310, 2432, 2613, 2837`; new-map remesh; demo-seek replay re-dispatching Sky). The exposed case is a mid-world second ExtInfo: the handler (`network.c:1823, 1888-1892`) has no once-only guard, so `set_negotiated(0)` while standing in a night-baked world would leave baked vertices dark while shader/fog sunlight reads day. Whether a conforming server ever re-sends ExtInfo is unverified, hence suspected.
- How to test: Send a second ExtInfo without the extension mid-game on the baked path at night; check terrain brightness vs. sky/fog.
- Suggested fix: Centralize transitions: any change of effective `is_night` (including via reset/negotiation) requests the same gated remesh as `receive`; a fresh `set_negotiated(1)` clears stale Time and wait state.

Also considered, not counted: all state is unsynchronized file-scope globals. Writes happen on packet dispatch (`network.c:1820`), but `lighting_sunlight_scale()` — which reads this state — is documented as called from chunk meshing workers as well as the render thread (`lighting.h:37-39`), unlike the atomic `sky_level` in `lighting.c:30-37`. An `int` read/write race is benign in practice on target platforms; a TSan run or confirming where the chunk sun-scale snapshot (`chunk.c:117`) is taken would settle whether it is real.

## Gameplay / physics / feel risks
No physics/collision/dt code. Feel risks are visual/loading only: up-to-3 s loading hold on world entry when a negotiated server omits Sky (by design, lines 81-88; re-armed per map transfer, but only bites while the Time is still unknown — see S1); binary sunlight with no transition (instant day/night flip, presumably per spec v1); remesh hitches F1/F2; stale baked shadows F3; night drawn as day after a Sky timeout.

## Suggestions (not bugs)
- Add `_Static_assert(DAYTIME_WEATHER_SKY_BYTES == 6, ...)` or derive offsets from the constant: `encode_sky` hard-codes `out[6]`, `out[7]` while `needed = 2 + DAYTIME_WEATHER_SKY_BYTES` (113-122). Correct today (`daytime_weather.h:20` defines 6, so cap check exactly covers writes), but shrinking the constant would silently write past `needed`/`cap`. Benefit: prevents a future buffer overflow; effort trivial.
- Log (rate-limited) a truncated Sky distinctly from unknown sub-packets: currently correct sub-id with short length is silently dropped (132-135), making server bugs hard to diagnose; rate-limit the unknown-sub-packet `log_debug` (133-134) at the same time, since it is currently per-packet.
- Document the deliberate leniency in `parse_sky`: trailing bytes accepted, Reserved/Weather ignored despite the v1-must-be-0 comment (106-107), any nonzero Time means day (matching `daytime_weather.h:21-25` forward-compat note). If strictness is ever wanted, reject nonzero Reserved/Weather only for negotiated version 1.
- Replace `negotiated` int + `wait_timed_out` bool mix with consistent `bool`, and name the wait state explicitly. Pure readability.
- `daytime_weather_awaiting_sky` mutates state and logs from a predicate called several times per frame (`main.c:679, 1217, 1761, 2952`, `hud.c:3105`); it is correctly one-shot for the log, but an explicit `tick` would make the side effect clearer. No perf concern: a few comparisons and at most two `window_time()` calls.
- Consider exposing the raw Time (minutes) instead of collapsing to day/night in `receive`, so a future version's dawn/dusk values do not need a state-machine rewrite. Speculative; only if the extension roadmap needs it.

## Cross-file checks
Batched greps over `src/` (assigned file excluded) for all `daytime_weather_*`/`DAYTIME_WEATHER_*` symbols (45 hits, complete — no cap), plus targeted checks of `window_time`, `shadow_baked_enabled`, `lighting_world_supported`, `chunk_rebuild_all`, `lighting_sunlight_scale`/`sun_scale`, demo recording/playback dispatch, and the Map Start handler.
- `daytime_weather.h:13-25` — packet id 0x73, version 1, sub-sky 0, `SKY_BYTES=6`, night=0, noon=720, nonzero=day. Verifies encode/parse sizes and F1 reasoning. `daytime_weather.h:29-67` — documented contracts; basis of S1.
- `network.c:1818-1820` — packet handler strips id, rejects `len<=0`, calls `receive`. `network.c:1888-1892` — negotiation from ExtInfo, version `>= 1` accepted, calls `set_negotiated` (no once-only guard; S5). `network.c:1940-1942` — client advertises version 1. `network.c:2184, 2310, 2432, 2613, 2837` — `reset_connection` on teardown paths. `network.c:824-834` — Map Start handler resets other extensions, not daytime (S1).
- `main.c:679, 1217, 1761, 2952`, `hud.c:3105` — `awaiting_sky` gates world/HUD/postproc; `main.c:1228` live shadow skipped at night; `main.c:3166-3178` — `world_entered` fires once per map transfer (guarded by `network_map_transfer_end`, cleared before the call, after a 0.5 s loading-screen delay), so the wait clock cannot be repeatedly restarted by this caller.
- Demo: recording is only auto-started before connecting (`network.c:2337-2340, 2449-2451`), all incoming packets are registered (`network.c:2569`) and initial state is written after the first recorded StateData (`network.c:2570-2574`, `demo.c:202-207, 244-250`), so a recording contains ExtInfo before the synthesized Sky and playback dispatch (`demo.c:361-364`) sets negotiation before `receive` sees it. `demo.c:655` — seek is the sole `reset_world` caller and keeps negotiation. `demo.c:184-189` — the recorder `fwrite`s synchronously, so the stack packet in `record_initial` does not dangle; a Sky arriving after StateData is captured by the normal packet recorder.
- `window.c:457, 1019`, `window.h:172` — `window_time()` returns `float` (not `double`) in both implementations; the SDL path is monotonic with a cached origin to preserve float precision (`window.c:1020-1025`). Long-uptime float quantization of the 3 s timeout is therefore inherent to the clock API and cannot hang the hold.
- `lighting.c:36-61` — sunlight scale (night-aware) and throttled baked rebuilds, gated on `!lighting_world_supported()` only (F2/F3). `map.c:69-72` fog uses sunlight.
- `shadow.c:210-215` — `shadow_baked_enabled()` true when quality/intensity on and `(!shadow_ready || !lighting_world_supported())`; `chunk.c:1045-1047, 1294-1296` bake shadows only when `sun > 0`; `hud.c:8222-8224` baked-sunlight remesh predicate (F3).
- `chunk.c:1574-1577` — `chunk_rebuild_all` clears queue, increments generation, resets bulk-pending count (F1/F2 amplification).

## Coverage statement
Read all 157 lines of `src/daytime_weather.c` in full (numbered output), plus the cross-file snippets listed above; the `daytime_weather_*` grep was complete (45 hits), so caller lists are exhaustive for this tree. Not verified: runtime reachability of `!shadow_ready` with world lighting supported (F3 configuration), whether a conforming server ever re-sends ExtInfo mid-world (S5), thread affinity of the chunk sun-scale snapshot, and any runtime behaviour — no runtime testing was performed. Memory safety within the file was verified by inspection: null/length checks in parse (101-104) before `read_u16`, capacity check in encode (115) against the verified `SKY_BYTES=6`, negative `len` handled, no allocation, no division, no GL state touched directly.

## Verification pass 1
- Source lines re-read: 157; findings checked: 8 (F1, F2, S1-S6); corrections: 7 — (1) S1 rewritten/downgraded (see below), (2) S2 removed, (3) S3 promoted to F3, (4) S4 removed, (5) S5 narrowed (harmless wait-field sub-points dropped, five reset_connection sites cited), (6) S6 removed, (7) header verdict, coverage-table IDs, gameplay, suggestions, cross-file checks and coverage statement updated to match (complete 45-hit caller grep replaces the previously capped grep; window_time is float, not double); false positives removed/downgraded: S2 removed (auto-record starts before connect, ExtInfo is recorded and replayed before the synthesized Sky, so playback negotiation is set), S4 removed (window_time returns float in both implementations, SDL path monotonic with cached origin, world_entered caller fires once per map transfer — no stuck-hold path), S6 removed (recorder fwrites synchronously; a post-StateData Sky is captured by the normal packet recorder), S1 downgraded Medium->Low and reframed as documentation-only (reset_world's only caller is demo seek; Map Start does not clear the Time); missed findings added: none; coverage fixes: none (table already tiled 1-157 contiguously; only verdict IDs in rows updated); remaining unverified: F3 shadow_ready runtime configuration, S5 second-ExtInfo legality, chunk snapshot thread affinity, no runtime testing.
