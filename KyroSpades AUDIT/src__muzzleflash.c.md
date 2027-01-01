# Audit: src/muzzleflash.c
- Lines/bytes: 870 lines, 31865 bytes.
- Role: Analytic (age-based, no tick) muzzle-flash fire/core/halo cube particles, local-player muzzle smoke billboards, and a larger grenade-explosion variant with its own smoke ring. It finds the barrel tip by scanning the rendered KV6 model, spawns bursts into a fixed 1200-particle ring, and draws additive cubes plus alpha-blended glow-textured smoke quads with manual GL state save/restore. No external assets; glow texture is procedurally generated.
- Overall risk verdict: **Moderate-low (8 confirmed, 6 suspected after verification pass 1).** No memory-unsafe indexing is proven from this file alone (fixed rings, bounded loops), but there is real signed-overflow UB in the explosion seed on essentially every blast, a double-to-unsigned conversion that goes out of range after ~71 minutes of clock time, incomplete GL state restoration, and several silently-wrong visual behaviours. Worst credible outcome is sanitizer aborts / miscompilation and cross-pass rendering glitches, not save/network corruption.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-31 | License + design comment | GPL header; documents analytic particles, depth-test occlusion | OK |
| 32-48 | Includes, `FLASH_GLOW_SIZE`, `MUZZLE_PARTICLE_MAX` | math/string, engine headers, caps 64px glow / 1200 particles | OK; `demo.h` needed for `game_time()` |
| 49-67 | `struct flash_profile` | Per-weapon tuning: durations, counts, sizes, colours | F5 (`spread` never read) |
| 68-106 | `profiles[3]` rifle/SMG/shotgun | Designated initializers, `rgba()` colours | OK (`WEAPON_RIFLE/SMG/SHOTGUN`=0/1/2 verified) |
| 107-131 | `explosion_profile`, explosion-smoke ring decl | Bigger/slower profile; 16-entry smoke record ring, owner `-2` | S5 (birth sentinel) |
| 132-158 | Particle kinds/struct, rings, tess/texture statics | `particles[1200]`, cursor, per-player last-spawn shot/weapon, 2 tesselators, glow pixels | F8, S5, S7 |
| 159-175 | `clampf`, `flash_hash`, `flash_rand` | Clamp (NaN-transparent), integer hash, [0,1] inclusive (65535/65535); counts can exceed nominal by one puff | S3 |
| 176-215 | `model_muzzle_local` | Two full voxel scans: max-y plane, centroid of that plane, pivot/scale/`flip_yaw` transform | F8, S4 |
| 216-238 | `ensure_glow_texture` | Builds radial-alpha 64x64 texture once; retries until `texture_id != 0` | F4 |
| 239-266 | `fade_color`, `blend_rgb`, `shade_color` | Alpha scaling, RGB lerp (alpha forced opaque), per-face shading | S3 |
| 267-278 | `add_cube` | 6 shaded cube faces into tesselator | OK (shade order matches X-/X+/Y-/Y+/Z-/Z+ enum) |
| 279-306 | `billboard_point`, `add_soft_quad_to` | Rotated camera-plane textured quad with UVs | F7 |
| 307-313 | `next_particle` | Ring allocation, `memset` reuse, silently overwrites oldest | F8 |
| 314-348 | `spawn_burst` seed/bias + halo puffs | Seed from shot/weapon/owner; camera-plane bias angle; halo spawn | F2, F7 |
| 349-386 | `spawn_burst` fire puffs | Randomised count/angle/speed/drag/size/life/colour tier | F5, F7 |
| 387-415 | `spawn_burst` core puffs | Short hot core near muzzle | OK |
| 416-452 | `render_particles(owner, now)` | Scans all 1200, analytic drag position, ease size, alpha falloff, emits cubes | F8, S3 |
| 453-460 | `ensure_tesselators` | One-time cube/smoke tesselator creation, unconditional ready flag | OK (tesselator grows; OOM fatal) |
| 461-488 | `muzzleflash_explosion` seed + halo | Spherical halo spawn, owner `-2` | F1, F2 |
| 489-520 | Explosion fire body | Spherical fire cubes, slight +y velocity bias | OK |
| 521-551 | Explosion core + smoke record | Core puffs; pushes `{birth,x,y,z,seed}` to smoke ring | S5 |
| 552-594 | `draw_world_particles` state save + cube pass | Saves blend/cull/depth/mask, optional shader switch, identity model, additive cubes | F3 |
| 595-629 | `draw_world_particles` smoke pass + restore | Alpha smoke with glow texture; restores blend/cull/depth/mask/matrix/program | F3, S2 |
| 630-649 | `muzzleflash_explosion_render` setup | Ensures tess/glow, clears cube tess, renders explosion particles, extracts camera right/up | F4, S8 |
| 650-683 | Explosion smoke build + draw | Per-blast deterministic billboard smoke puffs, then `draw_world_particles` | F7 |
| 684-706 | `muzzleflash_render` guards + clocks | Player/id/alive/held/weapon/settings checks; local `window_time` vs remote `game_time` | S3, S7 |
| 707-731 | Muzzle transform, dir, camera axes | Model tip through `matrix_model`; forward dir; right/up normalisation with early return | S4, S8 |
| 732-749 | Inline tess init, glow gate, spawn-on-new-shot | Duplicated init; spawn if shot **or weapon** changed | F4, F6 |
| 750-756 | Cube pass build | Clears cube tess, renders this owner's particles | F8 |
| 757-784 | Local-only muzzle smoke build | Deterministic puffs around *current* muzzle centre, forward-projected drift | F7 |
| 785-825 | Duplicated GL draw: state save + cubes | Near-copy of `draw_world_particles` cube half, without shader switch | F3, S2 |
| 826-856 | Duplicated GL draw: smoke + restore | Smoke quad draw; partial state restore; matrix pop/upload | F3 |
| 857-870 | `muzzleflash_deinit` | Frees tesselators and glow texture; does not clear particle/smoke/last-spawn state | S5 |

