# Audit: src/bloodmarks.h

- **Lines / bytes:** 50 lines / 2005 bytes (read in full, lines 1-50).
- **Role:** Public interface for persistent blood decals: lifecycle (`bloodmarks_init`/`bloodmarks_clear`), spawning (`bloodmarks_spatter`), ageing/anchor validation (`bloodmarks_update`), drawing (`bloodmarks_render`). No types, macros (other than include guard), globals, or inline code - declarations and contract comments only.
- **Risk verdict:** **Low.** Header is self-contained; all five declarations exactly match definitions in `bloodmarks.c`; the one stated precondition (render while 3D matrices active) is honoured at the sole render call site. Residual risk is contract underspecification (input ranges, lifecycle order, GL state), recorded as suspected, not confirmed.

## Block-by-block coverage table

| Lines | Block | What | Verdict/IDs |
|---|---|---|---|
| 1-18 | License banner | GPLv3 block comment | OK - comment only |
| 19-23 | Include guard + include | Blank, `#ifndef/#define BLOODMARKS_H` (20-21), blank, `#include <stdbool.h>` (23) | OK - guard correct; stdbool makes header self-contained for `bool` line 41. Suggestions 1-2 |
| 24-29 | Feature description | Blank + comment: persistent decals, ported from ZeroSpades, flat alpha-blended quads via immediate-mode tesselator vs voxel models | OK - comment only (spelling, Suggestion 5) |
| 30-34 | init/clear | Blank, `void bloodmarks_init(void);` (31), blank, "Remove all active marks (e.g. on disconnect/map change)" (33), `void bloodmarks_clear(void);` (34) | OK declaration; ordering/idempotence unspecified - S1 |
| 35-41 | spatter | Blank, contract comment (36-40): direction need not be normalized, length = impact "energy", `by_local` only for eviction-budget bookkeeping; declaration 6x`float`+`bool` (41) | OK declaration; no range/finiteness contract - S2 |
| 42-44 | update | Blank, "Advance timers / validate that anchor blocks are still solid" (43), `void bloodmarks_update(float dt);` (44) | OK declaration; `dt` range unspecified - S2 |
| 45-48 | render | Blank, must be called while 3D matrices active, same place as `particle_render()`/`map_damaged_voxels_render()` (46-47), `void bloodmarks_render(void);` (48) | OK declaration; GL state beyond matrices unspecified - S3 |
| 49-50 | Guard close | Blank, `#endif` | OK - matches line 20 (Suggestion 2) |

Tiles 1-50, no gaps. No executable code in this file, so OOB/UAF/leaks/arithmetic/hot-path perf cannot originate here; they live in `bloodmarks.c`, out of scope except where this contract invites them (S1-S3).

## Confirmed bugs

**None.** Confidence: proper `(void)` prototypes (31,34,48) and fully typed params (41,44), no K&R parens; self-contained via `<stdbool.h>` (23) for `bool` (41), double inclusion harmless; all five signatures match definitions exactly (`bloodmarks.c:82` init, `:91` clear, `:158` spatter, `:230` update, `:303` render) and `bloodmarks.c:29` includes this header so compiler enforces agreement; no side-effect macros, header globals/statics (no ODR duplication), structs/ABI surface, or inline functions; stated render precondition satisfied at `main.c:511` after `map_damaged_voxels_render()` (`main.c:510`), before `matrix_upload()` (`main.c:512`).

## Suspected issues / needs runtime test

### [S1] Lifecycle ordering and idempotence unspecified - Severity Low
- **Category:** API contract / state machine. **Location:** lines 31-48.
- **Evidence:** `void bloodmarks_init(void);` / `/* Remove all active marks (e.g. on disconnect/map change). */ void bloodmarks_clear(void);` with no ordering comment anywhere.
- **Why wrong/suspect:** Never states whether clear/spatter/update/render are legal before init, whether init may be called twice (reset marks? leak/recreate renderer resources?), or how clear differs from re-init. Implementation snippets hint it was considered (`bloodmarks.c:83-85` memset + `bloodmarks_tesselator_ready` guard; `:92-93` clear early-return) and C static zero-init likely makes pre-init benign, but body was not audited and callers cannot rely on unpromised behaviour. Observed order is sane (`main.c:1983` init; clears `network.c:841,2232,2629`, `demo.c:652`), so latent trap, not live bug. Also undocumented: `settings.blood_marks` silently gates spatter/update/render (`bloodmarks.c:159,231-232,304`; update clears existing marks when off), while init/clear entries are not so gated (`bloodmarks.c:82,91`).
- **Trigger:** Future caller spatters/renders before init, or re-inits on map change instead of clear.
- **Effect:** Implementation-dependent: pre-init spatter/update behaviour (including possible uninitialised-tesselator render if pre-init spatter activates marks), lost marks on re-init, or nothing; duplicated tesselator creation on re-init is disproven by the `bloodmarks_tesselator_ready` guard (`bloodmarks.c:85-88`, complete init body `:82-89`).
- **How to test:** ASan/debug build: call each function before init; init twice with active marks between; check crashes/sanitizers/mark survival. Document verified behaviour.
- **Suggested fix:** `/* Call once at startup before any other bloodmarks_* function. Safe to call again: resets marks, keeps renderer resources. */` above line 31 (wording per verified behaviour).

