# Audit: src/smoke_ext.h

- Lines/bytes: 208 lines, 7619 bytes.
- Role: Declaration-only header for the server-to-client "smoke" protocol extension (extension 0x3F, packet 0x7F, version 3). It defines the wire sub-packet IDs (smoke, clear, horde path, turrets, turret shot, core, store, boss full/move/damage), the plain-data structs the parser fills (smoke, path, turret, store, boss + pieces), and the accessor/update/render API consumed by network, main, HUD, player, grenade and the smoke_ext_* implementation files. No inline code, no wire-packed structs, no allocation in this file.
- Overall risk verdict: **Low direct risk, Low contract risk (verification pass 1 downgraded the original Medium).** There is no executable code here to crash; parser count caps are present, getters compact active entries and return NULL only out of range, reset clears store/negotiated, and several raw-field ranges are filtered or guarded in consumers. Remaining exposure is undocumented contracts — index/NULL/lifetime rules for count/get pairs, dt/pointer preconditions, some raw `uint8_t` ranges — plus the double-aging naming trap (F1). No live crash was verified.

## Block-by-block coverage

| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-9 | Module comment | Documents channel, sub-packets 0-9, licence | OK; boss/store version introduction unstated (S9) |
| 10-21 | Include guard, includes, `SMOKE_EXT_ID`/`SMOKE_PACKET_ID`/`SMOKE_IMPLEMENTED_VERSION` | Guard + stdbool/stddef/stdint; protocol IDs, version 3, note path=v2, turrets=v3 | OK; no `extern "C"` (Sugg. 1) |
| 22-36 | `SMOKE_MAX`, `SMOKE_PATH_MAX`, `SMOKE_SUB_*` 0-9 | Capacity constants and sub-packet IDs | OK; no turret/path-count/shot-queue caps (S4) |
| 37-44 | `enum smoke_style` | Cloud/column/ground/blast/spray 0-4 | Enum exists but field at line 51 is not this type (S2) |
| 45-58 | `struct smoke` | One drawn smoke: id, style, float pos, radius, RGBA, lifetime/fade, hiss flag | Axes/units of x/y/z unstated; NaN pos representable (S3) |
| 59-70 | `struct smoke_path` | Path polyline, up to 255 int16 points, first absolute + byte deltas on wire | `point_count` is signed `int` vs 255 cap (S8); delta overflow (S3) |
| 71-85 | `struct smoke_turret` | Turret id/level, wire column, locked, packed yaw/pitch | Pack ranges ambiguous (S5); level/id ranges comment-only (S2) |
| 86-96 | reset/generation/negotiated/receive declarations | Connection lifecycle + packet entry point; "whole packet parsed before applied, bad packet dropped, never disconnect" | F3, S9, S1 |
| 97-108 | `smoke_ext_update`, `smoke_ext_render`, smoke/path count+get | Age smokes; age+emit particles; iterate smokes/paths | F1 (both age), F2 (get contract) |
| 109-121 | Turret count+get, `smoke_ext_shot_pop`, `smoke_ext_core` | Replace-semantics turret list, shot queue pop, core cell query | F2, F3 |
| 122-152 | `struct smoke_store` (+pair/price), `smoke_ext_store` | Purse, wave/phase, core HP, loadout, owned/price lists capped at 64, core cell | Phase/index ranges comment-only (S2); core signedness (S6) |
| 153-164 | `struct smoke_boss_piece` | Variant/part/alive + three float bearing angles with pack formulas | Variant/part ranges comment-only (S2) |
| 165-184 | `SMOKE_BOSS_MAX/PIECES_MAX`, `struct smoke_boss`, boss count+get | Up to 8 balls, 64 pieces each, float pos/yaw/omega, hp, chase/fury | F2; hp>hp_max / hp_max=0 representable (S2) |
| 185-193 | `smoke_ext_boss_update`, `smoke_ext_boss_render` | Ease centres, roll orientation per physics step; draw pieces in world pass | dt precondition unstated (F3) |
| 194-208 | `smoke_ext_turrets_update/reset/render`, `#endif` | Age heads/drain shots/fire tracers; forget pillars/shells; draw turrets | Reset scope vs `reset_connection` unstated (S1) |