## Confirmed bugs

### [F1] Signed integer overflow (UB) in explosion seed — Severity: Medium; Category: crash/UB; Location: lines 464-466
- Evidence: `^ (unsigned int)((int)(x * 131.0F) * 73856093)` and the same for `z` with `19349663`.
- Why wrong: The multiplication is performed in signed `int` before the cast to `unsigned int`. `73856093 * 30 = 2215682790 > INT_MAX`, so any `|x| > ~0.22` world units (i.e. essentially every grenade blast not at the origin) overflows signed int, which is undefined behaviour in C, not defined wraparound. The `z` term overflows for `|(int)(z*131)| > 110`.
- Trigger/specific case: `muzzleflash_explosion(100.0F, y, 100.0F)` from `grenade.c:381` (`g->pos.x, g->pos.y + 0.5F, g->pos.z`).
- In-game/runtime effect: In practice wraps on x86/arm64 and only scrambles the seed, but UBSan builds abort on every explosion, and an optimising compiler may legally assume it never happens.
- Suggested fix: Make the arithmetic unsigned before multiplying: `(unsigned int)(int)(x * 131.0F) * 73856093u`, likewise `* 19349663u`. (Also guard the `(int)(x*131.0F)` conversion itself for huge/NaN `x`; see S3.)

### [F2] Double-to-unsigned seed conversion out of range after ~4295 s of clock — Severity: Medium; Category: UB/edge case; Location: lines 317, 464, 770
- Evidence: `flash_hash((unsigned int)(shot * 1000000.0) ^ ...)`; `flash_hash((unsigned int)(now * 1000000.0) ...)`; `flash_hash((unsigned int)(shot * 1000000.0) ^ 0x51ED270Bu)`.
- Why wrong: Converting a floating value that does not fit in `unsigned int` is UB. `shot*1e6` exceeds `UINT_MAX` once the clock passes 4294.97 s (~71.6 min) — `weapon_last_shot`/`gun_shoot_timer` are `float` seconds (`weapon.h:47`, `player.h:127`), `game_time()` returns `float` (`demo.h:124`), and `window_time()` also returns `float` seconds since start (`window.h:172`, `window.c:457,1019-1033`), so a long session or long demo crosses this. Sufficiently negative clock values (shot < -1us, truncating to <=-1) are likewise out of range.
- Trigger/specific case: Fire any weapon, or detonate a grenade, after 72 minutes of uptime/session time.
- In-game/runtime effect: Practically truncates/wraps on common hardware (seed just changes), but it is UB and UBSan (`float-cast-overflow`) will flag/abort; float seconds also have ~0.5 ms spacing at 4096 s, quantising shot timestamps (distinct float timestamps still give distinct seeds).
- Suggested fix: Reduce before converting, e.g. `unsigned int t = (unsigned int)fmod(shot * 1000000.0, 4294967296.0);` with a NaN/negative guard, or hash the float bits: `memcpy` `shot` (as float) into `uint32_t` and hash that.

