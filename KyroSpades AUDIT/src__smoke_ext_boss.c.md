# Audit: src/smoke_ext_boss.c
- Lines/bytes: 599 lines, 28687 bytes. Role: client-only rendering/animation for the smoke extension's boss balls: lazily loads zombie-part and tentacle kv6 models, eases each wire boss centre, accumulates roll orientation, spawns blood, draws tumbling body pieces, seeded straight/seeker tentacles, and an optional black xray silhouette pass. Overall risk: **Medium-Low** — no wire-format parsing or allocation here and most wire values are pre-bounded by the parser, but there are visual-state bugs (pointAt pole, xray state/self-occlusion), a possibly out-of-range `local_player_id` index, corner-quadrant culling (F9), a one-step shelf-replacement delay (F10), and several pop/desync issues. No confirmed memory-safety bug reachable with in-contract inputs was found.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-26 | Header, includes | Design summary; math/stdio/stdlib/string + game headers | OK |
| 27-67 | Constants, outfit/part name tables | Boss/tentacle/blood tuning; 9 outfits x 6 parts | OK |
| 68-82 | `boss_models`, `boss_models_load` | One-shot lazy load of 54 part models, path via snprintf(96) | F3, Sug2 |
| 83-128 | `boss_tentacles_load` | Loads 2 tinted tentacle copies, recolours voxels, recentres pivots on bbox, measures length | F3, S9 |
| 129-158 | Matrix helpers | Identity, Rodrigues axis rotation, multiply (alias-safe), mat-vec | OK; formula verified |
| 159-186 | `boss_anim`, `anims[SMOKE_BOSS_MAX]`, `boss_client` | Per-ball eased centre/orient/age/seek/blood/hp state; wire->client coords | F4, F5, S4 |
| 187-200 | `boss_blood_drop/gush` | Red jittered particle cubes, gush loop | F6, S5, Sug5 |
| 201-217 | `boss_seed_next`, `boss_tent_growth` | Xorshift32; sin growth window | S8 |
| 218-250 | `boss_tent_color`, `boss_draw_segment` | Fury colour flip; one oriented/scaled tentacle segment draw | F1, S7, S9 |
| 251-400 | `boss_tentacles_render` | Limb-length probe, straight seeded tentacles, 2 seeker tentacles aimed at local player | F1, F7, S1, S9 |
| 401-495 | `smoke_ext_boss_update` | Anim shelf alloc/reuse/sweep, easing, roll, seek swell, hurt gush, blood trail | F4-F8, F10, S1, S4-S6 |
| 496-530 | Xray GL state begin/end | Saves some GL state, blend ZERO/ZERO + depth GREATER, restores | F2, S3, Sug1 |
| 531-599 | `smoke_ext_boss_render` | Per-ball lookup/cull, piece passes (normal+xray), tentacles | F1, F3, F9, S3, S4 |

## Confirmed bugs
### [F1] pointAt pole: yaw undefined/fast-spinning near vertical, length guard does not detect it — Severity: Low; Category: gameplay/visual, math
- Location: 556-588 (also segment tangent 234-249, seeker 386-397).
- Evidence: `if(olen < 0.001f) continue; /* the roll stood it on a pole */` then `matrix_pointAt(matrix_model, ox, oy, oz);` Comment at 580-583 admits a bearing "straight up asks pointAt for trouble". Verified `matrix_pointAt` (matrix.c:92-104): yaw=`-atan2(dz,dx)`, pitch=`asin(dy)` — no look-at basis and no degenerate matrix at the pole (`atan2(0,0)` yields a fixed yaw in practice).
- Why wrong: `olen` is the length of a rotated unit bearing, ~1 at the pole too; it only catches a degenerate orientation matrix. Near +/-Y the horizontal component vanishes, so the atan2 yaw swings rapidly/flips ~180 degrees as a bearing crosses vertical, twisting the piece about its own bearing axis.
- Trigger: any piece whose rolled bearing crosses near-vertical (expected repeatedly while rolling); likewise a tentacle tangent or seeker direction near vertical (player directly above/below).
- Effect: piece/segment twist pop or fast spin for some frames; axis direction itself stays correct, so this is cosmetic, hence Low not Medium.
- Suggested fix: detect `fabsf(oy) > 0.999f` and hold/blend the previous frame's yaw (or nudge direction with a small x/z epsilon and renormalise), or build the frame from a stored per-piece tangent instead of pointAt. Apply same guard in `boss_draw_segment`.

