# Audit: src/damagenumbers.c
- Lines/bytes: 353 lines, 10598 bytes.
- Role: Floating combat-text indicators (max 32) for client-estimated weapon/grenade/smoke damage and for server Damage Markers (extension 0x20), including heal numbers. It merges rapid hits on one victim, drifts/fades them in `damagenumbers_update`, caches the 3D camera matrices, and projects/draws outlined text during the HUD pass. No heap allocation; all state is file-static.
- Overall risk verdict: Low overall for normal play, no OOB found (fixed array, validated server victim index, bounded `snprintf`). Two Medium bugs: F1, a reused slot can retain the previous indicator's `heal` flag so ordinary damage can be drawn as a green `+N` heal; and F5, a Damage Marker amount is a full int32, so a malicious/buggy server can trigger signed-overflow UB (`INT_MIN` negation, merged-total overflow). Remaining issues are GL state leakage, crit-presentation inconsistency on the server path, unbounded merge lifetime/drift, and missing validation of non-finite coordinates.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-18 | License header | GPL notice | OK |
| 19-33 | Includes | math/string/stdio, cglm, common/config/matrix/font/window/glx/player/own header | OK; no unused-include bug of consequence |
| 34-44 | Design comment + constants | Merge rationale; max 32, merge window 0.12s, crit at 100, font 14/20 | OK; constants drive F4 |
| 45-65 | `struct damage_indicator`, pool, `server_authoritative` | Per-indicator state; static pool of 32; authoritative-mode flag | F1 (heal field lifecycle) |
| 66-79 | Cached camera globals, `damagenumbers_frand` | Cached view/projection + valid flag; 15-bit `ms_rand()/32767` in [0,1] | OK (range verified cross-file); S4 |
| 80-92 | `damagenumbers_init`, `damagenumbers_clear` | Zero pool + invalidate camera; deactivate all if any active | S5 (init does not reset two globals) |
| 93-118 | `damagenumbers_find_recent`, `damagenumbers_alloc_slot` | First active same-victim slot with age<0.12; else first free, else smallest-fade eviction | F1 via merge caller; eviction policy in Suggestions |
| 119-128 | `damagenumbers_set_server_authoritative` | Sets flag; enabling clears estimate indicators | OK for enable; S3 for disable transition |
| 129-179 | `damagenumbers_add` (client estimate) | Blocked when authoritative/disabled/non-positive; merges or spawns at hit point +0.4y, crit goes straight up | F1, F4 |
| 180-221 | `damagenumbers_add_server` (Damage Markers) | Validates victim range/connected; negative=heal; merges only same heal/damage kind, deactivates opposite kind; spawns over victim eye+height+0.4 | F2, F4, F5, S3 |
| 222-252 | `damagenumbers_update` | Clears if disabled; ages/fades/moves active indicators; maintains any-active flag | S1 (caller-bounded dt; non-finite coords) |
| 253-284 | `damagenumbers_project`, `damagenumbers_capture_camera` | MVP = projection*view, w-check, NDC→window pixels; snapshots matrix globals | S1, S4, S6; MVP recomputed per indicator (Suggestions) |
| 285-353 | `damagenumbers_render` | Culls off-screen/low-alpha, formats `+N`/`N`, colour ramp green→yellow→red, crit pulse, 4-way outline + main text | F1, F3; buffer size safe |

