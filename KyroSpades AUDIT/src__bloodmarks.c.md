# Audit: src/bloodmarks.c
- Lines/bytes: 370 lines, 12067 bytes.
- Role: Cosmetic blood-decals. `bloodmarks_spatter()` ray-marches up to 3 randomized droplets from a hit point to a solid voxel face, stores up to 96 marks (3 blots each) with lifetime/fade state, `bloodmarks_update()` ages/validates them, and `bloodmarks_render()` rebuilds a cached alpha-blended quad mesh only when `bloodmarks_dirty` is set and draws it.
- Overall risk verdict: Low overall (no memory-safety issue reachable through current callers was confirmed), but the headline fade effect is silently broken, the documented local/remote eviction budget is unimplemented, map-seam handling is missing, and zero-age LRU eviction can pin to slot 0 (F8). Several cosmetic placement errors are provable from the arithmetic.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict / finding IDs |
|---|---|---|---|
| 1-30 | License, includes | GPL header; math/string and engine headers | Clean |
| 31-66 | Design comment, constants, `blood_blot`/`blood_mark`, globals | 96 marks × 3 blots, 12s±20% lifetime, 0.6s fade, 0.015 surface offset; static mark array + tesselator | Clean structurally; `by_local` field feeds F2 |
| 67-89 | Dirty-cache rationale, `bloodmarks_frand`, `bloodmarks_init` | frand in [0,1] from 15-bit `ms_rand()`; zeroes marks, creates tesselator once | F1 (cache rationale ignores alpha), S2; init not resetting `bloodmarks_any_active` is benign (see Suggestions) |
| 90-105 | `bloodmarks_clear`, `bloodmarks_anchor_solid` | Deactivates all marks + marks dirty; bounds-checked solidity probe | Clean, except clear relies on a later render to empty the mesh (works via `quad_count` guard) |
| 106-125 | `bloodmarks_alloc_slot` | First inactive slot, else oldest by `time` | F2 (ignores `by_local`), F8 (zero-age tie) |
| 126-156 | `bloodmarks_spawn` | Fills mark: lifetime, anchor, axis/dir, random face position, 3 random blots | F2, F4 (sizes), position randomization in Gameplay risks |
| 157-228 | `bloodmarks_spatter` | Normalizes direction, 3 jittered droplets, 0.1-step march up to 2.0/3.2 blocks, spawns on first solid-cell entry, rejects `hby<=0` | F3, F5, S1 |
| 229-268 | `bloodmarks_update` | Ages marks, advances fade after lifetime, removes marks whose anchor became air | F1, F6, S3 |
| 269-301 | `bloodmarks_emit_blot` | Builds one quad in the correct plane for axis 0/1/2 (default = Z) | Clean axis mapping; F4 for extent |
| 302-370 | `bloodmarks_render` | Rebuilds mesh if dirty with per-mark alpha, sets blend/no-cull/no-depth-write, draws, restores cull/blend enables | F1, F3, F4, F7 |

## Confirmed bugs

### [F1] Fade-out never renders: alpha is baked into the cached mesh but fading does not set `bloodmarks_dirty` — Severity: Medium; Category: silently-not-working feature / stale cache; Location: lines 68-75, 245-255, 307-338
Evidence:
```c
m->fade += dt / BLOODMARKS_FADE_TIME;   // update: no bloodmarks_dirty = true
...
if(bloodmarks_dirty) { ... alpha = (1.0F - m->fade) * 0.85F; tesselator_set_color(...); }
```
Why it is wrong: The dirty-cache comment (68-73) argues geometry never changes after spawn, which is true, but vertex *color/alpha* does change every update during the 0.6s fade. `bloodmarks_dirty` is set only on spawn (155), removal (251, 262), clear (97) and init (84). So the alpha snapshot from the last rebuild is drawn unchanged until the mark is removed.
Trigger/specific case: Any mark reaching its lifetime with no other spawn/removal in the meantime — the normal case.
In-game / runtime effect: Stains stay at full 0.85 alpha for ~12s then pop out of existence instead of fading. If an unrelated mark spawns mid-fade, the fading mark's alpha jumps stepwise to its current value and freezes again.
Suggested fix: In `bloodmarks_update`, set `bloodmarks_dirty = true` whenever any mark's `fade` changes (288 quads max, rebuild is trivial), or move fade to a per-draw uniform. Update the 68-73 comment accordingly.