### [F2] Xray pass saves/restores only part of the GL state it depends on — Severity: Low; Category: GL state
- Location: 505-529.
- Evidence: saves `GL_BLEND`, `GL_DEPTH_FUNC`, `GL_DEPTH_WRITEMASK`, `GL_BLEND_SRC/DST`; sets blend ZERO/ZERO, `GL_GREATER`, depth mask off. Never touches `GL_DEPTH_TEST` enable, blend equation, colour mask, alpha/stencil state.
- Why wrong: if depth test is disabled on entry, GREATER is inert and the pass paints the whole boss black over the visible pass; a non-default blend equation or colour mask likewise changes the "paint black" result. Restoring blend func even when blend was off is harmless.
- Trigger: any prior pass leaving depth test off / blend equation changed before `smoke_ext_boss_render` with `settings.boss_xray` on.
- Effect: solid black boss or wrong silhouette; state leaked to later passes is not the issue (saved subset is restored), wrong rendering within the pass is.
- Suggested fix: also save/set/restore `GL_DEPTH_TEST` (enable it), `glBlendEquation(GL_FUNC_ADD)`, and colour mask; or assert/document the entry-state contract at the call site.

### [F3] Model loads latch failure forever; no retry, no teardown — Severity: Low; Category: ignored errors / resource lifecycle
- Location: 70-82, 92-102.
- Evidence: `boss_models_tried = true;` before 54 `kv6_reload` calls whose return values are ignored; same pattern for tentacles, where failure of the second copy leaves `boss_tents_ok=false` permanently.
- Why wrong: a transient failure (assets not yet mounted/downloaded, folder swapped, first render before resource pack ready) disables pieces/tentacles for the process lifetime. There is also no deinit path in this file for the 56 kv6 models/display lists.
- Trigger: boss first rendered before TowerDefense assets are available, assets installed later.
- Effect: invisible/partial boss or permanently missing tentacles until restart; silent (no log).
- Suggested fix: only latch success per model (or retry on a timer / when asset generation changes); log failures once; add a reset/deinit that frees models if the engine recreates GL context.

### [F4] Tentacle/roll determinism claim defeated by local age and identity orientation — Severity: Low; Category: logic/desync
- Location: 202-204, 255-256 vs 420-435, 290, 350.
- Evidence: comments claim seeded pulses mean "every client grows the same tentacle at the same beat", but phase uses `a->age`, which starts at 0 when this client first sees the ball (`memset(a,0,...)`, `a->age += dt`), and `orient` starts at identity.
- Trigger: joining mid-fight, or a boss reappearing after being culled from the wire list.
- Effect: tentacle phase, seeker curl, fury blink offset and piece roll orientation differ between clients and pop on re-entry. Cosmetic only; no gameplay state reads it.
- Suggested fix: seed phase from a server/global clock if the wire provides one; otherwise correct the comment to "same shape, local beat". Roll desync is unavoidable without wire orientation.

### [F5] Accumulated roll matrix and age never renormalised — Severity: Low; Category: numerical drift
- Location: 435, 440-450; consumers 326-327, 560, 573-575.
- Evidence: `boss_mat_mul(a->orient, spin, a->orient);` every step with no re-orthonormalisation; `a->age += dt;` unbounded float.
- Why wrong: repeated float matrix multiplication drifts from orthonormal (scale/shear). Render normalises bearing direction (561-565) but embed offset and tentacle positions use the raw matrix, so radius/strand length drift. After many hours `age` float precision makes `fmodf(age/pulse+phase,1)` step coarsely.
- Trigger: very long-lived boss (hours of rolling at omega up to ~8 rad/s from wire byte/32); drift over tens of minutes is likely sub-visible, age float precision (ulp ~8ms at 24h) is the sooner symptom.
- Effect: eventually slight scale/shear of ball and tentacles; tentacle pulse jitter late in a session.
- Suggested fix: periodically Gram-Schmidt the rows/columns (e.g. every step is cheap for 8 balls) or store a quaternion and renormalise; wrap `age` modulo a large common period.

### [F6] Blood and seek use unsunk centre; visuals use sunk centre — Severity: Low; Category: visual consistency
- Location: 275, 577 (`a->y - BOSS_SINK`) vs 457-461, 475, 482-486 (`a->y`).
- Evidence: pieces/tentacles draw at `y-1.0`; blood spawns at `a->x,a->y,a->z`; seek range measured to unsunk centre while seeker aim (343-345) starts at sunk `basey`.
- Effect: blood pours/gushes ~1 block above the visual ball centre (near its top); seeker trigger range is offset by up to 1 block vertically from where tentacles emerge.
- Suggested fix: define `centre_y = a->y - BOSS_SINK` once and use it for blood, seek distance and aim (or document blood intentionally vents from the top).