## Confirmed bugs
### [F1] Client-estimate spawn/merge never clears `heal` — reused heal slot renders damage as a heal — Severity: Medium; Category: logic/state reuse
- Location: lines 136-152 (merge), 155-178 (spawn); contrast line 209.
- Evidence: spawn sets `slot->active/victim_id/damage/crit/x/y/z/age/pulse_time/vx/vy/vz/max_fade/fade` but nowhere `slot->heal = false;`. Server spawn does `slot->heal = heal;` (209). Expiry/clear only set `active = false` (90, 126, 202, 242), preserving `heal`. Merge path (136) also does not check `ind->heal`, unlike server merge (193 `ind->heal == heal`).
- Why wrong: every other field is overwritten on spawn; `heal` is the sole stale field. Render keys sign and colour off it: `snprintf(buf, ..., "%s%d", ind->heal ? "+" : "", ind->damage)` (313) and heal branch skips the damage colour ramp (324-325).
- Trigger/specific case: (a) a server heal indicator occupies a low slot and expires/is cleared; authoritative mode is then turned off (disconnect handlers call `damagenumbers_set_server_authoritative(false)`); the next client-estimated hit allocated that slot is drawn `+N` in heal-green, and if ≥100 it gets crit size but no red/pulse. (b) Authoritative mode drops while a heal is still within the 0.12s merge window: a client hit merges into the heal total instead of replacing it.
- In-game/runtime effect: wrong sign and colour for real damage — player reads a hit as healing; misleading feedback, no crash.
- Suggested fix: in `damagenumbers_add` spawn add `slot->heal = false;`; in merge require `ind && !ind->heal`, else deactivate the heal and fall through to spawn (mirror lines 201-204). Best: one shared spawn/merge helper used by both entry points so fields cannot drift apart again.

### [F2] Server-path crits drift sideways and do not restart pulse, unlike client-path crits — Severity: Low; Category: gameplay/feel inconsistency
- Location: lines 193-199 (server merge), 216-218 (server spawn); contrast 144-151 and 167-175.
- Evidence: server spawn unconditionally `slot->vx = (damagenumbers_frand() - 0.5F) * 1.2F; slot->vz = ...;` even when `slot->crit` (210). Server merge crossing into crit updates `crit/max_fade/fade` only. Client path explicitly zeroes `vx/vz`, sets `vy = 1.2F`, `pulse_time = 0` on crit crossing, with comment "stop horizontal drift, go straight up, and start the pulse animation fresh" (145-150).
- Why wrong: the authoritative path is the one used on Damage-Marker servers, so the intended crit presentation (straight-up, fresh pulse) silently does not happen there; pulse phase at crossing is whatever `sinf(pulse_time*10)` has reached.
- Trigger/specific case: server marker ≥100, or merged markers crossing 100 (e.g. 60+50 within 0.12s).
- In-game/runtime effect: crit numbers wander horizontally like normal hits; pulse may start mid-dim. Purely presentational.
- Suggested fix: apply the same crit branch in server spawn (zero `vx/vz` when crit) and the same was-crit transition block in server merge; or factor into the shared helper from F1.

### [F3] Render leaks GL colour (and font selection) to subsequent HUD drawing — Severity: Low; Category: GL/resource state not restored
- Location: lines 290, 344-351, function ends 353.
- Evidence: `font_select(FONT_FIXEDSYS);` before the loop (even if every indicator is then culled), then per drawn number `glColor4f(0,0,0,alpha)` / `glColor4f(nr,ng,nb,alpha)`; no restore of colour or font before return.
- Why wrong: caller draws damage numbers early in the 2D pass specifically so chat/scoreboard/other HUD layer on top (hud.c:3165-3167 snippet). Any later element that does not set its own colour inherits the last number's tint and alpha (alpha can be as low as just above the 0.02 cull). The one following branch seen in cross-file snippet defensively sets `glColor3f(1,1,1)` (hud.c:3170), which mitigates that branch only; other branches were not verified.
- Trigger/specific case: at least one number drawn (colour leak), or any active-but-culled number (font leak; current caller had already selected FONT_FIXEDSYS at hud.c:3156, so font impact today is likely nil).
- In-game/runtime effect: potentially tinted/faded HUD elements after the numbers; caller-dependent, hence Low.
- Suggested fix: `glColor4f(1.0F,1.0F,1.0F,1.0F);` before return (or save/restore current colour), and move `font_select` to first actual draw or restore previous font if an accessor exists.

