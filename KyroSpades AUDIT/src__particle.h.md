# Audit: src/particle.h
- Lines/bytes: 65 lines, 2803 bytes. Role: public interface for the particle system — defines `struct Particle` (position/velocity/origin, type, size/fade, cached ground height, colour, rain lifetime/texture, block-debris flag/animation phase), exports three HUD statistics counters and `rain_tesselator[3]`, and declares init/deinit/update/render plus nine creation helpers (generic, block, casing, rain, snow, smoke, wisp, crumb, flash) and `particle_clear_crumbs`.
- Overall risk verdict: **Low.** Header-only, no executable code, no confirmed crash/memory bug in this file. One confirmed Low finding (F2, monotonically increasing signed counter); remaining risks are contract-shaped: undocumented preconditions, magic type values, and an unnecessary mutable export (S7). All runtime behaviour lives in `particle.c`, which was only grep-sampled (see Cross-file checks).

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-19 | Blank line + GPL license banner | Copyright 2017-2020 ByteBit, KyroSpades | OK |
| 20-26 | Include guard + includes | `PARTICLE_H` guard; includes `player.h`, `tesselator.h` | Heavier than needed: S7, Suggestion 1,5 |
| 27-41 | `struct Particle` | 14 `float`s, `unsigned char type/block`, `unsigned int color`, `int texture_id`; comments document types 253/254, rain lifetime 1-4s, texture 0-2, block flag | Layout 72B/6B padding; magic ranges: S4, Suggestions 2,3 |
| 42-47 | Extern globals | `particle_stats_count/total_created/vertices` (`int`), `rain_tesselator[3]` | F2, S5, S7 |
| 48-64 | Function prototypes | Lifecycle, `particle_update(float dt)`, render, 9 creators, clear-crumbs; all return `void` | Undocumented contracts: S1, S2, S3, S6 |
| 65-65 | `#endif` | Closes guard | OK |