### [F7] Tentacle identity/length pop when limbs die — Severity: Low; Category: gameplay/visual state
- Location: 263-273, 278-285.
- Evidence: `limb_len` is taken from the *first* live limb only; straight tentacles are chosen by `if((limb_count++ & 3) != 0) continue;` counting only currently-live limbs, while the seed uses piece index `pi`.
- Why wrong: when an earlier limb dies, every fourth-limb selection shifts to different pieces, and `strand = BOSS_RADIUS + limb_len` changes if the new first limb is a different part/model.
- Trigger: normal boss damage killing limb pieces.
- Effect: tentacles abruptly vanish/appear on other limbs and all tentacles change length in one frame, unrelated to their growth pulse.
- Suggested fix: select tentacles by stable piece index (`pi & 3`) rather than live ordinal, and use a fixed/max limb length per boss instead of first-live.

### [F8] Centre easing is frame-rate dependent and lags the authoritative position — Severity: Low; Category: physics/feel
- Location: 430-434.
- Evidence: `ease = min(dt*BOSS_FOLLOW, 1)` applied as lerp factor. Per-second retention is `(1-12dt)^(1/dt)`: ~2.2e-7 at 30Hz vs ~3.2e-6 at 120Hz; at dt>=1/12s it snaps instantly.
- Mitigation: cross-file check shows the caller passes a fixed `PHYSICS_STEP_TIME` (main.c:2976), so in current integration dt is constant; the formula is still wrong if step rate changes, and there is no teleport snap for a same-id boss reappearing far away (it glides across the map trailing blood).
- Effect: visual centre trails wire/hit position by roughly speed/12 blocks; speed-dependent hit feedback mismatch.
- Suggested fix: `ease = 1 - expf(-BOSS_FOLLOW*dt)`; snap if distance exceeds a threshold (e.g. >8 blocks) instead of easing.

### [F9] `map_object_visible` is a sentinel check, not culling: boss at x<=0,z<=0 corner quadrant is culled whole — Severity: Low; Category: culling/logic (promoted from former S2)
- Location: 542 (also blood gates 475, 482).
- Evidence: verified definition map.c:119-121: `return !(x <= 0.0F && z <= 0.0F);` — no frustum, occlusion, or radius test. It is the objective-sentinel idiom (0,0 = unset) reused here.
- Why wrong: it does not defeat the xray generally (former S2 premise disproved), but a boss whose eased centre reaches the valid corner x=0,z=0, or the quadrant x<=0,z<=0 while its 2.8-radius ball/tentacles still extend into the map, is skipped entirely — both passes and tentacles — and blood stops.
- Trigger: boss rolls to/through the map's x=0,z=0 corner (wire x s16/8 and wire y can both be <=0).
- Effect: whole boss pops out/in at that corner only; elsewhere no culling happens at all (off-screen bosses still draw, a perf note not a correctness bug).
- Suggested fix: drop the check, or replace with a real frustum-sphere test using radius ~4; do not use the sentinel probe for a wire entity.

### [F10] Full shelf replacement delays new bosses by one update step — Severity: Low; Category: state lifecycle (missed in original audit)
- Location: 411-427, 492-494.
- Evidence: allocation searches live-id match, then a non-live slot; stale anims are only swept after the loop (493-494). If all SMOKE_BOSS_MAX=8 slots hold stale ids and a BossFull replaces them with 8 new ids, every new ball hits `if(!a) continue;` (419), then the sweep clears the shelf.
- Why wrong: the sweep-after-alloc order makes a complete id turnover unallocatable for that step even though count never exceeds the shelf.
- Trigger: 8 live bosses replaced by 8 different ids in one list update (partial turnover delays only the overflow balls).
- Effect: new bosses have no anim for one physics step — render skips them (541) — a one-frame disappearance/pop, then identity orientation/age 0 on the next step.
- Suggested fix: sweep unseen anims before allocating (two passes: mark seen ids first), or evict an unseen slot during allocation.