### [F4] Merging resets fade/age with no total-lifetime cap and no position refresh — sustained hits float away indefinitely — Severity: Low; Category: gameplay/feel, stuck state
- Location: lines 137-152, 193-199 (merge), 238-249 (update); `age` is only "seconds since last (re)merge" (56).
- Evidence: every merge does `ind->age = 0; ind->fade = ind->max_fade;` and adds damage; position/velocity are not refreshed to the new hit point or victim position (except crit-crossing velocity). Update integrates constant `vy = 1.2` with no gravity/drag. There is no creation-time/total-age field.
- Why wrong: the design comment scopes merging to "a shotgun blast or an SMG burst" (36-38), but the mechanism has no bound: hits arriving at intervals <0.12s chain forever.
- Trigger/specific case: sustained automatic fire, damage-over-time markers, or repeated server markers every ≤0.11s on one victim for e.g. 10s: one number, damage total far beyond victim HP, risen ~12 units above the original hit point, horizontal drift up to ~6 units, victim long gone from under it.
- In-game/runtime effect: number detaches from the fight, colour saturates red, crit size/pulse persist; reads as a bug rather than cumulative feedback.
- Suggested fix: track total age since spawn and stop merging (spawn fresh) after e.g. 0.5-0.8s, and/or lerp indicator position toward latest hit/victim position on merge; optionally cap displayed total.

### [F5] Server amount is a full int32 — `INT_MIN` negation and merged-damage signed overflow are remotely triggerable — Severity: Medium; Category: untrusted input / signed-overflow UB
- Location: line 191 `int damage = heal ? -amount : amount;`, lines 138/194 `ind->damage += damage;` (promoted from former S2).
- Evidence: the marker handler decodes amount by packet length (network.c:324-332): UByte (len 2), signed int16 (len 3), signed int32 (len 5), then calls `damagenumbers_add_server(packet[0], amount)` (network.c:338) with no range clamp; the header contract (damagenumbers.h:37-41) states no amount range either.
- Why wrong: `-amount` is UB for `amount == INT_MIN`, and repeated merges can overflow `ind->damage`. Both are reachable from a malicious/buggy server, not just the API boundary.
- Trigger/specific case: len-5 marker for a connected victim with amount bytes `00 00 00 80` (INT_MIN) hits the UB negation directly (in practice wraps, rendering `+-2147483648`); or two len-5 markers of INT_MAX for one victim within the merge window (age stays 0 until the next update, so back-to-back packets suffice) overflow at line 194 (in practice wrapping to a negative, green, non-crit total). A heal of -2147483647 merged twice overflows the same way.
- In-game/runtime effect: signed-overflow UB (sanitizer abort; compiler-dependent), otherwise absurd/wrapped displayed totals. No OOB: victim index is validated and `snprintf` is bounded.
- Suggested fix: clamp amount to a sane range (e.g. ±100000) before negation in `add_server`, and use saturating addition / a displayed-total cap for merges at lines 138/194.

## Suspected issues / needs runtime test
### [S1] Non-finite spawn coordinates/camera are not rejected — NaN can reach `font_render` — Severity: Low (suspected)
- Location: lines 130, 184-213 (inputs), 258-277 (project), 303-310 (cull/alpha).
- Evidence: no `isfinite` check anywhere. NaN `x/y/z` in `damagenumbers_add`, or a NaN victim eye position in `add_server` (211-213), propagates: in project `out[3] <= 0.0001F` is false for NaN, `sx/sy` become NaN, off-screen comparisons (303-304) are all false, and alpha (computed from the finite fade) does not cull it, so `font_render(NaN, NaN, ...)` is reached each frame until fade expiry. The original dt half of this finding is removed: main.c:2986 `step = fmin(dt, PHYSICS_STEP_TIME)` and main.c:2989 `while(step > 0)` gate the update call at main.c:3000, so NaN/negative dt does not reach `damagenumbers_update` from its sole caller.
- Why suspected: known coordinate sources are normally finite/bounded (weapon hit point, grenade eye position, smoke s16/u8 coordinates); a NaN eye/camera would already indicate corruption elsewhere.
- How to test: unit-call `add(1, 10, NAN, 0, 0)` and `add_server` with a NaN eye position, then render under a captured camera; check font calls. Fix sketch: reject non-finite spawn coordinates; `if(!isfinite(out[3]) || out[3] <= 0.0001F) return false;` and finite-check `sx/sy`.