## Confirmed bugs
### [F2] `particle_stats_total_created` is a signed `int` incremented without bound or reset — Severity: Low; Category: signed overflow (UB)
- Location: line 43. Evidence: `extern int particle_stats_total_created;`
- Why wrong: `particle.c` increments it at 10 creation sites (lines 636-1072) and nothing in the grep results resets it after initialisation (`particle.c:64`); `hud.c:3046` computes `(particle_stats_total_created - particle_stats_last_total) / dt`. Signed overflow is UB, and even wrapping would make the HUD rate negative/huge for one interval. (`particle_stats_vertices`, line 44, is not the same shape: its `+= 4/8/24` sites at `particle.c:289-509` are in `particle_render_single` (line 271), i.e. downstream of the reset at `particle.c:550` in `particle_render`, so it does not accumulate across update-without-render.)
- Trigger/specific case: 2,147,483,648 total particles in one process lifetime — rain alone is nominally 50 per 0.05s tick = 1,000/s (`particle.c:835-868`), i.e. ~25 days of continuous rain; snow spawns 225 per tick pre-cap (`particle.c:1002-1027`) but is population-capped, so a sustained higher rate is not established. Realistically only idle/soak sessions.
- In-game/runtime effect: HUD stat glitch; UB in principle, no gameplay effect expected.
- Suggested fix: `extern long long`/`int64_t` for `total_created` (update `hud.c`'s `particle_stats_last_total` to match), or make it `unsigned int` and do the HUD subtraction in unsigned arithmetic so wrap is defined.

## Suspected issues / needs runtime test
### [S1] No documented preconditions or error channel on any creator — Severity: Low (partially validated in `particle.c`, see below); Category: API contract / untrusted input
- Location: lines 50-63. Evidence: `void particle_create(unsigned int color, float x, float y, float z, float velocity, float velocity_y, int amount, float min_size, float max_size);` and siblings; `particle_create_casing(struct Player* p)` (52).
- Why suspected: nothing states ranges for `amount` (negative/huge), `radius`/`size` (negative, 0), `min_size <= max_size`, finiteness of positions/velocities/`dt`, colour packing (RGB vs ARGB — callers pass `0xFFFFFF`, `0x0000FF`), or whether `p == NULL` is allowed; all return `void`, so allocation failure/capacity refusal is invisible to callers. Some positions originate from network packets (`network.c:358,389` pass packet-derived coordinates), so NaN/Inf/huge coordinates are plausible inputs. Verified partial guards: negative `amount` is a no-op (`for(k < amount)`, e.g. `particle.c:641`), `radius < 0.1F` is clamped in smoke/wisp (`particle.c:767,799`, though NaN bypasses that comparison), and `min > max` merely interpolates size in reverse (`particle.c:659`); but `particle_create_casing` dereferences `p` unchecked (`particle.c:623`; current callers pass `&players[...]`) and no finiteness check was found in the creator definitions.
- Trigger/test: runtime-test `amount=INT_MAX`, NaN position/radius, `dt=NaN/-1/10`, `particle_create_casing(NULL)`. A NaN particle typically becomes immortal/never-fading and can poison sorting or tesselator buffers.
- Suggested fix: document preconditions in the header and clamp/reject non-finite or out-of-range values at the top of each creator (single shared helper).

### [S2] Lifecycle ordering undocumented — Severity: Low; Category: state machine
- Location: lines 48-51, 57-58. Evidence: `particle_init/deinit/update/render/create_rain/create_snow` all `void`, no stated ordering.
- Why suspected: double-init (leaked/double-created tesselators), update/render/rain before init or after deinit, and deinit-then-init are neither forbidden in writing nor reported. `particle.c:67-80` init/deinit contain no initialized-flag guard. Grep shows the normal path is sane (`main.c:1970` init, `2349` deinit, `2998-3006` update/rain/snow), so this only bites on restart/re-init paths.
- Test: call the sequence out of order in a debug build; double-init/deinit behaviour then depends on `entitysys_*`/`tesselator_*` idempotence (not checked).
- Suggested fix: document "init once before update/render; deinit last" and/or add an internal `initialized` flag with early-outs.

### [S3] Rain/snow creators take no `dt`; cached `ground_y` can go stale — Severity: Low; Category: gameplay/frame-rate dependence
- Location: lines 34, 36, 57-58. Evidence: `float ground_y; // cached surface height for rain/snow (types 253/254) — avoids per-frame map_isair rwlock`, `void particle_create_rain(void);`
- Why suspected: the per-call fear is disproven — both creators have internal 0.05s wall-clock accumulators (`particle.c:829-838` rain, `996-1005` snow), so density is not simply per-call/frame-rate proportional (called from `main.c:3003,3006`). Residual quantisation remains in `particle.c` (timer reset to 0 rather than `-= 0.05F` discards excess), but that is not a header defect. The header-relevant issue is the cached ground height: not invalidated when blocks are placed/removed under falling precipitation, so rain can fall through a newly placed block or stop above a removed one — bounded by the documented 1-4s rain lifetime (line 36); snow instead lingers on a 16s fade (`particle.c:151,370`), undocumented here, so its stale window is longer.
- Test: place/remove a block under falling rain/snow and watch splash/landing height.
- Suggested fix: document the internal 0.05s accumulator and snow's 16s linger in the header; accept/document the stale-cache window, or revalidate `ground_y` cheaply for a rotating subset per frame.

### [S4] Magic `type` values (`texture_id` OOB disproven) — Severity: Low; Category: type safety
- Location: lines 31, 34, 37-38. Evidence: `unsigned char type;`, `int texture_id; // … (0, 1, or 2)`, `unsigned char block; // 1 = block debris`.
- Why suspected: type meanings (253/254 rain/snow here; 251 = crumb at `particle.c:754`) exist only as literals/comments — a future type can silently collide, and assignment of >255 wraps. `texture_id` is a signed `int` whose 0-2 range matches `rain_tesselator[3]`, but the OOB fear is disproven: assignment is `rand() % 3` (`particle.c:888`) and the indexing site clamps out-of-range to 0 (`particle.c:332-335`). Verified type literals in `particle.c`: 250, 251 (crumb), 252, 253 (rain), 254 (snow), 255, plus casing `.type = p->weapon` (`particle.c:633`), whose value range versus the 250-255 specials is not documented here.
- Test: confirm `p->weapon` can never reach 250-255; assert type range in debug.
- Suggested fix: `enum ParticleType { …, PARTICLE_RAIN=253, PARTICLE_SNOW=254 }`, `unsigned char texture_id` + clamp/`assert(texture_id < 3)`, `_Bool block`.

### [S5] Plain mutable global stats/`rain_tesselator` — thread-safety unstated — Severity: Low; Category: data race (suspected)
- Location: lines 42-46. `hud.c:3046,3930-3938` reads the counters while `particle.c` writes them. The `map_isair rwlock` comment (line 34) proves threading exists nearby; if update ever moves off the render/HUD thread these become data races (and F1's export widens the surface). No evidence they are cross-thread today.
- Test: confirm update/render/HUD thread affinity; TSan build if in doubt. Fix: document "render thread only", or `_Atomic int` for counters.

### [S6] Identical/positional-float signatures invite silent argument swaps — Severity: Low; Category: API misuse / visual jank
- Location: lines 53-62. `particle_create` and `particle_create_block` have byte-identical signatures (53-56) but different rendering (generic vs animated block debris, line 38); `smoke/wisp` take `(…, radius, amount)`, `flash` `(…, size, amount)`, `crumb` `(…, size)` — swapping radius/size/velocity or create/block compiles cleanly and only looks wrong in game. Coordinate convention is also implicit: `network.c:358` passes `(p->x, gy, p->y)`, i.e. header `y` is vertical and header `z` is the packet's `y`.
- Test: none runtime; review call sites when editing effects. Fix: document axis convention; consider distinct wrapper types or a params struct for the two `create*` twins.

### [S7] Dead mutable export `rain_tesselator[3]` forces `tesselator.h` on every includer — Severity: Low; Category: encapsulation/compile coupling (demoted from confirmed F1 in verification pass 1: no current misuser, no runtime effect)
- Location: lines 25, 46. Evidence: `#include "tesselator.h"` … `extern struct tesselator rain_tesselator[3];`
- Why suspected: grep of all 182 src files shows `rain_tesselator` referenced only in `particle.c` (definition line 44, create/free/clear/draw lines 70-607) and this header; likewise `struct Particle` is used only in `particle.c` (16 hits). Yet 11 TUs include `particle.h` and all inherit `tesselator.h` + `player.h`, and any of them can legally clear/free/draw the rain tesselators mid-frame, corrupting GL/resource state owned by `particle_render`.
- Trigger/specific case: no current caller does this (verified by grep); risk is future edits and compile-time/circular-include coupling, not present behaviour.
- In-game/runtime effect: none today; latent ownership hazard.
- Suggested fix: delete line 46 (and line 25); keep the array `static` in `particle.c`. Optionally move `struct Particle` into `particle.c` too and forward-declare `struct Player;` instead of including `player.h` (line 24) — the only use here is `struct Player*` at line 52. Verify no TU relies on transitive includes first.

## Gameplay / physics / feel risks
No physics code here. Cross-refs: precipitation density vs frame rate and stale splash height (S3); wrong-effect-but-compiles swaps (S6); NaN-coordinate particles potentially lingering as visual artifacts (S1). `particle_update(float dt)` taking `dt` (line 50) is the right shape; whether integration is dt-correct/tunnelling-safe is `particle.c`'s audit, not this header's.

## Suggestions (not bugs)
1. **Privatise internals** (see S7): move `struct Particle` + `rain_tesselator` into `particle.c`, forward-declare `struct Player`, drop both includes. Benefit: 11 TUs stop parsing `player.h`/`tesselator.h` transitively; no layout coupling. Risk/effort: low; check for transitive-include reliance.
2. **Stronger field types**: enum for `type`, `uint32_t color` (today `unsigned int` only guarantees ≥16 bits; packing undocumented), `uint8_t texture_id`, `_Bool block`, 64-bit `total_created` (F2). Benefit: ranges/packing self-documenting. Effort: small, touches `particle.c`/`hud.c`.
3. **Repack `struct Particle`**: current layout is 72 bytes with 6 padding bytes (3 after `type` at offset 36, 3 after `block` at offset 64); grouping the two `unsigned char`s shrinks it to 68 bytes (~5.5%) for a per-frame-iterated array. Subset-only fields (`ground_y/lifetime/texture_id` rain/snow, `block/anim_phase` debris) could union, but only if profiling shows memory bandwidth matters. Risk: verify all `particle.c` compound literals (10 sites, e.g. line 621) use designated initialisers before reordering.
4. **Document contracts** in-header: colour packing, axis convention, `size` units/range and that `fade` is a spawn timestamp (`window_time()`, e.g. `particle.c:632`), not a 0-1 alpha/rate; that `ox/oy/oz` are reused as orientation for casings (`particle.c:626-628`), which fields are valid per type, lifecycle order (S1/S2). Benefit: prevents the S6 class of mistake. Effort: comments only.
5. **Portability nits**: namespace the guard (`KYROSPADES_PARTICLE_H`) against collisions with other `particle.h` files; add `extern "C"` guards only if a C++ TU ever includes it (none found); note `particle.c:74,543` define `particle_init()`/`particle_render()` with empty parens vs `(void)` here — legal with the prototype in scope but `-Wstrict-prototypes` noise; align them in `particle.c`.

## Cross-file checks
Batched greps over `/mnt/data/game_src_audit/src` (182 files), patterns for struct/function/global/field uses; snippets consulted:
- `particle.c:44,63-65` definitions of `rain_tesselator`/stats; `:67-78` deinit/init; `:255,543,619-1072` update/render/creator definitions and `total_created++` sites; `:754` crumb type 251 — to judge F1/F2/S2/S4.
- `hud.c:3044-3048,3930-3938` stats consumption — F2/S5. `main.c:504,1970,2349,2998-3006` lifecycle/call order — S2/S3.
- Callers `network.c:358,389`, `map.c:590`, `player.c:1204-1293`, `grenade.c:349` (plus `weapon.c`, `smoke_ext_*.c` by count) — argument shapes/colour literals for S1/S6.
- Include list: 11 includers of `particle.h`; `tesselator.h:39` / `player.h:110` struct definitions exist — F1. Arithmetic: struct offsets/size computed by script (72B, padding at 37-39 and 65-67).

## Coverage statement
Read all 65 lines (1-65) of `src/particle.h` in full. Not verified: `particle.c` internals beyond the grep snippets above (dt integration in `particle_update`, `entitysys_add` capacity behaviour on huge `amount`, `p->weapon` value range, thread affinity for S5). No other file was read in full.

## Verification pass 1
- Source lines re-read: 65; findings checked: 8 (F1, F2, S1-S6); corrections: 8 — (1) F1 demoted from Confirmed to Suspected S7 and verdict/coverage references updated; (2) F2 `particle_stats_vertices` accumulation subclaim removed as false (increments are in `particle_render_single`, downstream of the render reset); (3) F2 trigger rates corrected to verified rain/snow spawn rates; (4) S1 narrowed with verified partial guards and severity downgraded Medium-if to Low; (5) S2 strengthened: init/deinit verified to have no guard flag; (6) S3 per-call/frame-rate claim replaced — internal 0.05s accumulators exist, snow 16s linger added; (7) S4 `texture_id` OOB claim removed — assignment and indexing are clamped, verified type literals 250-255 plus casing `p->weapon` added; (8) file count 180->182, Suggestion 4 `fade` corrected to spawn timestamp (plus `ox/oy/oz` casing reuse), cross-file/coverage statements updated.
- False positives removed/downgraded: 4 — F1 as a confirmed bug (now S7), F2 vertices-accumulation subclaim, S3 per-call spawn subclaim, S4 texture_id OOB subclaim.
- Missed findings added: none (header re-scanned block by block; no other reachable defect in this file — remaining items are contract/documentation, already covered by S1-S7/Suggestions).
- Coverage fixes: none needed — table already tiles 1-65 contiguously; only finding-ID references in rows 20-26/42-47 updated for S7.
- Remaining unverified: `particle_update` dt integration, `entitysys_add` capacity on huge `amount`, `p->weapon` range vs types 250-255, thread affinity (S5), double-init/deinit idempotence of `entitysys_*`/`tesselator_*` (S2).