## Suspected issues / needs runtime test
### [S1] `players[local_player_id]` indexed without bounds check — Severity: Medium (suspected); Category: memory/OOB
- Location: 341-342, 456-461. Evidence: `const struct Player* me = &players[local_player_id];` then dereferenced. Correction to original: `local_player_id` is `unsigned char` (player.c:277, init 0), so -1 is impossible; the risk is only a value >= PLAYERS_MAX (e.g. a server/sentinel id — other code compares against PLAYER_ID_SERVER and guards `local_player_id >= PLAYERS_MAX`, camera.c:197). Whether such a value can be assigned while a boss list is live was not verified.
- Test: trace assignments (network.c:564,578) for a sentinel/out-of-range id with bosses present, under ASan. Fix regardless: `if(local_player_id>=PLAYERS_MAX) treat as absent;`

### [S3] Xray pass likely blackens self-occluded parts of a fully visible boss — Severity: Medium (suspected); Category: GL/visual
- Location: 546-596. Evidence: pass 0 draws pieces (presumably writing depth), pass 1 redraws same pieces with depth GREATER and blend ZERO/ZERO.
- Why suspected: depth buffer cannot distinguish terrain from the boss's own front pieces; back-piece fragments behind front pieces pass GREATER and paint black over them wherever pieces overlap on screen — which is constant in a ball of 64 pieces. Depends on whether `kv6_render` writes depth (not verified).
- Test: screenshot fully visible boss, xray on vs off; look for black patches at piece overlaps. Fix options: stencil-mark boss pixels in pass 0 and exclude them, or clear depth/stencil between terrain and boss, or draw xray before normal pass with depth prepass.

### [S4] Stale anims across reconnect/list replacement — Severity: Low (suspected); Category: state lifecycle
- Location: 411-427, 536-542; no boss reset function in this file.
- Evidence: anims keyed solely by `id`; sweep only runs inside update, and `dt<=0` early-return (403) skips even the count==0 wipe. Corrections to original: duplicate ids are deduped by the parser (smoke_ext.c:353-360, last wins) and NULL from `smoke_ext_boss_get(k)` is unreachable when k<count in single-threaded use, so those sub-claims are removed.
- Why suspected: id reuse after reconnect/map change, if the boss list is replaced/cleared without an intervening update sweep, resurrects stale centre/orient/age/hp (spurious hurt gush if new hp is lower) and render draws it before the first update.
- Test: disconnect/reconnect with same id at a new position and render before update. Fix: add `smoke_ext_boss_reset()` called on disconnect/map load.

### [S5] Unclamped dt: NaN/Inf/huge dt floods particles and hits UB casts — Severity: Medium (suspected); Category: edge cases
- Location: 402-403, 435, 448, 463-465, 482-487; casts at 315, 355, 370.
- Evidence: only `if(dt <= 0.0f) return;` — NaN passes. Blood loop spawns `80*dt` particles per boss (dt=5s => 400/boss, dt=60 => 4800/boss in one step). NaN age makes `g<0.02f` false (293/353) so tentacles draw with NaN matrices, and `(unsigned int)(a->age/BOSS_SEEK_PULSE)` at 370 is UB for NaN/huge age.
- Mitigation: current caller passes fixed PHYSICS_STEP_TIME; wire fields themselves are finite (quantised bytes/shorts per smoke_ext.c:327-346), so NaN must come from dt or local eye position.
- Test: call update with dt=NaN/Inf/10 in a harness. Fix: `if(!(dt>0) || dt>0.25f) clamp/return;` and cap blood spawns per step.

### [S6] Roll axis sign may be reversed vs travel — Severity: Medium (suspected); Category: axis/sign
- Location: 436-449. Evidence: comment says "heading's cross with up" but code axis `(dz,0,-dx)` is up x heading; comment itself flags "If the ball rolls the wrong way, this cross is the line to flip."
- Test: boss moving +x with known yaw; surface pieces at the bottom should move backward relative to centre. Cannot be settled from this file (yaw/omega sign convention is server-side). Fix: flip axis if observed moonwalking; remove the hedge comment once verified.

### [S7] `kv6_calclight((int)atx,...)` truncation and out-of-map coordinates — Severity: Low (suspected); Category: coordinates
- Location: 246, 589. Evidence: C truncation toward zero maps -0.5 to cell 0, not -1; wire x/y are s16/8 (about +/-4096 blocks, smoke_ext.c:328-329), far outside a 512 map, and piece/segment offsets can cross borders even when centre is in-map.
- Why suspected: verified `kv6_calclight` (model.c:384-390) guards negatives (`x>=0 && y>=0 && z>=0` else scale 1), so no negative OOB; but it passes large positive coordinates straight to `map_sunblock`, whose upper-bound clamping was not verified. Effect ranges from one-cell lighting error to OOB read in `map_sunblock` if unclamped.
- Test: boss at map edge / far positive coordinates under ASan. Fix: floorf-based cast with clamp to map bounds before calling.