### [F2] Documented `by_local` eviction budget is not implemented; local hits can evict all remote marks — Severity: Low; Category: contract/feature not implemented; Location: lines 53, 110-125, 132
Evidence: `m->by_local = by_local;` is the only use of the field in the file; `bloodmarks_alloc_slot()` picks first-inactive else globally oldest with no reference to `by_local`.
Why it is wrong: `bloodmarks.h:37-40` states `by_local` is "used only for bookkeeping of the eviction budget so a trigger-happy local player cannot evict all marks made by other players' hits." That bookkeeping does not exist.
Trigger/specific case: 96 active marks, then sustained local shotgun/melee hits — each new local mark evicts the globally oldest, including remote players' marks.
In-game / runtime effect: In busy fights, other players' blood decals disappear early; only local-hit stains persist. Cosmetic only.
Suggested fix: In `bloodmarks_alloc_slot(by_local)`, prefer evicting the oldest mark with the same `by_local` value (fall back to global oldest), or reserve a quota per class; or delete the field and fix the header if the budget is not wanted.

### [F3] No map-seam (wrap) handling in spatter or render — Severity: Low; Category: border/coordinate bug; Location: lines 194-196, 324-335
Evidence: The march treats out-of-bounds cells as empty and keeps marching (`qx < map_size_x && ...` gate, no wrap, no break); render emits quads only at raw anchor coordinates with no wrapped copy.
Why it is wrong: Terrain wraps in X/Z: chunk rendering draws mirrored copies offset by ±`map_size_x`/`map_size_z`, and `map_damaged_voxels_render` explicitly draws on the nearest wrapped copy "otherwise the tint vanishes while the wrapped terrain remains visible" (map.c:278-282). Bloodmarks do neither.
Trigger/specific case: (a) Victim near x=0 wall at x=511 side / droplet crossing the seam: march leaves the map, never hits the wrapped terrain, no stain. (b) A mark anchored at x=0 viewed from x≈511: terrain is drawn at x=-1 copy, decal stays at x≈0, ~512 blocks away — invisible. (c) Mark on the outer face of an edge block sits at coord -0.015 / size+0.015, outside the wrapped world.
In-game / runtime effect: Blood decals missing/vanishing near map borders, exactly where the damaged-voxel overlay was already fixed for the same reason.
Suggested fix: Wrap march coordinates modulo `map_size_x`/`map_size_z` (keep Y bounds), and at mesh rebuild offset anchor X/Z to the nearest wrapped copy relative to the camera — noting that camera-relative offset makes the mesh view-dependent, so rebuild (or draw up to 4 translated copies) when the camera crosses a seam-proximity threshold. Simplest correct option: emit wrapped copies for marks within view distance of a seam (a few blocks is not enough if view distance is larger).

### [F4] Blots spill past the block face: clamp limits blot center, not blot extent — Severity: Low; Category: geometry/clamp arithmetic; Location: lines 149-153, 274-275, 327-334
Evidence:
```c
m->blots[i].size = 0.045F + bloodmarks_frand() * 0.07F;  // up to 0.115
u = fmaxf(0.05F, fminf(0.95F, u));                      // center clamp
float u0 = u - size, u1 = u + size;                     // extent not clamped
```
Why it is wrong: Comment at 330 says "Keep each blot from spilling past the block's own face", but with center at 0.05 and size 0.115 the quad reaches -0.065; symmetrically 1.065. Even unclamped spawn values reach it: u∈[0.2,0.8], du∈[-0.11,0.11] ⇒ center as low as 0.09, minus size 0.115 ⇒ -0.025.
Trigger/specific case: Any blot with large size near a face edge — a substantial fraction of spawns.
In-game / runtime effect: Red quad corners float past the block edge in the face plane — visible as a stain hanging in air beside the block, or clipping into the neighbouring block. Cosmetic.
Suggested fix: Clamp center to `[size, 1-size]` per blot, or clamp `u0/u1/v0/v1` to [0,1] in `bloodmarks_emit_blot`.