### [S3] `damagenumbers_add_server` is not gated on authoritative mode; disable transition keeps server numbers mergeable with estimates — Severity: Low (suspected)
- Location: lines 120-128, 184-186 (only setting/zero checked).
- Evidence: `add_server` never checks `server_authoritative`; `set_server_authoritative(false)` returns without clearing, while `set(true)` clears estimates. Negotiation sets the flag from extension support (network.c:1876-1878) and disconnect paths set it false (e.g. network.c:2193, 2319); some paths also `damagenumbers_clear()` (2233, 2630), others in snippet show only the flag reset.
- Why suspected: the handler itself (`read_PacketDamageMarker`, network.c:318-338) has no authoritative/negotiation gate, but packet dispatch/registration may still gate it (not verified), and clear may happen elsewhere in those disconnect functions.
- Trigger/test: send a Damage Marker from a server that did not negotiate the extension and see if numbers appear (visual spam, eviction of legitimate indicators, capped at 32); also disconnect mid-heal and immediately land an estimated hit (compounds F1). Fix sketch: `if(!server_authoritative) return;` in `add_server` if negotiation is the intended gate, and clear indicators on authoritative→false transitions.

### [S4] Cached camera has no frame stamp; capture is setting-gated while render trusts stale matrices/window size — Severity: Low (suspected)
- Location: lines 67-74, 259-276, 280-284; capture caller main.c:1212-1213 `if(settings.damage_numbers) damagenumbers_capture_camera();`.
- Evidence: `cached_valid` is cleared only by `damagenumbers_init`; project uses current `settings.window_width/height` (ints, config.h:46) with matrices captured earlier. If capture is skipped (setting off, menu/HUD-only frame, resize between capture and render) and render then runs with active indicators, projection uses a stale camera and/or mismatched aspect. Zero/negative window dimensions would mirror/collapse positions and defeat the cull margins; defaults are 800x600 (main.c:2575-2576) and startup drawable sync checks >0 (window.c:1267-1269), but `reshape` (main.c:1989-1993) assigns width/height unchecked.
- How to test: toggle damage numbers off/on across a camera move and a window resize while a number is active; render a HUD frame without a preceding capture. Fix sketch: stamp capture with frame counter + window size, invalidate in `damagenumbers_clear`, and have render skip if stamp is not current frame.

### [S5] `damagenumbers_init` resets pool/camera but not `indicators_any_active`/`server_authoritative`; merge paths trust the any-active invariant — Severity: Low (suspected/latent)
- Location: lines 81-84; merge returns at 152/199 without setting `indicators_any_active = true`.
- Evidence: init memsets indicators and clears `cached_valid` only. If init were ever re-run mid-session (current caller main.c:1984 appears to be one-time startup alongside other subsystem inits), a stale `server_authoritative = true` would suppress all client estimates until renegotiation/disconnect handling, and stale any-active is only self-healed by next update. Conversely, if any-active were ever false while an indicator is active, merge paths would keep it frozen/invisible because update/render early-return on the flag.
- How to test: call init after `set_server_authoritative(true)` with active indicators, then `damagenumbers_add` and render. Fix sketch: reset both globals in init; set `indicators_any_active = true` on merge as belt-and-braces.

### [S6] Projection culls only on w and screen margin — no near/far NDC-z check — Severity: Low (suspected)
- Location: lines 269-277, 303-305.
- Evidence: points with `w > 0.0001` but beyond the far plane, or in front of the near plane yet projecting inside the 64px margin, are drawn. Numbers also draw through walls (position is world-anchored, no occlusion test) — possibly intended for hit feedback, but combined with F4's long life it leaks a victim's recent position through geometry.
- How to test: spawn a number, walk it beyond far plane / put camera almost exactly at the indicator; check draw. Fix sketch: also reject `out[2]/out[3]` outside [-1,1] if far/near culling is desired; decide explicitly whether through-wall visibility is a feature and document it.