## Confirmed bugs

### [F1] Both `smoke_ext_update` and `smoke_ext_render` age the smokes — double-aging trap — Severity: Low; Category: API contract / gameplay timing; Location: lines 98-103
Evidence:
```c
/* Ages every smoke. A renderer reads the state between calls. */
void smoke_ext_update(float dt);
/* Ages the smokes, then emits their particles: cloud puffs and path
   crumbs. Call once per physics step. */
void smoke_ext_render(float dt);
```
Why wrong: The natural reading of the names — call `*_update(dt)` in the physics step and `*_render(dt)` when drawing, exactly the pattern used by the boss/turret pairs in this same header (lines 188/193, 197/206, where render does not age) — ages every smoke twice per step. Nothing in the header says "call one or the other, not both", and `smoke_ext_render` is not a render-pass function at all, unlike `smoke_ext_boss_render`/`smoke_ext_turrets_render` which explicitly say "Call in the world render pass". Cross-file check shows the current sole caller is safe (main.c:2974 calls only `smoke_ext_render(PHYSICS_STEP_TIME)`; smoke_ext_render.c:165 calls `smoke_ext_update(dt)` internally), so this is a latent trap, not a live bug — hence Low.
Trigger: Any refactor that adds a physics-step `smoke_ext_update(dt)` call alongside the existing render call, or moves `smoke_ext_render` into the draw pass (frame-rate-dependent aging/particle emission, e.g. 2.4x faster expiry at 144 Hz vs 60 Hz physics).
Effect: Smokes expire/fade at double rate, hiss/particle budgets desync from server durations; or refresh-rate-dependent smoke lifetimes.
Suggested fix: Rename to `smoke_ext_step(dt)` (age+emit) and either un-export `smoke_ext_update` or document in bold at both declarations: "ages; do not call both; not a draw-pass function".

### [F2] Count/get pairs have no stated index, NULL, `active`, or lifetime contract — and a consumer dereferences unchecked — Severity: Low (downgraded in verification: implementation makes current callers safe); Category: crash / API contract; Location: lines 105-113, 183-184
Evidence:
```c
int smoke_ext_count(void);
const struct smoke* smoke_ext_get(int index);
...
int smoke_ext_turret_count(void);
const struct smoke_turret* smoke_ext_turret_get(int index);
```
Why wrong: The header never states (a) valid index range or what an out-of-range/negative index returns (NULL? clamped? UB?), (b) whether `count` counts only `active` entries and `get(i)` returns the i-th active entry compacted, or raw slots including inactive ones (all three of smoke/path/turret carry an `active` bool, lines 49/63/77, so both readings are plausible), or (c) how long the returned pointer stays valid (across `smoke_ext_receive`, `smoke_ext_update` expiry, `smoke_ext_reset_connection`?). Consumers already disagree about NULL-possibility: smoke_ext_render.c:82-83 and 207-208 null-check path results (`if(!p || p->point_count <= 0)`), while smoke_ext_turrets.c:279 dereferences without a check: `named[smoke_ext_turret_get(k)->id] = true;`. Verification: the implementation (smoke_ext.c:438-500) counts only active/live entries, compacts them, and returns NULL only for an out-of-range (incl. negative) index, so smoke_ext_turrets.c:279 is safe absent mutation between count and get, and the path checks are merely defensive — but a header reader cannot know which style is required. Same gap for `smoke_ext_store()` lifetime (line 152 states NULL-until-first-Store but not that the pointer is to static storage whose contents change on receive/reset; hud.c holds it at 2616/2787/4881/5110).
Trigger: A caller uses an out-of-range/negative index expecting clamping, mutates state between count and get, or caches a `get`/`store` pointer across a packet receive or reconnect expecting the contents to stay frozen. (A hole/inactive slot does NOT trigger NULL: entries are compacted, per verification above.)
Effect: Latent null deref for a future caller who guesses the contract wrong, or rendering stale/replaced turret/smoke/store contents (wrong purse/prices shown). No current caller was verified to crash.
Suggested fix: Document once, e.g. "index must be in [0,count); returns NULL outside it; entries are compacted actives only; pointer valid until next receive/update/reset". Then make smoke_ext_turrets.c:279 follow it.