### [F3] GL state not fully restored: texture unit/binding/env, `GL_TEXTURE_2D` enable, team colour, program 0 — Severity: Medium; Category: GL state leak; Location: lines 216-237, 580-626 and 810-843 (both copies)
- Evidence: `glDisable(GL_TEXTURE_2D);` (cube pass, never re-enabled if no smoke follows); `glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, flash_glow.texture_id); ... glBindTexture(GL_TEXTURE_2D, 0); glDisable(GL_TEXTURE_2D);`; `glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);`; `glx_set_team_color(1.0F, 1.0F, 1.0F);`. Restore block (614-621 / 845-852) only restores blend func, blend/cull/depth enables, depth mask and matrix; program restore at 623-626 is `if(previous_program)`, so a previous program of 0 (a real state: `main.c:1110,1634,1722` restore to 0) is not restored after `glx_use_default_shader()` if the default shader is non-zero. First-time `ensure_glow_texture` also leaves texture binding 0 via `texture_filter` (`texture.c:143,158`) even on paths that then early-return.
- Why wrong: Whatever texture was bound on unit 0, whichever unit was active, and the previous team colour are clobbered in all builds (tex-env mode and `GL_TEXTURE_2D` enable only on legacy non-core/non-ES builds); `glx_set_team_color` also overwrites the saved default tint (`glx.c:352-356`), so later HUD/2D restore-from-saved uses white. If the caller had texturing enabled with a bound texture (the normal case mid-world-render), the next draw that assumes that state renders untextured/black or with the wrong texture until something rebinds.
- Trigger/specific case: Any muzzle flash or explosion drawn between two textured draws that don't re-establish state; cube-only frames (remote shooter, no local smoke) are the worst because texturing is disabled and never re-enabled within the function.
- In-game/runtime effect: Potential flickering/wrong-texture geometry after shots, dependent on caller discipline — the careful save/restore of blend/cull/depth shows the intent was to be state-neutral, so this is an incomplete implementation of that intent.
- Suggested fix: Save/restore `GL_ACTIVE_TEXTURE`, `GL_TEXTURE_BINDING_2D` (on the unit used), `GL_TEXTURE_2D` enable, and tex-env mode; or deduplicate both draw copies into `draw_world_particles` (see S2) and fix once. Restore the program unconditionally (`glx_use_program(previous_program)`, including 0); team colour needs a getter or caller-known restore value.

### [F4] Glow-texture failure disables even the untextured cube flash, and retries generation every frame — Severity: Low; Category: ignored error / feature silently off / hot path; Location: lines 216-237, 630-635, 737-739
- Evidence: `texture_create_buffer(...)` always returns 1 (`texture.c:210`), so its return cannot signal failure — failure is only inferred from `texture_id == 0` after `glGenTextures`; `flash_glow_ready = flash_glow.texture_id != 0;` then `if(!flash_glow_ready) return;` in both render entry points, before particle rendering/spawning (muzzle path: before the spawn check at 742).
- Why wrong: Cube particles are explicitly untextured (`glDisable(GL_TEXTURE_2D)`, `cube_tess` created with no UVs) yet are gated on the smoke glow texture. And because `flash_glow_ready` stays 0 on failure, `ensure_glow_texture` re-runs the full 64x64 `expf` loop plus a texture-create attempt on every call — potentially several times per frame (once per explosion render plus once per shooter).
- Trigger/specific case: GL context/texture allocation failure, or calling render before a context is ready.
- In-game/runtime effect: No muzzle flash or explosion fire at all (only missing smoke would be expected), plus repeated wasted work; a burst whose spawn was skipped can still spawn late if the texture later succeeds within `smoke_duration`, with `birth = shot` so it appears mid-life.
- Suggested fix: Only gate the smoke pass on `flash_glow_ready`; latch a `flash_glow_failed` flag (or retry at most once per second); checking `texture_create_buffer`'s return is useless as it is always 1.

