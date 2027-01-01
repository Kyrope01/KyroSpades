# Audit: src/vr_presence_ext.c
- Lines/bytes: 140 lines, 5519 bytes. Role: receiver-side VR-presence extension: decodes other players' head/hand poses from an untrusted sub-packet, stores previous/newest pose per player (256 slots), and produces a one-interval-delayed interpolated `vr_frame` converted from AoS axes (x, y, z-down) to client world axes (x, up, z). No allocation, no GL, no file I/O.
- Overall risk verdict: Low–Medium. Memory safety is good (length/id bounds checked, fixed loops, quaternion renormalised), but packet offsets are unclamped, arrival-time interpolation snaps under jitter/bursts, and the required packet size disagrees with what the decoder reads, which could silently kill the feature depending on the sender.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1–3 | Includes | math, string, own header | OK |
| 4–10 | `struct net_pose` | flags + 3 part offsets + 3 quaternions, AoS axes | OK |
| 11–20 | Static state | `poses[VR_PRESENCE_PLAYERS]` {pose, prev, times, has}, `negotiated` | OK; S4 (threading) |
| 21–34 | Reset/negotiation accessors | reset connection/map/player; set/query negotiated | OK |
| 35–46 | `get_i16`, `normalize4` | LE i16 decode; quat normalise, zero→identity | F3; Suggestion 3 |
| 47–56 | `decode` | flags + 3×(3 offset i16 /512, 4 quat i16 /32767), normalise | F1, F3, S1 |
| 57–76 | `vr_presence_ext_receive` | gates (negotiated/force, subtype 0, length, id), fresh-gap logic, shift prev←pose | F1, F2, S1, S2, S3 |
| 77–88 | `clampf`, `blend_quat` | clamp; shortest-path nlerp | OK for finite input; S2 (NaN) |
| 89–102 | `rotate`, `to_world` | quat rotate v+2w(q×v)+2q×(q×v); (x,y,z↓)→(x,−z,y) | OK (det +1, formula correct) |
| 103–115 | `make_part` | basis f=rot(x̂), r=rot(ŷ), up=−to_world(rot(ẑ)); offset converted | OK given sender local axes x-fwd/y-right/z-down |
| 116–140 | `vr_presence_ext_frame` | expiry >1s, interval/t clamp, ease head always, hands only if flagged in both, build parts | F2, S2; feel risks below |

## Confirmed bugs
### [F1] Packet offsets accepted up to ±64 units per axis, unclamped — Severity: Medium; Category: untrusted input / visual griefing
- Location: lines 52, 63–67 (decode/receive); consumer adds offset to eye.
- Evidence: `out->off[part][i] = get_i16(b + 2 * i) / 512.0F;` — i16 range gives −64.0…+63.998 per axis; no clamp or plausibility check anywhere in the file.
- Why wrong: head/hand offsets from the sender's eye are room-scale (≲2–3 units); the wire range is ~30× larger and this client trusts it.
- Trigger: modified/buggy sender (relayed by server) sends hand offset (32767,32767,32767)/512.
- In-game/runtime effect: hand drawn ~110 units diagonally from the eye (cross-file: `player.c:2053 hand = eye + hp->offset`), detached arm/head model across the map/through walls, obscuring or signalling through geometry. Cosmetic only; rotation is bounded by normalisation.
- Suggested fix: clamp each offset component to a documented room-scale bound (e.g. ±3.0F) or reject the pose if any |component| exceeds it, in `decode` or `receive`.

### [F2] Arrival-time interpolation snaps on early/burst packets and step-holds on slow ones — Severity: Low; Category: interpolation jank
- Location: lines 70–75, 124–125.
- Evidence: `interval = clampf(time - prev_time, 1/120, 0.2); t = clampf((now - time)/interval, 0, 1);` and on receive `prev = old pose` unconditionally.
- Why wrong: interval is arrival-to-arrival, not sender period, and the new segment always starts exactly at the previous newest pose, discarding wherever the drawn pose currently was.
- Trigger: poses at 0/33 ms, next arrives early at 50 ms: at 50 ms drawn pose is mid prev→newest (t≈0.5), then receive resets prev=newest, t=0 — an instant snap of half an interval's motion. Burst case: two queued poses delivered same `now` after a backlog ease over the 1/120 s floor (≈4× too fast whip, then hold). Slow case: 0.33 s period clamps interval to 0.2 s — reaches newest early, freezes ~0.13 s, repeats.
- In-game/runtime effect: head/hand judder exactly under network jitter, the condition smoothing exists for; steady 20–30 Hz delivery is continuous and correct.
- Suggested fix: on receive, seed `prev` with the currently-drawn interpolated pose (evaluate frame at `now` before shifting), or use a small jitter buffer with sender-period estimation; keep the fresh-gap reset.