### [F3] Pointer/dt preconditions unstated for receive, shot_pop, core, and all update functions — Severity: Low; Category: robustness / contract; Location: lines 92-99, 103, 115-121, 188, 197
Evidence: `bool smoke_ext_receive(const uint8_t* data, size_t len);` with comment "data points at the sub byte" but no statement that `len` includes the sub byte, that `len>=1`, or whether `data==NULL` is tolerated; `bool smoke_ext_shot_pop(uint8_t* id);` / `bool smoke_ext_core(int16_t* x, int16_t* y, int16_t* z);` with no NULL-out-param rule (verification: the implementation actually tolerates NULL — smoke_ext.c:504 pops/discards, 513-515 report validity only); four `float dt` updaters (99/103/188/197) with no rule for `dt<=0`, NaN, or huge dt (tab-out hitch), though the smoke/boss/turret implementations guard `dt<=0` (smoke_ext.c:429, smoke_ext_boss.c:403, smoke_ext_turrets.c:332). Current callers are safe: network.c:2826 guards `if(len > 0 && data)`, main.c:2974-2976 passes constant `PHYSICS_STEP_TIME`, main.c:374 and smoke_ext_turrets.c:466 pass real out-params — so this is contract debt, not a live crash.
Trigger: A second dispatcher/test harness calling receive with `len==0`, a variable-dt caller after a hitch (`dt=5.0` ages all smokes out in one step; negative/zero dt is guarded in the implementations, but NaN dt slips past `dt<=0` and permanently poisons `seconds_left`, since NaN comparisons are false and the smoke would never expire).
Effect: OOB read of the sub byte if a future caller passes len==0 unchecked, a silently discarded shot/report-only core check if NULL is passed by accident, immortal (NaN dt) or instantly-vanishing (huge dt) smokes, boss orientation NaN.
Suggested fix: State preconditions in the comments and/or defensively `if(!data || len==0) return false;`, `if(!(dt>=0)) dt=0;` clamp (the `!(dt>=0)` form also catches NaN) in the implementation; document receive's return value (applied vs dropped vs unknown sub — currently undefined, and the sole caller ignores it, which is fine only because of the never-disconnect rule).

## Suspected issues / needs runtime test

### [S1] Reset scope unstated in header: does `smoke_ext_reset_connection` clear boss/core/shots? — Severity: Low (suspected, narrowed in verification); Category: stale state; Location: lines 87-90, 199-201
Evidence: `smoke_ext_reset_connection` has no doc comment at all. Verification partially disproves the original concern: smoke_ext.c:73-75 memsets smokes/paths/turrets and 86-87 memsets the store and clears negotiated, so the stale-store impact below does not occur via reset_connection; only boss/core/shot-queue clearing (lines 76-85, not inspected in the verification grep) remains unverified from the evidence gathered. Original reasoning: a separate `smoke_ext_turrets_reset` exists ("a reconnect or a new map leaves the old world behind"), implying reset_connection may *not* cover turret render state — and by extension maybe not store/boss/core either. Cross-file: network.c calls reset_connection at 2192/2318/2440/2621; turrets_reset has no external caller, only smoke_ext_turrets.c:329 behind a generation check (326-328), so turret staleness is handled via `smoke_ext_generation`. Whether store/boss/core get the same treatment is not visible from this header, and it matters: player.c:368 uses mere presence of `smoke_ext_store()` to stand down normal block spending, so a stale store after reconnecting to a non-TD server would silently disable block placement and show the old purse/wave; a stale core would draw the objective marker in the wrong map (main.c:374).
Test: Join TD server (receive Core/Boss/shots), disconnect, join vanilla server without restarting client; check no boss/core marker and no stale tracers. Store/negotiated clearing is already verified in code (above).