### [S8] Xorshift seed can be zero (stuck at zero) — Severity: Low (suspected); Category: RNG edge
- Location: 205-210, 284-285, 369-371. Evidence: no zero guard; seed is a linear combination of id/piece/pulse-number, so some combination can yield 0 mod 2^32 (seeker pulse number grows unboundedly). Then period=8, phase=0, bow angle=0 forever for that tentacle/pulse.
- Reachability: straight-tentacle seed space is finite (id x pi) and was not brute-forced here; a seeker seed of 0 needs up to ~2^31 pulses (century-scale at 1.2s/pulse), so that half is practically unreachable. Fix regardless: `if(seed==0) seed=0x9E3779B9u;` in `boss_seed_next` entry or at seed construction.

### [S9] Tentacle segment gaps / phantom tentacles in edge models — Severity: Low (suspected); Category: visual
- Location: 234-249, 273, 315, 354-355, 281-283.
- Evidence: segment drawn length is fixed `SPACING*OVERLAP*size` (0.45 taper-scaled to ~0.25 at tip) while step is `strand/n` with n capped at 16; if `limb_len` is large (zsiz>~44 voxels) step exceeds segment length and chain breaks into beads. Straight tentacles also grow from limbs whose model is missing (`voxel_count==0` not checked in 279-283, unlike 269/553). Empty tentacle model (voxel_count==0 but reload success) averages the +/-1e9 sentinels to pivot 0 (113-126, length clamped to 1) and `boss_tents_ok=true`, churning matrix draws of nothing.
- Test: stub limb/tentacle kv6 with large/zero sizes. Fix: scale segment length to actual step `strand/n`, skip missing-model limbs, require voxel_count>0 for tents_ok.


## Gameplay / physics / feel risks
- F1 pole flips and F7 tentacle pops are the most visible feel issues during normal rolling/damage.
- F8 centre lag vs hit sphere; S6 possible reversed roll; F9 pop-out at the x=0,z=0 corner.
- Segment stepping: growth reveals whole segments by midpoint test (318, 388), so tentacles extend in ~16 visible steps rather than smoothly; taper also shortens tip segments (S9). Acceptable stylisation, noticeable at low segment counts.
- Blood rate 80/s/boss at size 0.3-0.4 plus gush up to 48 is heavy but bounded per step at fixed dt; visibility gate (F9) can cut the trail in the x<=0,z<=0 corner quadrant.
- No collision/physics is simulated here; tunneling/AABB concerns do not apply. Interpolation is the F8 ease only.

## Suggestions (not bugs)
1. Avoid five GL state queries (`glIsEnabled` + 4x `glGet*`) per boss per frame in `boss_xray_begin` (pipeline stall risk): track known entry state or save once per render call. Benefit: perf; risk: low if state contract documented. (F2)
2. Preload boss/tentacle models at map load instead of first render (54+2 kv6 loads = frame hitch when boss first appears); load tentacle file once and deep-copy its voxels (a shallow struct copy would double-own voxels/display list). Benefit: no mid-combat hitch; effort: small.
3. Batch tentacle segment draws / skip `kv6_calclight` per segment when segments share a cell; worst case ~8 bosses x (128 piece draws + ~288 segment draws) with matrix upload each. Benefit: draw-call headroom; effort: medium.
4. Dedupe straight/seeker chain construction (302-333 vs 372-398 bow basis + segment loop are near-copies that can drift). Benefit: one place to fix F1/S9; effort: small-medium.
5. Replace global `rand()` jitter (193) with the local xorshift so blood does not perturb other systems' random sequences; use `particle_create` amount parameter instead of per-drop calls. Benefit: determinism/perf; effort: small.
6. Add a debug assert/log when piece variant/part exceeds range (551) or boss count exceeds shelf (419) — currently silent, making server/content mismatches hard to diagnose. Benefit: diagnosability; risk: log spam, gate it once.