## Gameplay / physics / feel risks
- Wrong-sign heal rendering after slot reuse: F1 (most player-visible issue here).
- Malicious/buggy server marker amount can trigger signed-overflow UB / absurd totals: F5.
- Crit presentation differs between estimated and server-authoritative play: F2. Also note merged cumulative damage crossing 100 triggers "crit" size/pulse/colour even if no single hit was a crit — consistent with the merge design comment, but worth a design confirmation.
- Unbounded merge chaining, constant upward drift, no victim tracking: F4. Server numbers spawn over the victim's current eye+height+0.4 (211-213) but do not follow the victim thereafter; client numbers stay at first hit point. Fast-moving victims leave numbers behind within the 1.5-2.0s fade.
- Through-wall / far-plane visibility: S6.
- Fixed 14/20px font regardless of resolution or HUD scale: tiny at 4K, large at low res (see Suggestions). Colour ramp alone distinguishes low damage (green) from heals (green, `+` sign) — colour-vision accessibility risk.
- No physics/collision in this file; y-up convention is consistent with cross-file evidence (`eye.y + player_height(...)` for camera eye, camera.c:633; horizontal drift on vx/vz, rise on vy). Frame-rate dependence is limited: motion/fade are dt-integrated; merge window is time-based, though quantised by update step.

## Suggestions (not bugs)
- [G1] Factor spawn/merge into one helper shared by `damagenumbers_add`/`add_server` (single place sets every field incl. `heal`, crit velocity/pulse, fade). Benefit: prevents F1/F2 class drift. Risk/effort: low, small refactor; needs the F1/F2 cases as tests.
- [G2] Hoist MVP computation out of `damagenumbers_project` (currently a full mat4 multiply per indicator, up to 32/frame, line 263) and early-out in render when `!cached_valid` before `font_select`. Benefit: trivial hot-path saving, cleaner state. Risk: negligible.
- [G3] Scale font size with window height/HUD scale (clamped), and consider a distinct heal glyph/outline colour in addition to `+`. Benefit: readability across resolutions, accessibility. Risk: low; visual tuning needed.
- [G4] Eviction policy: when pool is full, prefer evicting non-crit, non-heal, lowest-damage indicators rather than purely smallest fade (103-118), since a fresh crit (fade 2.0) currently outlives older normal numbers regardless of importance. Benefit: important numbers survive 32-indicator spam (e.g. multi-victim grenade/smoke). Risk: low.
- [G5] Store capture frame id + window dimensions with cached matrices (supports S4 fix) and invalidate cache in `damagenumbers_clear`. Benefit: stale-camera class eliminated. Risk: low; needs a frame counter source.
- [G6] Add small unit tests for: heal-slot reuse (F1), server crit spawn/merge (F2), merge-window boundary at exactly 0.12s, pool eviction at 32, behind-camera projection, `amount` extremes (F5), NaN coordinates (S1). Benefit: locks in fixes. Risk/effort: low-medium depending on test harness availability (not assessed).