### [S2] Valid ranges for some raw byte fields exist only in comments — Severity: Low (suspected, narrowed in verification); Category: untrusted input; Location: lines 51, 78-79, 140, 142, 158-159, 176, 53
Evidence: `uint8_t style;` (not `enum smoke_style` despite lines 38-44), turret `id` "1..255", `level` "1..3", store `phase` "0..4" with no enum type at all, boss piece `variant` "0..8" / `part` "0..5", store pair/price `index` unbounded vs 64-item catalogue, `radius` can be 0, `core_hp` can exceed `core_max_hp` and `core_max_hp`/`hp_max` can be 0. The receive comment (lines 93-95) promises a bad packet "changes nothing and is dropped". Verification mitigates several fields: turret entries are filtered to id!=0 and level 1..3 (smoke_ext.c:208, invalid entries skipped rather than whole-packet drop), boss variant/part are guarded before model-table indexing (smoke_ext_boss.c:266, 281, 551), and hud.c:2638-2640 prints core_hp/core_max_hp without dividing. Unverified remainder: style, phase (via td_phase_name), store index, radius=0, and any hp/hp_max ratio consumer elsewhere. If one of those is passed through to a table index or division, it is an OOB/div-by-zero from a hostile or buggy server.
Test: Fuzz the unverified fields (style=255, phase=5, index=200, radius=0, core_max_hp=0, hp>hp_max) and confirm no visual change/OOB; level/variant/part are already filtered/guarded per above.

### [S3] Path delta reconstruction and smoke float position can overflow/NaN — Severity: Low (suspected); Category: numeric / untrusted input; Location: lines 52, 60-69
Evidence: Path points are `int16_t` reconstructed from an absolute first point plus byte deltas; 254 deltas of up to ±127 can walk ±32258 from the start, and verification shows accumulation is directly into the int16 fields (smoke_ext.c:184-186 `p.x[k] = p.x[k-1] + (int8_t)q[0]` etc.), so a start near ±32767 converts out of range (implementation-defined, typically wraps). Smoke `float x,y,z` has no stated units/axes/range; if the wire carries raw float bits, NaN/Inf positions are representable and NaN vertices in a particle batch can blank geometry on some GL drivers. Float sanity/wire format for smoke position was not verified; neither is specified in the header.
Test: Send path starting at (32760,0,0) with repeated +127 deltas; send smoke with NaN/1e30 coordinates; observe trail wrap/teleport and particle rendering.

### [S4] Capacity, duplicate-ID, and unknown-ID policies unstated — Severity: Low (suspected); Category: gameplay state; Location: lines 23-25, 110-117, 166, 181-184
Evidence: Caps exist for smokes (256), path points (255), bosses (8), store lists (64); verification adds: paths/turrets are id-slotted within SMOKE_MAX, duplicate smoke id replaces (`smokes[id] = s`, smoke_ext.c:140), and the TurretShot queue has a cap with drop-newest behaviour (`if(shot_count < SHOT_QUEUE_MAX)`, smoke_ext.c:233). Still unstated in the header: duplicate path/turret-in-list handling, Clear (sub 1) targeting one vs all, and BossMove/TurretShot naming an unknown id (turret shot consumer does skip unknown ids, smoke_ext_turrets.c:467-468).
Test: Send duplicate smoke id with different colour/opacity (stack or replace? double hiss?), shot for nonexistent turret, 300 TurretShots in one packet, BossMove before any BossFull.