### [F5] Sampled march picks the wrong face on diagonal cell entry and can tunnel through corners — Severity: Low; Category: raymarch correctness; Location: lines 189-212
Evidence: Fixed 0.1 steps; when the sampled cell changes in multiple axes at once, face axis is chosen by fixed priority X, then Y, then Z (197-206), regardless of which boundary the segment actually crossed first.
Why it is wrong: A 0.1 step with a diagonal direction routinely changes two cells axes simultaneously near edges/corners. The chosen face may be the side face when entry was through the top (or vice versa), and that side face may be buried against a neighbour block, making the stain invisible. Conversely, a segment clipping a solid cell's corner with chord <0.1 can have both sampled endpoints outside that cell and miss it entirely. Relatedly, if the droplet starts inside a solid cell (victim clipped into a wall), the first transition into another solid cell spawns the mark on an interior face inside the wall instead of the surface.
Trigger/specific case: Droplets hitting near block edges/corners — common given the ±0.35-per-axis direction jitter (172-174).
In-game / runtime effect: Occasional missing stains, or stains on the wrong face of the hit block. Cosmetic, intermittent.
Suggested fix: Replace sampling with an exact voxel DDA (Amanatides–Woo) that reports the true entry axis; also reject/relocate if the start cell is solid. (Note the current march already short-circuits `map_isair` on unchanged/out-of-bounds cells at 194-196, so this is a correctness fix, not a probe-count saving.)

### [F6] Anchor-solidity check is skipped during fade, so fading marks float if their block is destroyed — Severity: Low; Category: state-machine ordering; Location: lines 247-264
Evidence: The `if(m->time >= m->lifetime) { ...; continue; }` branch runs before, and `continue`s past, the `bloodmarks_anchor_solid` check at 260.
Why it is wrong: The comment at 258-259 says a mark whose block was destroyed must be removed "rather than floating in air", but that only holds pre-fade.
Trigger/specific case: Block destroyed during the mark's final 0.6s.
In-game / runtime effect: Stain quad floats in air where the block was, for up to 0.6s (at full alpha, per F1). Cosmetic.
Suggested fix: Move the anchor check before the lifetime/fade branch (apply to all active marks).

### [F7] Render does not restore blend function or depth-mask it changes — Severity: Low; Category: GL state leak; Location: lines 346-369
Evidence: Saves/restores `GL_CULL_FACE` and `GL_BLEND` enables, but `glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA)` (352) is never restored and `glDepthMask(GL_FALSE)` (354) is "restored" to hardcoded `GL_TRUE` (361), not to the caller's value.
Why it is wrong: The comment at 347-348 states the intent to restore what the caller had because surrounding passes deliberately leave state off; blend-func and depth-mask are part of that state. `glGetBooleanv(GL_DEPTH_WRITEMASK)` and `glGetIntegerv(GL_BLEND_SRC_RGB/GL_BLEND_DST_RGB)` are not queried.
Trigger/specific case: Any caller/following pass relying on a non-default blend func or depth-mask-off. At the current call site (main.c:510-514) the preceding damaged-voxel pass leaves depth-mask on and the following objective-model pass likely sets its own state, so visible impact today is probably nil — hence Low.
In-game / runtime effect: Latent: future pass reordering could produce wrong blending or unexpected depth writes in objective models/smoke.
Suggested fix: Save/restore blend src/dst and depth writemask alongside the two enables.

### [F8] LRU eviction tie at age zero repeatedly overwrites slot 0 — Severity: Low; Category: eviction/tie-breaking logic; Location: lines 110-125, 133
Evidence:
```c
int oldest = 0;
float oldest_time = marks[0].time;
for(int k = 1; k < BLOODMARKS_MAX; k++)
    if(marks[k].time > oldest_time) { oldest_time = marks[k].time; oldest = k; }
return &marks[oldest];
...
m->time = 0.0F;   // spawn resets the evicted slot to age zero
```
Why it is wrong: If all 96 active marks still have `time == 0` (spawned since the last `bloodmarks_update`), no mark is strictly older than slot 0, so allocation returns `&marks[0]`; spawn resets that slot to 0 again, so the next allocation also returns slot 0. Successive overflow spawns in the same inter-update burst therefore overwrite each other in one slot instead of evicting successive marks. (Equal non-zero ages do not have this problem: the overwritten slot drops to 0, below the tied maximum, so eviction progresses. Changing `>` to `>=` would not fix it either — it would just pin eviction to the last slot instead.)
Trigger/specific case: More than 96 successful spawns between two `bloodmarks_update` calls (e.g. a burst of hit events processed in one frame/step), then further spawns in that same burst.
In-game / runtime effect: In such a burst only one of the overflow marks survives (in slot 0); the other 95 zero-age marks are never evicted and the extra stains are silently lost. Cosmetic, narrow trigger.
Suggested fix: Tie-break eviction with a monotonic spawn sequence number stored per mark (evict smallest `(time, seq)` / oldest sequence among equal ages), or keep a round-robin eviction cursor.