### [F5] `flash_profile.spread` is tuned per weapon but never read — Severity: Low; Category: feature silently not working; Location: lines 54, 72, 84, 96, 111; spawn at 325, 362-374
- Evidence: `.spread = 0.24F / 0.17F / 0.36F / 0.55F` in all four profiles; a tree-wide search shows no `->spread`/`.spread` read anywhere. Spread actually comes from `spread_mul = 0.62F + flash_rand(&seed) * 0.95F` and fixed speed coefficients.
- Why wrong: The shotgun's intended wider spread (0.36 vs SMG 0.17) does nothing; weapon differentiation comes only from `core`/`long_arm`/counts. Anyone tuning `spread` will see no change.
- Trigger/specific case: Edit any profile's `spread` — no visual difference.
- In-game/runtime effect: Shotgun flash is less distinct from rifle/SMG than the tuning table implies.
- Suggested fix: Multiply fire-puff speed (or size1) by e.g. `(0.6F + prof->spread)` / use `prof->spread` in `spread_mul`, or delete the field.

### [F6] Weapon switch alone spawns a fresh burst — Severity: Low; Category: logic/state machine; Location: lines 742-748
- Evidence: `if(shot != last_spawn_shot[id] || p->weapon != last_spawn_weapon[id]) { ... spawn_burst(...); }`
- Why wrong: The `|| weapon changed` clause fires a full burst for the *new* weapon even when no new shot occurred, as long as the previous shot is still within `smoke_duration` (guard at 704). The burst is born at the old `shot` time, so it appears part-aged, at the new gun's muzzle, with the new profile.
- Trigger/specific case: Fire shotgun, immediately switch to rifle/SMG within 0.85 s (or fire rifle, switch within 0.52 s) — a spurious flash with no shot, no sound, no ammo use. Repeatedly toggling weapons within the window spawns another burst per switch, and switching also changes the age/smoke profile window (rifle->shotgun extends it to 0.85 s, ->SMG truncates at 0.34 s). Also triggers on first render after respawn/team change if `last_spawn_weapon[id]` is stale and `shot` is recent.
- In-game/runtime effect: Phantom muzzle flash on weapon switch; in multiplayer it can falsely signal that a player fired.
- Suggested fix: Spawn only on `shot != last_spawn_shot[id]`; still update `last_spawn_weapon[id]` unconditionally. If the clause exists to handle same-timestamp shots after a switch, require additionally that `age` is very small (e.g. `< 0.02F`).

### [F7] Smoke and fire are camera-plane effects, and muzzle smoke follows the current muzzle — Severity: Low; Category: gameplay/feel; Location: lines 337-339, 367-369, 663-674, 757-782
- Evidence: Fire/halo velocity is `(right*cos(a) + up*sin(a)) * speed + dir * fwd` using the *viewer's* right/up; smoke offsets `ox, oy` are applied in the billboard plane via `add_soft_quad_to(center, right, up, ...)`; muzzle smoke `center` is recomputed from the current model matrix every frame (707-713) while particles keep their spawn-time world origin.
- Why wrong: (a) A remote shooter's burst always spreads in the plane facing the viewer, not in a cone around the barrel — viewed from the side/top it looks like a flat disc facing you rather than gas leaving the muzzle. (b) Explosion/muzzle smoke expansion and its `age * 0.55F`/`age * 0.22F` "rise" are along camera up, so orbiting/looking up-down rotates the whole smoke cloud around the blast point (the comment at 678-680 acknowledges the plane offset). (c) Muzzle smoke is anchored to the moving gun while fire particles stay in world space, so strafing/turning during the 0.34-0.85 s smoke life drags the smoke with the barrel and separates it from the flash.
- Trigger/specific case: Watch another player fire across your view; detonate a grenade and pitch the camera; fire the shotgun and flick-aim during smoke.
- In-game/runtime effect: Readable but physically wrong flashes; smoke that swims with camera/gun motion. No gameplay-logic impact.
- Suggested fix: Build the burst basis from `dir` (any orthonormal pair perpendicular to barrel) for remote/world particles, store smoke puff offsets in world space at spawn (like `explosion_smokes` records but per-puff or with a stored basis), and anchor muzzle smoke to the spawn-time centre stored in `last_spawn_*` state.