### [S5] Turret yaw/pitch pack ranges ambiguous — Severity: Low (suspected); Category: visual/aim; Location: lines 83-84
Evidence: `yaw_pack; /* 128 steps around, 0 = wire +Y */` in a `uint8_t` — is the valid range 0-127 (half the byte unused) or 0-255 with denominator 128 (two full turns, cf. boss yaw "pack * tau / 128 - pi" at line 173 which needs the full byte)? `pitch_pack; /* 127 steps, -80 climb..+80 descent */` similarly does not give the formula or endpoint inclusivity. A factor-of-two or off-by-one here makes every turret head aim visibly wrong while tracers (server truth) go elsewhere.
Test: Place turret, force yaw_pack 0/64/128/192/255 and pitch_pack 0/63/127/255 from a test server; compare head orientation against shot direction. Then write the exact formulas into the comments like lines 161-163/173 do for the boss.

### [S6] Two representations of the core cell disagree in signedness/width — Severity: Low (suspected); Category: numeric; Location: lines 119-121 vs 147-148
Evidence: `smoke_ext_core(int16_t* x, int16_t* y, int16_t* z)` vs store `uint16_t core_x, core_y; uint8_t core_top_z, core_ground_z;` for what the store comment calls "the core's cell" (lines 123-125). Turret/path coordinates are int16, so the store's uint16 is the odd one out: a core at x>32767 or a negative wire coordinate sign-flips in one representation but not the other, and z is int16 in one, uint8 in the other. Practically maps are far smaller than 32767, hence Low/suspected.
Test: Confirm wire encoding of both subs in the parser/server and that conversions are value-preserving for the full map range; ideally unify on int16.

### [S7] Threading/reentrancy assumptions unstated — Severity: Low (suspected); Category: concurrency; Location: lines 92-99
Evidence: "A renderer reads the state between calls" (line 98) implies single-threaded interleaving of receive/update/render, but the header never says receive must not run on a network thread concurrently with getters/render. If it ever does, count/get iteration and the store pointer are torn-read hazards (count from new list, entries from old).
Test: Confirm network dispatch (network.c:2826) runs on the main thread; then state the assumption in the header.

### [S8] Count fields wider/signed-er than their arrays — Severity: Low (suspected, mitigated); Category: defence in depth; Location: lines 66, 143-146, 177
Evidence: `int point_count` vs 255 cap (negative representable; render code does check `<=0`), `uint8_t owned_count/price_count` vs 64-entry arrays, `uint8_t piece_count` vs 64 pieces. Cross-file check confirms the parser rejects over-cap counts (smoke_ext.c:163, 261, 264, 338), and consumers loop `k < count` trusting it (hud.c:2710/2719, smoke_ext_boss.c:264/549). Safe today iff the parser is the only writer; any future writer (test fixture, intro/outfit code, save-load) that sets a count without the cap turns consumer loops into OOB reads.
Test: None needed if parser-only writing is documented; otherwise clamp at consumption.

### [S9] Negotiation is a bare bool, so the negotiated version is thrown away — Severity: Low (suspected; downgraded from confirmed F4 in verification); Category: protocol / forward-compat; Location: lines 19-21, 87-90
Evidence:
```c
#define SMOKE_IMPLEMENTED_VERSION 3
void smoke_ext_set_negotiated(bool enabled);
bool smoke_ext_negotiated(void);
```
Why only suspected: The header notes feature gating by version ("server sends the path sub from v2 and the turret subs from v3", lines 19-20) and never states which version introduced store/boss subs, yet the API records only on/off. However verification disproves the original v2 trigger: network.c:1897-1900 enables smoke only when the offered version is >= SMOKE_IMPLEMENTED_VERSION, so a v2 negotiation sets negotiated=false rather than enabling turret/boss subs. Residual risk is narrower: a >3 peer's exact version is lost for logging/adaptation, sub introduction versions are undocumented, and whether `smoke_ext_receive` itself gates on negotiated was not verified — a hostile server sending subs without negotiation would be a receive-gating issue, which a version integer alone would not fix.
Test: Send smoke subs with no negotiation and after a v4 offer; confirm receive drops/accepts as intended, then note each sub's introducing version next to lines 27-36. Optional fix: `smoke_ext_set_negotiated_version(int)` (0 = not negotiated) if version-dependent behaviour is ever needed.