## Suspected issues / needs runtime test

### [S1] Non-finite or huge spatter inputs reach float→int casts (UB) — Severity: Medium if reachable; Category: input validation / UB; Location: lines 162-166, 175-180, 191-192
Evidence: `if(speed < 0.001F) return;` does not reject NaN (`NaN < x` is false) or Inf; `len3D` is `sqrt(x*x+y*y+z*z)` (common.h:140), so a huge finite direction overflows to Inf and `dirx/speed` becomes NaN; likewise NaN `rl` passes `rl < 0.001F`. Then `(int)floorf(px)` with NaN/Inf/|px|>INT_MAX is undefined behaviour in C. Position inputs x/y/z are likewise unchecked.
Why suspected, not confirmed: Current callers pass bounded values — orientation×12 (weapon.c:452, player.c:1317), orientation×6 (player.c:1221-1223), normalized×6 (grenade.c:424-426) — so this needs a non-finite player eye position/orientation, which would have to arrive via network state; whether those are sanitized upstream was outside the permitted cross-file scope.
How to test: Call `bloodmarks_spatter(NAN,0,0, 1,0,0, true)` and with `dirx=1e30F` under UBSan (`-fsanitize=float-cast-overflow`) and confirm the cast trap; then check whether a malformed remote-player position packet can produce NaN eye/orientation.
Suggested fix: Early-out unless `isfinite` on all six inputs and `speed` is finite and ≥0.001; clamp march position to a sane box around the map before casting.

### [S2] Spatter/render before `bloodmarks_init` would build quads into a zeroed tesselator — Severity: Medium if reachable; Category: init-order contract; Location: lines 64-66, 82-89, 307-308
Evidence: Statics start zeroed (`quad_space=0`, `vertices=NULL`). Render with no marks is safe (304), but if `bloodmarks_spatter` ran before init, render's rebuild calls `tesselator_addf_simple` on the uncreated tesselator; `tesselator_check_space` doubles `quad_space` 0→0 and reallocs to 0 bytes (tesselator.c:293-300), after which the emit memcpy writes to a NULL/0-size buffer.
Why suspected: The only init call is main.c:1983 during startup, before the game loop; no pre-init spatter caller was found. `bloodmarks_init` also never resets `bloodmarks_tesselator_ready`, so a hypothetical GL-context recreation + re-init would keep stale buffers — no such path was verified.
How to test: Harness calling spatter+render without init under ASan; grep/confirm no context-recreation path re-calls init.
Suggested fix: Guard spatter/render on `bloodmarks_tesselator_ready` (auto-init or no-op).