### [F8] Hot-path rescans: full voxel model twice + full 1200-particle ring per shooter per frame — Severity: Low; Category: performance; Location: lines 178-196, 416-451, 704-709, 751-752
- Evidence: `model_muzzle_local` loops `m->voxel_count` twice; it is called on every `muzzleflash_render` that passes the age guard, i.e. every frame for `smoke_duration` (0.34-0.85 s) after each shot, per visible shooter. `render_particles` scans all `MUZZLE_PARTICLE_MAX` (1200) entries per shooter plus once for explosions, even though one burst is ~20-95 particles. Remote shooters keep paying both scans for the full smoke window although they draw no smoke and their particles die by ~0.34 s (shotgun halo max).
- Why wrong: The muzzle tip is a pure function of the model (plus `flip_yaw`), and live particles per owner are a small subset of the ring; both are recomputed from scratch at frame rate.
- Trigger/specific case: Several players firing shotguns with large custom/skin KV6 models on a low-end machine — the exact audience the local-only-smoke comment (754-756) tries to protect.
- In-game/runtime effect: Avoidable per-frame CPU proportional to model size x shooters; worst during firefights.
- Suggested fix: Cache muzzle-local per model pointer (+ `flip_yaw`/`scale` generation) in a tiny static table; early-out remote renders once `age` exceeds max particle life; or track per-owner live ranges / compact live particles. Also note `next_particle` ring overwrite (307-312): ~13 simultaneous explosions or massed shotgun fire silently truncates the oldest live bursts — acceptable visually, but it means `render_particles` output is not bounded by spawn counts.

## Suspected issues / needs runtime test

### [S2] Muzzle draw path never switches to the default shader, unlike the explosion path — Severity: Medium (suspected); Category: GL/program state; Location: lines 567-570, 623-626 vs 790-855
- Evidence: `draw_world_particles` saves `glx_current_program()`, calls `glx_use_default_shader()`, and restores; the duplicated draw code in `muzzleflash_render` only calls `glx_set_team_color(...)` and draws with whatever program is current. (The previous-program-0 restore failure in the explosion path is confirmed and folded into F3.)
- Why suspected: Whether a custom program can be current when `player.c:2615` calls `muzzleflash_render` was not verified; `glx.c:1142` hints tesselator draw auto-selects the default shader only when *no* program is bound, so a bound custom program would shade cubes/smoke with wrong uniforms/attributes.
- How to test: In a `GLX_PROGRAMMABLE` build, bind a non-default program before player rendering (or log `glx_current_program()` at line 790) and fire; compare flash appearance vs explosion. Fix: delete the duplicated block and call `draw_world_particles(drew_particles, draw_smoke)` from `muzzleflash_render` — it already implements the same passes.

### [S3] NaN/Inf inputs propagate into UB float-to-int casts and NaN geometry — Severity: Medium (suspected); Category: edge case/UB; Location: lines 159-161, 239-265, 422-447, 461-466, 703-705
- Evidence: `clampf` returns NaN unchanged (`v < lo` and `v > hi` both false), then `fade_color`/`shade_color` cast it to `unsigned int` (`ensure_glow_texture` inputs are constants, so it is not a NaN cast site); `blend_rgb` casts `(int)(... * t + 0.5F)` and masks with `& 0xFF` (wrap, not clamp, for out-of-range `t`); `age` NaN passes both `age < 0` and `age >= smoke_duration` guards; in `render_particles` NaN `age` passes the life guard, NaN `size`/`alpha` pass the `<=` culls, and NaN vertices are emitted. `muzzleflash_explosion(NaN, ...)` also makes `(int)(x * 131.0F)` UB.
- Why suspected: No NaN source is proven in-file; candidates are remote `gun_shoot_timer`/`game_time()` during demo seek, or a grenade position gone NaN upstream (`grenade.c:381` passes physics position directly).
- How to test: Call `muzzleflash_explosion(NAN, 0, INFINITY)` and set a remote player's `gun_shoot_timer = NAN` in a UBSan build. Fix: `isfinite` guards on `x/y/z`, `now`, `shot`, and make `clampf` NaN-safe (`if(!(v >= lo)) return lo;` style).