## Gameplay / physics / feel risks

- Double-aging / refresh-rate dependence if `smoke_ext_render` is ever called from the draw pass or alongside `smoke_ext_update` (F1) — smoke duration, fade and hiss would no longer match server intent.
- Turret head aim vs tracer mismatch if yaw/pitch pack interpretation is off (S5); boss roll/easing is dt-driven (line 188) with no stated clamp, so a physics hitch could snap/teleport balls (F3).
- Stale boss/core/shots after reconnect (S1 residual) would show wrong markers/tracers; stale-store block-spending impact was disproved in verification (reset memsets store).
- Duplicate-smoke stacking (S4) would double opacity/hiss; shot-queue overflow policy (S4) decides whether tracers silently vanish under heavy fire.
- No collision/physics simulation in this header: smokes/turrets/boss are explicitly drawn-only, server-owned (lines 46-47, 72-75), so no tunneling/AABB risk originates here. Grenade-vs-boss interaction lives in grenade.c (boss count/get at 122/128) and inherits F2's contract gap.

## Suggestions (not bugs)

1. Add `extern "C"` guards. Benefit: header becomes includable from any future C++ TU (all 11 current includers are .c, so no current breakage). Risk/effort: trivial, none.
2. `_Static_assert` the cap/count-type fits (`SMOKE_STORE_ITEMS<=255`, `SMOKE_BOSS_PIECES_MAX<=255`, `SMOKE_PATH_MAX<=255`) and that sub IDs are distinct/<256. Benefit: raising a cap past its count field fails at compile time instead of truncating on the wire. Effort: minutes.
3. Type the fields: `enum smoke_style style;` and a `enum smoke_phase` for line 140 (or keep uint8 but add `SMOKE_PHASE_*` constants). Benefit: switch exhaustiveness warnings in renderers/HUD. Risk: enum size is implementation-defined; only safe because these structs are not wire-packed — verify no `sizeof`/memcpy-to-wire use first.
4. Mark `smoke_ext_receive`, `smoke_ext_core`, `smoke_ext_store`, `smoke_ext_shot_pop` with a warn-unused-result attribute where available. Benefit: dropped-packet and no-core-yet cases can't be silently ignored by new callers. Risk: noise at the one intentional ignore site (network.c:2826) — cast to void there.
5. Document the F2/F3 contracts and S1 reset scope in one comment block at lines 86-96; rename `smoke_ext_render` to `smoke_ext_step` (keep a deprecated alias if needed). Benefit: removes the main traps found. Effort: comment-only half; rename touches main.c + smoke_ext_render.c.
6. Widen `smoke_ext_generation` to `unsigned long long`/uint64_t, or document wrap. Benefit: eliminates the theoretical 2^32-reset aliasing where a renderer keyed on generation (smoke_ext_render.c:167, smoke_ext_turrets.c:326) misses a reset. Effort: trivial; practical risk today is nil. Relatedly, consumers calling `smoke_ext_turret_count()` in every loop condition (smoke_ext_turrets.c:218/278/294/356/563) could cache it like grenade.c:122/boss.c:406 do — negligible cost, but it also snapshots a consistent count for the loop.

## Cross-file checks