### [S2] No finiteness/range contract for position, direction "energy", or dt - Severity Medium
- **Category:** Edge cases / untrusted input (NaN/Inf/zero/extreme/div0). **Location:** lines 36-41, 44.
- **Evidence:** `/* ...dirx,diry,dirz (not required to be normalized; its length is used to gauge impact "energy")... */ void bloodmarks_spatter(float x, float y, float z, float dirx, float diry, float dirz, bool by_local);` and `void bloodmarks_update(float dt);`
- **Why wrong/suspect:** Arbitrary magnitude invited, but no valid range, zero-direction semantics, or finiteness requirement; `dt` units/sign/magnitude unstated (fix below assumes seconds). If implementation casts position to anchor-block indices or normalises by direction length, NaN/Inf/huge inputs risk UB (out-of-range float-to-int) or corrupted mark pool; negative/NaN dt can freeze/instantly expire timers. Current callers are well-behaved (direction scale factors 6.0F `grenade.c:424-426`, `player.c:1221-1223`; 12.0F `player.c:1317`, `weapon.c:452` - grenade explicitly normalises first, unit length of the player/weapon direction vectors not verified here; `grenade.c:423` guards `len > 0.001F`; `main.c:2999` passes frame `step`), but hit coords derive from gameplay/network state whose finiteness header does not ask callers to guarantee. Implementation sanitisation unverified.
- **Trigger:** `spatter(NAN,...)`, zero direction, length `FLT_MAX`, off-map position; `update(-1)`, `update(NAN)`, huge hitch dt.
- **Effect:** Crash/UB on anchor lookup, invisible/immortal marks, eviction corruption, wrapped coordinates; zero direction may silently no-op (feature looks broken) or make degenerate quad.
- **How to test:** Fuzz spatter with {0,-0,NaN,+-Inf,FLT_MAX,1e30} per slot and update with {-1,0,NaN,Inf,1e9} under ASan/UBSan; render; confirm no crash/stuck marks and pool still accepts normal splats.
- **Suggested fix:** Document `Position/direction must be finite; zero direction is a no-op; length clamped internally; nominal energy ~6 (melee/grenade) to ~12 (bullet)` and `dt seconds >=0; negative/NaN treated as 0`, plus matching guards in `bloodmarks.c` if fuzzing shows absence (that file's audit owns fix).

### [S3] Render GL-state contract covers matrices only - Severity Low
- **Category:** GL/resource state. **Location:** lines 46-48.
- **Evidence:** `/* Issue draw calls. Must be called while the 3D scene matrices are active (same place as particle_render()/map_damaged_voxels_render()). */ void bloodmarks_render(void);`
- **Why wrong/suspect:** Alpha-blended quads (lines 27-28) also depend on blend enable/func, depth test/write, culling, bound texture/program, colour. Header does not say what caller must set, what function sets, or whether it restores state. Sole call site (`main.c:511`, after `map_damaged_voxels_render()` at `:510`, before `matrix_upload()` at `:512` and `render_objective_models()` at `:514`) presumably works today; moving call or leaking state would show as invisible/over-bright decals or corrupted later passes, with no header warning. Implementation state handling not read.
- **Trigger:** Render called from different frame point, or after another pass changes blend/depth.
- **Effect:** Invisible decals, drawn through walls, z-fighting, or leaked state affecting later passes (visual only).
- **How to test:** Capture GL_BLEND/GL_DEPTH_TEST enables, depth mask, blend func, texture/program before/after render with marks active; render with blending forcibly disabled beforehand and confirm decals appear or document they do not.
- **Suggested fix:** Add `Sets and restores its own blend/depth state; no texture need be bound.` (per verified behaviour) to lines 46-47 comment.

## Gameplay / physics / feel risks

No physics/collision/timing logic in this header - no dt-dependence, tunneling, interpolation risk originating here. Cross-references, no duplicates:
- **Energy-scale drift (S2):** direction length = energy with no nominal scale; callers use 6.0F vs 12.0F (above), possibly intentional melee/grenade vs bullet, but a future caller passing normalized (1) or raw velocity (~100+) gets near-invisible/absurd splats misdiagnosed as renderer bug.
- **Eviction fairness depends on `by_local` honesty (37-40):** observed `k == local_player_id` (`player.c:1223`), `false` (`player.c:1317`), `true` (`weapon.c:452`, `grenade.c:426`). Unconditional `true` in grenade loop over `players[i]` (`grenade.c:424`) could not be verified local-only from limited context; if it labels others' hits local, anti-eviction bookkeeping is undermined. Flagged for `grenade.c` audit; not a finding against this header.

## Suggestions (not bugs)
1. C++ `extern "C"` guard around declarations - pre-emptive; no C++ includer exists today (all includers `.c`).
2. Project-prefixed guard (e.g. `KYROSPADES_BLOODMARKS_H`) and `#endif /* BLOODMARKS_H */` at line 50.
3. State thread affinity ("main/render thread only; not thread-safe") if intended - spatter from gameplay, render from render path, header silent.
4. Document nominal energy scale (~6 melee/grenade, ~12 bullet) at lines 36-37 (supports S2).
5. Cosmetic: "tesselator" -> "tessellator" (line 27); wrap 102-column line 41.

## Cross-file checks
One batched grep over `/mnt/data/game_src_audit/src` (`*.c/*.h/*.cpp/*.hpp`) for `bloodmarks_(init|clear|spatter|update|render)` and `bloodmarks.h`: 29 hits, none capped, hit line + limited context only, no other file read in full.
- Definitions match declarations exactly: `bloodmarks.c:82,91,158,230,303`; `bloodmarks.c:29` includes header. `bloodmarks.c` exists (12067 bytes), no `.cpp`.
- Includers (all C): `bloodmarks.c:29`, `demo.c:22`, `grenade.c:34`, `main.c:86`, `network.c:59`, `player.c:48`, `weapon.c:33`.
- Calls vs contract: init `main.c:1983`; clear `network.c:841,2232,2629` + `demo.c:652` (matches line 33); spatter `grenade.c:424-426` 6.0F/true/len-guarded, `player.c:1221-1223` 6.0F/`k==local_player_id`, `player.c:1317` 12.0F/false, `weapon.c:452` 12.0F/true; update `main.c:2999` beside `particle_update(step)`; render `main.c:511` after `map_damaged_voxels_render()` as prescribed.
- Internal: `bloodmarks.c:232` update calls clear when `settings.blood_marks` off (also gated `:159,:304`) - undocumented in header; harmless, worth documenting (folded into S1, not separate finding).

## Coverage statement
- Read in full: `src/bloodmarks.h` lines 1-50 (entire file, 2005 bytes), block by block as tabled.
- Cross-file: one batched grep as above, limited context. `bloodmarks.c` (12067 bytes) NOT read/audited; implementation claims limited to cited snippets; S1-S3 require runtime/implementation verification.
- Unverified: input sanitisation (S2), pre-init/double-init safety (S1), GL state set/restore (S3), `by_local=true` correctness at `grenade.c:426`, callers outside `src/` or indirect calls not matching grep. No coverage of those claimed.

## Verification pass 1
- Source lines re-read: 50; findings checked: 3 suspected (S1-S3) plus 0 confirmed and 5 suggestions; corrections: (1) S1 body now states the undocumented `settings.blood_marks` gating of spatter/update/render; (2) S1 effect narrowed - duplicated tesselator creation on re-init disproven by `bloodmarks_tesselator_ready` guard; (3) S2 now notes `dt` units are unstated; (4) S2 caller 6.0F/12.0F described as scale factors with unit-length assumption qualified; (5) S3 sole render call site pinpointed to `main.c:511` between `:510` and `:512`/`:514`; (6) Suggestion 5 line-41 width corrected 96 -> 102 columns; false positives removed/downgraded: none (S1-S3 kept suspected, severities unchanged - no header-origin confirmed bug found on re-scan); missed findings added: none (declarations/comments only; contract gaps already covered by S1-S3/suggestions); coverage fixes: none (table verified tiling 1-50 contiguously with correct block ranges); remaining unverified: bloodmarks.c input sanitisation (S2), pre-init spatter/update and GL state set/restore (S1/S3), unit length of player/weapon direction vectors, `by_local=true` scope at `grenade.c:426`, callers outside `src/`.