### [S4] Barrel-tip heuristic can pick the wrong plane/centroid — Severity: Low (suspected); Category: visual correctness; Location: lines 181-209
- Evidence: Tip = centroid of **all** voxels at maximum `y`; `flip_yaw` mirrors that point about the model centre (`lx = 2*cx - lx; lz = 2*cz - lz`) rather than re-deriving the tip.
- Why suspected: Any other part reaching the same max-y plane (front sight, bayonet, hand, magazine, skin decoration) drags the centroid sideways/vertically; a model whose barrel is not the longest part flashes from the wrong part entirely. Whether shipped/skin models trigger this needs the actual KV6 assets, which were not inspected. `scale == 0`/NaN pivots are also unchecked (zero scale collapses `dir`, see S8).
- How to test: Render each gun/skin model, mark the computed tip, screenshot from the side; include a model with a tall front sight at the muzzle plane.

### [S5] Stale state across deinit/clock-reset/demo-seek resurrects old effects — Severity: Low (suspected); Category: state lifecycle; Location: lines 129-150, 654-658, 857-870
- Evidence: `muzzleflash_deinit` frees GL objects but never clears `particles`, `explosion_smokes`, `last_spawn_shot/weapon`, or cursors. Explosion-smoke emptiness is `birth <= 0.0`, so a blast at clock exactly 0 (or negative demo time) never shows smoke; conversely after a clock reset/seek backwards, old records have `age < 0` and are skipped only until the clock catches up to their `birth`, then they replay. The same applies to particles and to `last_spawn_shot` suppressing/triggering spawns (including initial state: a first shot at timestamp exactly 0 with rifle matches the zero-initialised `last_spawn_*` and never spawns; conversely before any shot, zero-initialised `weapon_last_shot` (`weapon.c:39`)/`gun_shoot_timer` is treated as a shot at t=0, so a local player first rendered within `smoke_duration` of the `window_time()` origin gets muzzle smoke with no shot, plus a burst if the weapon is SMG/shotgun because `last_spawn_weapon` starts at rifle — reachability depends on how soon after clock origin the player first renders).
- Why suspected: Depends on whether deinit/reinit and clock resets actually occur mid-process (map change, demo playback — `demo.h` is included and remote timing uses `game_time()` while local/explosion use `window_time()`, so pause/seek behaviour already differs between local flash, remote flash, and explosions).
- How to test: Explode a grenade, seek demo back before it / restart map without process exit, watch for replayed smoke; pause during a remote vs local flash and compare freezing. Fix: clear all static state in deinit (and ideally add a reset on map/demo load); use an explicit `active` flag instead of `birth <= 0`.

### [S7] Spawn gating makes flashes appear late, vanish, or transfer between players — Severity: Low (suspected); Category: logic/feel; Location: lines 685-690, 704-709, 742-752
- Evidence: Spawning happens inside render, after alive/held-item/settings/model/age guards. If any guard fails on the firing frame (player dies same frame, swaps to grenade, flash setting toggled, model temporarily null, frame hitch longer than the particle life), the burst is either lost or spawns late part-aged when the guard passes again within `smoke_duration`. Particles are keyed only by player `id`, so if an id is reused within ~0.35 s and the new occupant passes the age guard (recent/first shot timer), the previous owner's particles also render; otherwise the age guard hides them. `last_spawn_*` similarly carries over.
- Why suspected: Frequency depends on caller/game flow not inspected here; each individual behaviour follows directly from the code.
- How to test: Fire and instantly swap weapon/die; toggle `settings.muzzle_flash` mid-burst; disconnect/reconnect into a just-fired slot. Fix: spawn from the firing event (or on timer change in update), not from render; clear per-id state on disconnect.

### [S8] Degenerate camera axes / barrel direction handled inconsistently — Severity: Low (suspected); Category: edge case; Location: lines 643-648, 718-721, 723-730
- Evidence: Explosion render: `if(rl < 0.0001F || ul < 0.0001F) rl = ul = 1.0F;` then divides both axes — the healthy axis is left unnormalised (smoke scaled by its raw length) and the degenerate axis stays zero (smoke collapses to a line), yet drawing proceeds. Muzzle render instead returns entirely (losing/delaying the spawn, cf. S7), and a near-zero `dir` (`dl <= 0.0001F`, e.g. zero model scale) is left unnormalised with no fallback, so forward velocity/bias silently vanish while the burst still spawns.
- Why suspected: Requires a degenerate `matrix_view`/model matrix, which normal camera code shouldn't produce; NaN matrix entries would also slip past (`rl` NaN fails `<` test, then NaN axes propagate, cf. S3).
- How to test: Force `matrix_view` to identity-with-zero-row / zero model scale in a debug build. Fix: normalise each axis independently with a sane fallback basis, shared by both paths.