One batched grep over `src/` (180 C/H files) for every exported symbol and the count fields; snippets consulted:
- smoke_ext.c:163 `if(count > SMOKE_PATH_MAX) return false;`, 261/264 store owned/price caps, 338 boss piece cap — why: verify S8 mitigation. Result: parser rejects over-cap counts.
- network.c:2826 receive call site (guarded `len>0 && data`, return ignored), 1900 `set_negotiated`, 2192/2318/2440/2621 `reset_connection` — why: F3/F4/S1 caller behaviour.
- main.c:2974-2976 physics-step calls, 515-516 render-pass calls, 374 `smoke_ext_core` — why: F1 (only render called, with constant dt), F3.
- smoke_ext_render.c:165 (`smoke_ext_update` inside render), 167-173 generation/negotiated checks, 81-83/206-208 path get null-checks — why: F1, F2, S1.
- smoke_ext_turrets.c:279 unchecked `smoke_ext_turret_get(k)->id`, 326-329 generation-triggered `turrets_reset`, 466 shot_pop loop — why: F2, S1.
- hud.c:2616/2710/2719/2787/4881/5110 store pointer + count loops; player.c:368 store-presence gate; grenade.c:122/128 and smoke_ext_boss.c:264/406/549 boss count/get/piece loops — why: F2 lifetime, S1 impact, S8.
- Includer list for `smoke_ext.h` (11 .c files, no C++): grenade, hud, main, network, player, smoke_ext, smoke_ext_boss, smoke_ext_render, smoke_ext_store, smoke_ext_turrets, td_server — why: Suggestion 1, and confirms td_server shares these definitions so wire constants stay in sync.
- Verification pass 1 additionally consulted getter/reset/negotiation/dt-guard and field-filter grep lines (smoke_ext.c:71-98, 140, 184-186, 208, 233, 428-521; network.c:1897-1900; smoke_ext_boss.c:266/281/403/551); S2/S3/S5/S9 residuals remain suspected as narrowed above.

## Coverage statement

Read all 208 lines (7619 bytes) of src/smoke_ext.h in full, numbered, in one pass; block table tiles lines 1-208 contiguously. Cross-file evidence is limited to the single batched grep described above (hit lines only, no whole other file read). Verification pass 1 verified getter OOB/NULL/compaction, turret level and boss variant/part filtering/guarding, store/negotiated reset clearing, shot-queue drop-newest, and dt<=0 guards. Still unverified: style/phase/index validation and smoke float sanity, boss/core/shot reset lines 76-85 of smoke_ext.c, receive's negotiated gating, turret pack formulas, and whether receive runs on the main thread — reported as suspected residuals with tests.

## Verification pass 1
- Source lines re-read: 208; findings checked: 12 (F1-F4, S1-S8); corrections: 9 — (1) overall verdict Medium->Low contract risk, (2) F2 severity Medium->Low with verified compaction/NULL semantics and corrected trigger/effect, (3) F3 four (not three) dt updaters, dt<=0 guards vs NaN slip, NULL-tolerant shot_pop/core, (4) F4 moved/downgraded to suspected S9, (5) S1 narrowed/downgraded Medium->Low (store/negotiated/turret/smoke/path reset verified), (6) S2 narrowed/downgraded Medium->Low (level filtered, variant/part guarded, no hp division in hud), (7) S3 path int16 accumulation confirmed in implementation, (8) S4 narrowed (duplicate smoke replaces, shot queue cap/drop-newest, unknown shot id skipped), (9) gameplay/cross-file/coverage statements updated for consistency; false positives removed/downgraded: F4 as a confirmed bug (v2 trigger disproved by network.c:1897-1900 version>=3 gate; retained as S9 residual), plus false sub-claims in F2 trigger (inactive-slot NULL), F3 (negative-dt resurrection, null write), S1 (stale store), S2 (level/variant/part OOB); missed findings added: none (NULL-discard semantics of shot_pop/core folded into F3; no new IDs — header re-scan found no other real bug beyond existing F1-F3/S1-S9 and suggestions, which were checked and retained); coverage fixes: none needed (table already tiles 1-208 contiguously; only F4->S9 references updated); remaining unverified: style/phase/store-index validation, smoke float wire sanity, smoke_ext.c:76-85 boss/core/shot reset lines, receive negotiated-gating, turret yaw/pitch pack formulas, main-thread assumption.