### [F3] `normalize4` tiny-length guard is unreachable for wire quaternions; degenerate quats amplified to full rotations — Severity: Low; Category: malformed input
- Location: lines 38–45, 53–54.
- Evidence: `if(l < 1e-6F) { identity }`, but components are i16/32767, so the smallest non-zero length is 1/32767 ≈ 3.05e-5 > 1e-6.
- Why wrong: only the exactly-zero quaternion gets the identity fallback; a near-zero/garbage quaternion (e.g. one LSB in x) is normalised into a full 180°-class rotation instead of being treated as absent/corrupt. Likewise an over-length quat (all ±1, length 2) is silently accepted.
- Trigger: sender sends flags with hand present but zeroed/garbage rotation bytes with a single nonzero LSB.
- In-game/runtime effect: hand/head snaps to an arbitrary orientation for that interval; not a crash (output always unit length).
- Suggested fix: sanity-window the pre-normalisation length, e.g. identity (or drop part) if `l < 0.5F || l > 1.5F`, since valid wire quats have length ≈1.

## Suspected issues / needs runtime test
### [S1] Required packet size (58) vs bytes actually decoded (45); 13 trailing bytes ignored — Severity: Medium (suspected); Category: wire-contract / silently dead feature
- Location: line 63 vs 48–55; header `VR_PRESENCE_POSE_BYTES 56`.
- Evidence: `if(len < 2 + VR_PRESENCE_POSE_BYTES) return;` requires len ≥ 58, but `decode(p + 2, …)` reads 1 + 3×14 = 43 bytes (packet indices 2–44); indices 45–57 are never read.
- Why suspected: if the sender emits exactly the decoded layout (45-byte packet), every pose is silently dropped and VR presence never appears; if the sender pads/reserves to 56 pose bytes (forward-compat), this is correct but undocumented in-file. No sender using `VR_PRESENCE_POSE_BYTES` exists in-tree (only header + this file), so the contract could not be verified here. Extra bytes beyond 58 are also accepted/ignored, so concatenated sub-packets in one buffer would lose all but the first.
- How to test: capture a real sender packet / check protocol spec for pose length and meaning of trailing 13 bytes; add a static assert or comment tying 56 to the layout.
- Suggested fix: align gate with spec (`2 + 43` if that is the format), or document the reserved bytes and assert `VR_PRESENCE_POSE_BYTES >= 43`.

### [S2] `frame` dereferences `out` unchecked; non-finite `now` yields NaN frame / never-expiring pose — Severity: Low (suspected); Category: API contract / NaN
- Location: lines 117–126, 58–75; `clampf` line 78 passes NaN through (both comparisons false).
- Evidence: receive checks `!data` but frame never checks `!out` before `out->flags = b->flags;`. If receive stored `time = NaN`, frame's `now - time > 1.0 || now < time` is false forever, `t` becomes NaN, and it returns true with NaN offsets/directions; `now = NaN` in frame does the same. `now = +Inf` receive hides the player until the next finite packet (self-recovers).
- Why suspected: sole in-tree caller passes `game_time()` and `&b->f` (player.c:1916); whether `game_time()` can be NaN/Inf (demo seek, clock step) was not verified. Finite monotonic time is fully safe, including double→float casts (differences bounded by the 1.0/0.5 checks).
- How to test: unit-call frame with NULL out and NaN now; check `game_time()` contract.
- Suggested fix: cheap guards `if(!out || !isfinite(now)) return false;` and likewise in receive.