## Cross-file checks
- damagenumbers.h:28-57 — API contracts: estimate vs server amount (negative=heal), capture-once-per-frame requirement, render during HUD ortho pass. Used for F1/S2/S4 contract judgement.
- weapon.c:441-442 — client estimate caller, damage from `weapon_get_damage`, position is hit point. grenade.c:417-419 — estimate at victim eye position, gated on setting. smoke_ext.c:403-406 — estimate with synthetic victim id `0x100+id` (hence client `victim_id` must not be range-checked to players; coordinates' axis convention not verified, not charged to this file).
- network.c:318-338 — `read_PacketDamageMarker` length-checks then `damagenumbers_add_server(packet[0], amount)`; amount width by length is UByte (len 2), signed int16 (len 3), signed int32 (len 5, lines 330-332), so INT_MIN/INT_MAX reach F5; the handler itself has no authoritative gate (S3 dispatch still unverified). network.c:1876-1878 — authoritative flag set from extension negotiation. network.c:2193/2319/2441/2622 — set false on disconnect paths; network.c:842/2233/2630 and demo.c:653 — `damagenumbers_clear()` on map/session/demo-seek paths.
- main.c:1212-1213 — capture gated on setting (S4); main.c:1984 — init among startup subsystem inits (S5); main.c:2986-3000 — `step = fmin(dt, PHYSICS_STEP_TIME)` and update runs only inside `while(step > 0)`, so NaN/negative dt does not reach update (S1 narrowed to coordinates).
- hud.c:3156, 3165-3170 — FONT_FIXEDSYS already selected before render; render early in 2D pass; following team-select branch resets colour to white (F3 mitigation scope).
- main.c:104-106 + common.h:199 — `ms_rand()` returns `(seed>>16)&0x7FFF`, confirming frand range [0,1] (line 76 comment accurate).
- camera.c:633-634 and player.c:233-235 — `eye.y + player_height(...)` is the eye-height convention; confirms y-up and server spawn height basis. player.h:34 — `PLAYERS_MAX (PLAYER_ID_SERVER + 1)`; player.c:303 — `struct Player players[PLAYERS_MAX]`, so the victim range check matches the array size. config.h:46/152 — `window_width` and `damage_numbers` are `int` settings.
- flashlight_glare.c:117 — same NDC→window-width formula elsewhere, so projection convention is consistent with the codebase.

## Coverage statement
- Read: lines 1-353 of 353 (entire file, numbered output), every block in the table above. No lines skipped; table tiles 1-EOF contiguously.
- Cross-file: only the grep snippets listed above (one batched search); no other file was read in full.
- Could NOT verify: runtime behaviour (no build/run); Damage Marker packet dispatch/registration gating (S3); whether all HUD branches after hud.c:3167 reset GL colour/font; `PHYSICS_STEP_TIME` value (assumed positive); `player_height` non-crouch branch return; font_render anchoring/colour behaviour; reshape zero-size reachability; threading model for network vs render calls. Findings depending on these are labelled Suspected with tests.

## Verification pass 1
- Source lines re-read: 353; findings checked: 10 (F1-F4, S1-S6; plus G1-G6 suggestions); corrections: 4 — (1) S2 promoted to confirmed F5: network.c:330-332 decodes a signed int32 amount, so INT_MIN negation (line 191) and merged-total overflow (lines 138/194) are remotely triggerable, Medium; (2) S1 narrowed to non-finite coordinates: NaN/negative dt is caller-disproven (main.c:2986/2989/3000); (3) S3/S4 evidence updated: marker handler itself has no authoritative gate (network.c:318-338), window defaults/drawable check vs unchecked reshape; (4) header verdict, coverage-table finding IDs, gameplay/G6 references, cross-file checks and coverage statement updated (amount decode, step bound, players[PLAYERS_MAX] at player.c:303), removing stale unverified claims.
- false positives removed/downgraded: 1 partial — S1 NaN/negative-dt sub-claim removed; no whole finding removed, no severity downgrade (F1-F4 retained as confirmed, F1 Medium retained).
- missed findings added: none (F5 is a promotion, not a new finding); block-by-block re-scan found no additional in-file bug beyond F1-F5 and S1, S3-S6.
- coverage fixes: none needed — table already tiles 1-353 contiguously; only finding-ID references in rows 180-221 and 222-252 updated.
- remaining unverified: runtime behaviour; Damage Marker dispatch/registration gating (S3); HUD colour/font reset scope after hud.c:3167 (F3 effect); PHYSICS_STEP_TIME value; player_height other branch; font_render anchoring/NaN behaviour; reshape zero-size reachability (S4); threading model. Lead for another file's audit: smoke_ext.c:402-406 passes protocol-looking (x,y,z) coordinates to damagenumbers_add — axis conversion not charged to this file.