## Gameplay / physics / feel risks
No gameplay simulation is affected (purely cosmetic, no collision/damage), but perception risks: phantom flash on weapon switch can mislead opponents (F6); camera-plane bursts and camera-dragged smoke read incorrectly from side angles and during flicks (F7); local flash uses wall-clock `window_time` while remote uses `game_time`, so pausing/demo slow-motion freezes remote flashes but not local/explosion ones (S5); ring overwrite under massed fire truncates oldest flashes first, which are usually the least important (F8). Frame-rate dependence is otherwise good: positions are analytic in age, so low FPS only samples the same trajectory more coarsely, and a hitch longer than `smoke_duration` cleanly skips the effect rather than stretching it.

## Suggestions (not bugs)
1. **Deduplicate the two GL draw blocks** (552-628 vs 785-855) into one helper called by both paths. Benefit: fixes S2/F3 once, removes ~70 lines of drift-prone copy. Risk/effort: low; must confirm muzzle path wants identical state handling.
2. **Use `prof->spread`** (F5) or delete the field; likewise `gravity` is always 0 (371, 405, 508, 535, halo via `memset`) and `center` at line 467 is unused — remove or wire up (slight upward drift for fire would sell heat). Benefit: tuning table tells the truth. Risk: visual re-tune.
3. **Cache muzzle-local per model** and skip remote tail frames (F8). Benefit: removes voxel scans from the frame path. Risk: cache invalidation on model reload/`flip_yaw` change.
4. **Better seed mixing**: `flash_rand` exposes only 16 bits and seeds are linear in shot time, so rapid SMG shots get correlated bursts; hash full float bits (F2 fix) and include `y` in the explosion seed (currently two blasts at same x/z, different heights, same tick are identical). Benefit: less repetition. Risk: none.
5. **Gate smoke drawing on actual alpha/quads**: `draw_smoke` is set from age alone (676, 757), so near-invisible smoke still churns GL state and draws quads; check `smoke_tess.quad_count` and a fade threshold first (explosion path half-does this at 681). Benefit: fewer state changes. Risk: none.
6. **Respect `settings.muzzle_flash` for explosions or document why not**: config comment says "muzzle flash + local muzzle smoke" (`config.h:145`), and `muzzleflash_explosion_render` ignores the setting — if the setting is a performance/photosensitivity toggle, explosions are the biggest flash of all. Benefit: consistent user control. Risk: players may expect explosion visibility; consider a separate setting.
7. **Sort or depth-fade smoke** against particles: smoke is unsorted alpha blending drawn per-player interleaved with other players' additive cubes, so overlapping smoke/flash ordering pops. Benefit: visual polish. Risk: sorting cost/complexity; probably not worth it at these counts.