### [S3] No sequence/order protection: reordered or duplicated poses ease backwards — Severity: Low (suspected); Category: transport assumption
- Location: lines 64–75 (id + pose only; no sequence field decoded — possibly in S1's trailing bytes).
- Evidence: any accepted packet becomes newest and previous newest becomes `prev`, regardless of sender order.
- Why suspected: harmless on a reliable ordered relay; on an unordered one, a late older pose causes a backwards ease then a forward snap (rubber-banding), and a duplicate re-eases the same segment. Transport guarantee not verified from this file.
- How to test: check whether the extension channel is ordered/reliable; if not, add/use a sequence byte.
- Suggested fix: drop poses whose sequence is not newer than the last accepted for that id.

### [S4] Unsynchronised static state if receive/frame run on different threads — Severity: Low (suspected); Category: data race
- Location: lines 15–20, all accessors.
- Evidence: plain static `poses`/`negotiated`, multi-field updates in receive (prev, times, pose, has) with no lock/atomic.
- Why suspected: callers are network.c:2817 (receive) and player.c:1916 (frame); threading model not verified — a single-threaded poll loop (typical here) makes this a non-issue, a network thread would allow torn pose/time reads.
- How to test: confirm both call sites run on the main thread.
- Suggested fix: none if single-threaded (document it); otherwise double-buffer per player.

## Gameplay / physics / feel risks
- F2 is the main feel risk (jitter snap/burst whip). Steady-rate behaviour, shortest-path nlerp, and time-based (not dt-based) `t` are frame-rate independent and correct.
- Freeze-then-pop by design: after the last pose, t reaches 1 within ≤0.2 s and the pose is held statue-still until the 1.0 s expiry (line 121), then ordinary animation resumes — up to ~0.8 s frozen head/hands if a sender stops without clearing flags. See Suggestion 1.
- Temporal flag mismatch: output flags are the newest pose's (line 126) while positions ease from prev, and a hand appearing/disappearing switches instantly at newest position (lines 129–136) while the head is still one interval behind — a one-interval pop for hands/tool-in-left. Easing from absent-hand garbage would be worse, so this is a tradeoff, not counted as a bug. See Suggestion 2.
- One-interval latency (≈33–50 ms at 20–30 Hz) applies to head/hand offsets but not to the eye/torso they attach to; inherent to the stated design.
- F1 (detached limbs) and S1 (feature possibly dead) are the gameplay-visible extremes. No physics/collision interaction in this file.

## Suggestions (not bugs)
1. Fade/blend back to ordinary animation between ~0.25 s and 1.0 s of silence instead of freeze-then-pop; benefit: tracking loss reads as a settle, not a statue. Effort: needs consumer support.
2. Align hand/tool flag transitions with the eased timeline (apply newest flags when t crosses ~0.5, or fade a newly-appeared hand in over one interval); benefit: removes one-interval pop. Risk: slight delay in genuine hand appearance.
3. Make `get_i16` sign-extension fully portable: `int v = p[0] | (p[1] << 8); return (float)(v >= 32768 ? v - 65536 : v);` — current `(int16_t)(uint16_t)` conversion is implementation-defined pre-C23 (works on all two's-complement targets). Also compute `bit` only for hand parts (line 129 currently yields RIGHT_HAND for the head, unused due to short-circuit) for clarity.
4. Add wire-format test vectors: identity quaternion → forward +x, right +z, up +y in world axes; a known yaw/pitch; min-length packet; absent-hand flags. Locks down the sender local-axis convention (x-forward/y-right/z-down), which this file assumes but cannot verify, and the S1 length contract.
5. Consider smootherstep on `t` to soften velocity discontinuities at segment boundaries; benefit: less robotic constant-velocity motion. Risk: non-uniform speed/lag feel — A/B test, nlerp itself is adequate at these rates. Hot-path cost is negligible either way (3 parts × 3 rotations per drawn player; no allocation).

## Cross-file checks
- `vr_presence_ext.h:22–27` — `VR_PRESENCE_PLAYERS 256` (so receive's `id >= 256` check is currently unreachable for a uint8 id — harmless), `VR_PRESENCE_POSE_BYTES 56` (S1), hand/body/tool flag bits; `:32–43` `vr_part`/`vr_frame` layout; `:45–57` prototypes, demo `force` rationale, `vr_frame_has_hand`.
- `network.c:2817` — sole receive caller: `vr_presence_ext_receive(data, len, game_time(), demo_is_playing())` (S2/S3 context). `network.c:1857` — `set_negotiated` at handshake (its pose wipe is correct for a new connection). Reset callers in network.c (687/737/811/835/1154/2190/2316/2438/2619) and demo.c (514/649) — map reset keeping `negotiated` is consistent.
- `player.c:1916` — sole frame caller, excludes local player and checks alive/`PLAYERS_MAX` before calling; `player.c:2050–2056, 2097–2100` — hand world pos = eye + offset, forward/up consumed (F1 effect).
- Grep for `VR_PRESENCE_POSE_BYTES`: only header + this file — no in-tree sender to resolve S1. Arithmetic checked: decoded 43 vs required 56 pose bytes; offset range ±64; min nonzero quat length 3.05e-5; `to_world` determinant +1 and identity basis (fwd +x, right +z, up +y) is a consistent right-handed triad.

## Coverage statement
- Read every line, 1–140 of 140 (5519 bytes), in one numbered pass; block table tiles 1–140 contiguously. One batched cross-file grep pass consulted only the snippets listed above; no other file was read in full.
- Could NOT verify: sender wire format/trailing 13 bytes and local-axis convention (no sender in tree), transport ordering/reliability, threading model of callers, `game_time()` finiteness/monotonicity, and head-offset consumption beyond the hand snippets. No runtime testing was performed; S1–S4 are labelled suspected for exactly these reasons.