### [S3] `bloodmarks_update` trusts `dt` blindly (NaN/negative ⇒ immortal marks) — Severity: Low; Category: input validation; Location: lines 245-249
Evidence: `m->time += dt; if(m->time >= m->lifetime) ...` — NaN dt makes `time` NaN, never ≥ lifetime, and LRU eviction comparisons against NaN are false, so the mark persists until its anchor is destroyed or it is cleared; negative dt runs the clock backwards and can push `fade` negative, making alpha >0.85 and `(int)(alpha*255)` exceed 255 (masked by `rgba`'s `&0xFF`, so alpha wraps rather than clamps).
Why suspected: Current caller passes `step = fmin(dt, PHYSICS_STEP_TIME)` inside `while(step > 0 ...)` (main.c:2986-2999), which excludes negative/NaN step in practice.
How to test: Unit-call update with NaN/-1 dt and observe mark lifetime/alpha.
Suggested fix: `if(!(dt > 0.0F) || !isfinite(dt)) return;` and clamp alpha to [0,1] at line 315.

## Gameplay / physics / feel risks
- Stain position on the face is uniformly random (146-147), not where the droplet actually struck: a droplet hitting near a face corner can produce a stain up to ~0.8 block away across the face, visually detached from the impact point and from the blood particles. Combined with F4/F5 this is the main "stain in the wrong place" feel issue. Recording the hit point's in-face coordinates (available from px/py/pz at break) and jittering around it would read much better.
- No occlusion by the cell in front of the face: if a block is later placed against the stained face, the quad ends up inside that block (hidden by depth, reappears if removed — arguably fine), and if the anchor block is replaced by a different solid block the stain persists on the new block. Only anchor-becomes-air is handled (260), and not during fade (F6).
- No per-face shading/lighting: tesselator is created with `has_normal=0` (86) and a flat color, so floor, wall and underside stains are identically bright, including in shadow/underground — they can appear to glow relative to terrain. Needs in-game visual check against the default shader's fog handling.
- Fixed 0.015 surface offset with depth-write off: at long viewing distances depth precision may cause z-fighting/flicker against the anchor face (marks live 12s, long enough to walk away and look back). Test by staining a wall and viewing from 100+ blocks at grazing angle; polygon-offset or a distance-scaled offset are the usual fixes.
- Duplicate stacking: repeated hits on the same face stack independent marks with no dedup/merging, so alpha saturates to opaque dark red quickly and the 96-mark budget is spent on one wall (compounds F2). Feel/budget issue, not correctness.
- Droplets ignore water and other players: march only stops on solid voxels, so blood can stain a wall behind another player or through the water volume (only `hby<=0`, the y=0 seabed layer, is excluded at 223-224; WATER_LEVEL is 1.0 per water.h:26). Minor plausibility issue.

## Suggestions (not bugs)
1. Batch anchor probes under one read lock: `bloodmarks_update` calls `map_isair` up to 96× per step and spatter up to ~96× per hit; each call takes/releases `map_lock` (map.c:843-845, 410-414), contending with the falling-blocks worker. `map_read_lock()` + `map_isair_nolock()` are already exported (map.h:59-61). Benefit: fewer lock pairs in a per-step×catchup path; risk: must not call locking variants while holding it — contained change.
2. In `bloodmarks_init`, also reset `bloodmarks_any_active = false` and clear the tesselator, so re-init state is self-consistent instead of relying on dirty-rebuild to paper over stale `any_active`/`quad_count`. Benefit: removes a class of order-dependence (cf. S2); risk: none.
3. In `bloodmarks_clear`, drop the `quad_count` condition's side effect: when settings are off, update→clear loops all 96 marks every step because stale `quad_count>0` defeats the early return, while render (304) refuses to rebuild and empty it. Clearing the tesselator directly in `bloodmarks_clear` when called from update, or tracking a separate cleared flag, removes the repeated work. Benefit: trivial CPU; risk: clear may be called off the render thread (network.c) — tesselator_clear is just `quad_count=0`, but verify threading first.
4. Use the actual droplet hit point for u/v (see Gameplay risks) and derive blot spread from impact speed, which is currently only used as a 2.0 vs 3.2 distance threshold (184) that all current callers (speed 6 or 12) always exceed — the `2.0F` branch is dead for existing call sites. Benefit: stains land where blood plausibly flew; risk: small tuning pass.
5. Clamp alpha and skip the `alpha<=0.01` marks from `any_active` accounting is already fine; instead consider fading via a second, cheaper path (rebuild only when fade bucket changes, e.g. quantized to 1/16) if F1's every-frame rebuild during fades ever profiles hot. Benefit: preserves the dirty-cache optimization; risk: visible alpha stepping if quantized too coarse.

## Cross-file checks
- src/bloodmarks.h:25-48 — API contract; `by_local` eviction-budget promise behind F2, render-context requirement.
- src/main.c:104-107 — `ms_rand()` returns 0..32767, confirming frand range.
- src/main.c:485-517 — render call site/order (after water, particles, damaged voxels; before objective models) for F7 impact assessment.
- src/main.c:1970-1987 — `bloodmarks_init` call site during startup (S2).
- src/main.c:2980-3010 — update caller: `step=fmin(dt,PHYSICS_STEP_TIME)`, `while(step>0)` (S3); also shows bloodmarks update runs even when demo-frozen player update is skipped.
- src/common.h:130-155 — `len3D` macro (overflow/NaN behaviour, S1) and `rgba` masking (S3).
- src/tesselator.h:34-86 — struct layout (`quad_count`, `quad_space`), API signatures.
- src/tesselator.c:39-98 — create/clear semantics; initial `quad_space=128`.
- src/tesselator.c:116-175 — draw path (color array use, state it touches).
- src/tesselator.c:293-330 — `tesselator_check_space` doubling, 0→0 case (S2).
- src/tesselator.c:486-493 — `tesselator_addf_simple` uses current color for all 4 verts, confirming per-mark alpha baking (F1).
- src/map.c:50-52 (via grep), 405-440, 840-885 — map sizes (512×64×512, Y vertical), `map_isair` locking, Y-flip in storage.
- src/map.c:165-185, 253-305 — wrapped-coordinate helper and damaged-voxel overlay seam handling (F3), plus its GL state on exit (F7).
- src/chunk.c:208-225 — mirrored terrain copies at seams (F3).
- src/water.h:20-35 — `WATER_LEVEL 1.0F` vs the `hby<=0` exclusion.
- src/weapon.c:430-460, src/player.c:1200-1230, src/player.c:1295-1325, src/grenade.c:395-435 — all spatter call sites: argument magnitudes (6/12/normalized×6), eye-position origin, `by_local` values (F2, S1, Suggestion 4).
- Greps only (no snippet read): `bloodmarks_` callers in demo.c/network.c (clear on disconnect/map change), `blood_marks` in config.c/config.h, `map_read_lock`/`map_isair_nolock` declarations in map.h:59-61, `PHYSICS_STEP_TIME` in main.c:2961.

## Coverage statement
Read the entire assigned file in one numbered chunk, lines 1-370 (370 lines, 12067 bytes), then re-checked individual blocks against the findings above. Cross-file reading was limited to the snippets listed (each ≤~60 lines) plus symbol greps. Not verified: whether network-derived player positions/orientations are sanitized before reaching spatter callers (S1 reachability), threading of network.c `bloodmarks_clear` calls relative to render, default-shader fog/lighting treatment of normal-less quads, long-distance z-fighting of the 0.015 offset, and any GL-context-recreation path. No code was compiled or run; all findings are from static reading.

## Verification pass 1
- Source lines re-read: 370; findings checked: 10 (F1-F7, S1-S3) plus gameplay risks and 5 suggestions; corrections: (1) F5 suggested-fix claim removed — current march already short-circuits `map_isair` on unchanged cells (194-196); (2) S3/cross-file/Suggestion 1 step wording corrected to verified `fmin(dt, PHYSICS_STEP_TIME)` / per-step (main.c:2986-2999), dropping unverified literal 1/60/60Hz; (3) F3 simplest-fix threshold corrected from 'a few blocks' to within view distance of a seam; header verdict and coverage table updated for F8; false positives removed/downgraded: none — F1-F7 line numbers, evidence and reachability re-verified (F2 header promise bloodmarks.h:37-40, F3 wrap behaviour map.c:278-282/chunk.c:216, F7 call-site state main.c:510-514/map.c:303-304); S1-S3 kept suspected (callers bounded at speed 6/12, init at main.c:1983, dt caller-guarded, upstream sanitization/threading still unverified); missed findings added: F8 (zero-age LRU tie repeatedly overwrites slot 0, lines 110-125/133); coverage fixes: none needed — table tiles 1-370 contiguously with correct block ranges (only F8 ID added to 106-125 row); remaining unverified: network sanitization of positions/orientations (S1), pre-init/context-recreation reachability (S2), threading of network.c/demo.c `bloodmarks_clear` vs render, shader fog/lighting and long-distance z-fighting, exact `PHYSICS_STEP_TIME` value, and whether >96 spawns between updates (F8 trigger) occurs in practice.