## Cross-file checks
- smoke_ext.h:157-193 — `smoke_boss_piece` (variant/part uint8, theta/phi/orient float), `SMOKE_BOSS_MAX 8`, `SMOKE_BOSS_PIECES_MAX 64`, `smoke_boss` fields, count/get/update/render declarations. Used to confirm range checks at 266/281/551 are necessary and sufficient for variant (wire nibble up to 15) and part (3 bits up to 7).
- smoke_ext.c:316-346 — parser caps count and piece_count, quantises x/y s16/8, z byte/4, yaw, omega byte/32, hp u16, variant/part bitfields. Used for S5/S7 bounds; duplicate-id dedup in parser was not verified.
- smoke_ext.c:486-500 — `smoke_ext_boss_get` returns NULL past live set (S4).
- main.c:516, 2976 — render/update call sites; update receives fixed `PHYSICS_STEP_TIME` (F8/S5 mitigation).
- camera.c:197, cameracontroller.c:225 — other code bounds-checks `local_player_id` (S1).
- common.h:125-128 — `min/max` macros evaluate arguments multiple times; uses at 315/355 have no side effects, only repeated casts.
- model.h:102-104 — `kv6_reload` preserves old model on failure (F3: first-load failure leaves empty model, which render skips via voxel_count).
- grenade.c:122-146 — boss hit sphere radius 2.8 in wire-derived coords (F8/S10 comparison); config.c:461/710, config.h:153, main.c:2665 — `settings.boss_xray` default on.
- Arithmetic checks: longest model path 49 chars < 96 buffer (no truncation at 77-79); ease retention values in F8; blood spawn counts in S5.

- Verification-pass additions: matrix.c:92-104 — `matrix_pointAt` is atan2/asin Euler, no degenerate pole matrix (F1). map.c:119-121 — `map_object_visible` is only `!(x<=0 && z<=0)` (F9, former S2). player.c:277 — `local_player_id` is unsigned char (S1). smoke_ext.c:353-360 — parser dedupes boss ids, last wins (S4). model.c:384-390 — `kv6_calclight` guards negative coords (S7). coords.h:20 — canonical wire->world is exactly `63.0F - wire.z`, matching `boss_client`; the main.c +1 is tent seating, so former S10 is removed as a false positive.

## Coverage statement
Read all 599 lines (1-599) in one numbered pass; block table tiles 1-EOF with no gaps. Cross-file verification was limited to the grep snippets listed above: `matrix_pointAt`, `map_object_visible`, and `kv6_calclight`'s negative guard were verified in verification pass 1; `kv6_render` depth-write behaviour, `map_sunblock` upper-bound clamping, and the boss parser's dedup (now verified) — findings still depending on unverified internals are labelled suspected (S1, S3, S7). No runtime/ASan test was performed; server-side yaw/omega conventions (S6) could not be verified from client code. Former S10 (height off-by-one) was disproved by coords.h:20 and removed.

## Verification pass 1
- Source lines re-read: 599; findings checked: 18 (F1-F8, S1-S10); corrections: 11 — (1) F1 mechanism corrected to atan2-yaw twist (matrix.c:92-104, no degenerate matrix) and severity Medium->Low; (2) F5 trigger/effect timescale corrected to hours, not tens of minutes; (3) S2 premise disproved (map.c:119-121 sentinel check, no frustum/occlusion) and promoted in narrowed form to F9 Low, header/gameplay/block refs updated; (4) F10 added (missed shelf-replacement delay); (5) S1 corrected: unsigned char cannot be -1, severity High->Medium; (6) S4 duplicate-id/NULL sub-claims removed (parser dedupes, count/get consistent), severity Medium->Low; (7) S7 corrected: kv6_calclight guards negatives, only map_sunblock upper bound unverified; (8) S8 seeker-zero reachability and S9 pivot-averaging detail corrected; (9) S10 removed as false positive (coords.h:20 canonical conversion matches); (10) Suggestion 1 query count 4->5 and Suggestion 2 shallow-copy hazard fixed to deep-copy; (11) cross-file/coverage/block-table ID references made consistent with the above.
- False positives removed/downgraded: S10 removed (1); S4 duplicate/NULL sub-claims removed under correction 6.
- Missed findings added: F10 (full shelf replacement delays new bosses one update step).
- Promoted: S2->F9 (narrowed). Downgraded severity: F1, S1, S4 (3).
- Coverage fixes: none needed — table already tiled 1-599 contiguously; only finding-ID references in rows updated.
- Remaining unverified: kv6_render depth-write (S3), map_sunblock upper-bound clamping (S7), whether local_player_id can reach >=PLAYERS_MAX with bosses live (S1), GL entry state at render call site (F2), server yaw/omega sign (S6), straight-tentacle seed-zero brute force (S8), shipped limb/tentacle model dimensions (S9), stale-anim reconnect sequence (S4).