## Cross-file checks
One batched grep pass over `src/` (no whole files read). Snippets actually relied on:
- `weapon.h:47` `extern float weapon_reload_start, weapon_last_shot;` and `player.h:127` `float gun_shoot_timer;`, `demo.h:124` `float game_time(void);` — float-second clocks behind F2/S5.
- `player.h:132` `unsigned char team, weapon, held_item;` and `network.h:310-312` `WEAPON_RIFLE 0 / WEAPON_SMG 1 / WEAPON_SHOTGUN 2` — negative weapon impossible, profile order correct (former S1 removed); `network.c:674,724` one-sided checks are therefore sufficient.
- `grenade.c:381` `muzzleflash_explosion(g->pos.x, g->pos.y + 0.5F, g->pos.z);` — world-scale coordinates behind F1; also confirms y-up, so explosion `vy` bias/gravity axis are correct.
- `player.c:2615` `muzzleflash_render(p, id, gun_model);`, `main.c:1479` explosion render, `main.c:2350` deinit — the only callers found.
- `common.h:144` `rgba` is a macro (constant-expression profiles are fine); `config.h:145` `muzzle_flash` comment (suggestion 6); `config.c:706` setting parsed to 0/1.
- `texture.c:195-210` `texture_create_buffer` always returns 1 and unbinds 0; `texture.c:141-158` `texture_filter` guards `texture_id==0`, binds, then unbinds 0 (double call at 234-235 intended; former S6 texture-filter subclaim disproven).
- `tesselator.c:39-41,293-298` initial 128 quads with doubling `realloc` growth; `common.h:204-207` allocation failure is fatal `exit(1)` — former S6 capacity/creation-failure concern disproven. `window.h:172`/`window.c:457,1019-1033` `window_time()` returns float seconds since start.
- `glx.c:1142-1143` default shader auto-selected only when no program bound; `camera.c:716-751` save/switch/restore pattern matching `draw_world_particles` but not `muzzleflash_render` (S2).
- `duststorm.c:653-654` identical right/up extraction from `matrix_view`, supporting that the axis extraction convention is the house style.
- Tree-wide `->spread`/`.spread` search: only the four profile initializers (F5).
- Arithmetic verified in the same pass: seed overflow threshold `x > 0.22`, `2^32/1e6 = 4294.97 s`, max burst sizes (shotgun ~49, explosion ~95 particles; smoke max 288 quads; ring worst case 7200 cube quads).

## Coverage statement
Read all 870 lines (1-870) in one numbered pass; block table tiles 1-EOF with no gaps. Cross-file verification was limited to the single batched grep pass listed above. NOT verified: `texture_create_buffer` failure mode beyond `texture_id==0` inference; `matrix_view`/`matrix_model` layout beyond the duststorm precedent; KV6 model assets and whether the max-y heuristic misplaces real muzzles (S4); whether a custom GL program can be bound at the `player.c:2615` call site (S2); `window_time()` epoch/pause semantics; thread context of all entry points (assumed render thread). No runtime testing was performed; suspected items state how to test.

## Verification pass 1
- Source lines re-read: 870; findings checked: 16 (F1-F8, S1-S8); corrections: 10 — (1) coverage ranges extended over blank separators to tile 1-870 contiguously, stale S1/S6 verdict refs removed, `flash_rand` range corrected to [0,1] inclusive, cube shade order verified against enum; (2) F2 added `window_time()` float return, qualified negative-clock threshold, removed incorrect shared-seed claim; (3) F3 added confirmed program-0 restore failure and first-time `ensure_glow_texture` binding-0 leak, legacy-only qualification for tex-env/texture-enable, saved-team-tint overwrite; (4) F4 corrected `texture_create_buffer` to always return 1 (return check removed from fix); (5) F6 added repeated-toggle bursts and profile-window change; (6) S2 program-0 subclaim moved to F3; (7) S3 removed `ensure_glow_texture` as NaN cast site; (8) S5 added zero-initialised shot clock treated as t=0 shot (pre-shot smoke/burst, timing-dependent); (9) S7 id-reuse made conditional on age guard; (10) header counts (8 confirmed, 6 suspected), cross-file and coverage statements updated for S1/S6 resolution.
- False positives removed/downgraded: S1 removed (weapon is `unsigned char`, `WEAPON_*`=0/1/2); S6 removed (tesselator doubles via realloc, OOM fatal, `texture_filter` guards id 0). No severity downgrades.
- Missed findings added: none as new IDs; missed sub-cases folded into existing IDs — program-0/ensure-glow GL leak into F3, repeated weapon-toggle bursts into F6, pre-shot t=0 smoke/burst into S5. Promoted: 1 sub-claim (S2 program-0 restore to confirmed F3); no whole suspected item promoted.
- Coverage fixes: all blank-line gaps closed (see correction 1); block names/ranges otherwise matched source.
- Remaining unverified: whether a custom GL program can be bound at the `player.c:2615` muzzle call site (S2); any real NaN/Inf source (S3); KV6 assets vs max-y heuristic (S4); deinit/clock-reset/demo-seek and first-render timing reachability (S5); caller/game-flow frequency of spawn-guard failures (S7); degenerate `matrix_view`/model scale reachability (S8); `texture_id==0` failure mode in practice; matrix layout beyond duststorm precedent; thread context (assumed render thread). No runtime testing.
