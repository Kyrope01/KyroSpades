# Audit: src/tracer.h
- Lines/bytes: 46 lines, 1343 bytes.
- Role: Public interface for the bullet-tracer subsystem. It defines `struct Tracer` (stored hit result, position, ray, type, creation time) and declares eight functions covering creation, per-frame update, world rendering, minimap rendering, per-frame light submission, projectile-velocity computation, and init/deinit lifecycle. It contains no executable code, macros beyond the include guard, globals, or inline functions, so all runtime behaviour lives in `tracer.c` and callers.
- Overall risk verdict: Low for this file itself. No confirmed bugs found; the risk is contractual — undocumented parameter domains/units, a magic `int type`, an unsized output pointer, and undocumented lifecycle ordering, any of which can silently produce wrong visuals (or worse, depending on `tracer.c` guards not audited here) if a caller violates assumptions the header never states.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1 | Leading blank line | Nothing | OK |
| 2-19 | License comment | GPL-3.0-or-later notice, KyroSpades/ByteBit copyright 2017-2020 | OK |
| 20-22 | Blank + include guard | `#ifndef TRACER_H` / `#define TRACER_H` | OK; generic guard name, see Suggestions |
| 23-26 | Blank + includes | Includes `aabb.h` (for `Ray`), `player.h` (for `struct Player`), `camera.h` (for `struct Camera_HitType`) before first use, making the header self-contained assuming those headers are | OK; heavier than needed, see Suggestions |
| 27-34 | Blank + `struct Tracer` | Fields: `struct Camera_HitType hit; float x, y, z; Ray r; int type; float created;` — all member types complete via the includes above | No layout/alignment bug; `type` domain and `created` epoch/unit undocumented — S2, S5 |
| 35-40 | Blank + prototypes 1-5 | `tracer_minimap(int, float, float, float, float)`, `tracer_pvelocity(float*, struct Player*)`, `tracer_add(int, float×6)`, `tracer_update(float dt)`, `tracer_render(void)` | Signatures match definitions/callers checked; contracts undocumented — S1, S3 |
| 41-44 | Comment + prototypes 6-8 | `tracer_submit_lights(void)` with the file's only API comment ("bounded per-frame lighting queue"), `tracer_init(void)`, `tracer_deinit(void)` | OK; lifecycle ordering undocumented — S4 |
| 45-46 | Blank + `#endif` | Closes include guard | OK |

## Confirmed bugs
None found. Confidence basis: (1) the file is declaration-only — no logic, arithmetic, allocation, indexing, or control flow exists here to be wrong; (2) the include guard is present and correctly paired (lines 21-22, 46); (3) every type used by value in `struct Tracer` (`Camera_HitType`, `Ray`) is defined by an included header before line 28, and `struct Player` is only used by pointer; (4) cross-file grep shows all eight declared functions have definitions in `tracer.c`, and the fully-visible call sites match declared arity (see Cross-file checks). The one textual mismatch, `tracer_render()`/`tracer_init()` definitions in `tracer.c` vs `(void)` prototypes here, is valid C (empty identifier list in a definition is compatible with a prior `(void)` prototype, and means `(void)` outright in C23/C++), so it is a consistency nit, not a bug.

## Suspected issues / needs runtime test
### [S1] No stated input contracts: null/unsized pointers, NaN/Inf/zero/negative scalars — Severity: Medium (suspected); Category: API contract / edge cases; Location: lines 36-39
- Evidence: `void tracer_pvelocity(float* o, struct Player* p);` `void tracer_add(int type, float x, float y, float z, float dx, float dy, float dz);` `void tracer_update(float dt);` `void tracer_minimap(int large, float scalef, float minimap_x, float minimap_y, float viewport);`
- Why wrong: Nothing states whether `o`/`p` may be NULL, how many floats `o` must hold (presumably 3, unstated), whether `dx,dy,dz` is a velocity, a unit direction, or an endpoint delta, what units `dt`/`scalef`/`viewport` use, or whether zero/negative/NaN/Inf values are rejected, clamped, or propagated. A NaN direction or `dt` stored into a tracer would typically make it immortal, invisible, or poison light/minimap math for its lifetime.
- Trigger/specific case: A future caller passing a 2-float buffer as `o`, a zero-length aim vector to `tracer_add`, or `dt` in milliseconds instead of seconds.
- In-game/runtime effect: Buffer over-write (if `o` undersized), stuck/never-expiring tracers, wrong-speed trails; severity depends entirely on guards inside `tracer.c`, not verified here.
- Suggested fix: Document preconditions per function (units, `o[3]`, non-null, finite, direction-vs-velocity) and state which are enforced vs caller obligations.
- How to test: Read `tracer.c` bodies for guards; runtime-test `tracer_add` with zero/NaN direction and `tracer_update(NAN)` and observe expiry/rendering.

### [S2] Magic `int type` with at least two unrelated-looking domains — Severity: Low (suspected); Category: API contract / gameplay-visual correctness; Location: lines 32, 38
- Evidence: `int type;` / `tracer_add(int type, ...)`; callers pass a weapon id (`tracer_add(players[k].weapon, ...)`, player.c:1290; same in weapon.c:494) and a bare literal (`tracer_add(1, mx, my, mz, fx * 48.0F, ...)`, smoke_ext_turrets.c:499).
- Why wrong: The header defines no enum/constants for `type`, so the turret's literal `1` silently means "whatever weapon/type 1 is" (colour, speed, lifetime, light intensity may all key off it). If weapon ids are ever renumbered, turret tracers change appearance/behaviour with no compile error. Out-of-range `type` handling is likewise unstated.
- Trigger/specific case: Weapon enum insertion/reorder; a caller passing a negative or oversized `type` from untrusted/network-derived weapon data.
- In-game/runtime effect: Wrong tracer colour/speed for turrets, or OOB table indexing inside `tracer.c` if `type` indexes an array unchecked (not verified here).
- Suggested fix: Declare named constants or an enum in this header (e.g. `TRACER_TYPE_*`) and document the valid range; have the turret caller use the named constant.
- How to test: Check how `t->type` is consumed in `tracer.c` (switch vs array index, default case) and whether weapon ids and tracer types are the same numbering by design.

### [S3] `minimap_y` parameter name vs caller passing world Z — axis-naming trap — Severity: Low (suspected); Category: coordinate/axis confusion; Location: line 36
- Evidence: `void tracer_minimap(int large, float scalef, float minimap_x, float minimap_y, float viewport);` but hud.c:4316 calls `tracer_minimap(0, scalef, view_x, view_z, viewport);` while hud.c:4164 calls `tracer_minimap(1, scalef, minimap_x, minimap_y, 512.0F);`
- Why wrong: In a Y-up world a top-down minimap needs X/Z, so the second coordinate is plausibly world Z despite being named `minimap_y`; the two callers' argument names disagree about what it is. A maintainer "fixing" the hud.c:4316 call to pass a Y value, or writing a third caller from the prototype alone, would plot tracers on the wrong axis.
- Trigger/specific case: New minimap caller written from the header prototype only.
- In-game/runtime effect: Tracers drawn at wrong minimap positions (mirrored/rotated/transposed) with no compile-time signal.
- Suggested fix: Rename parameters to reflect actual semantics (e.g. `origin_x, origin_z` or `map_x, map_y` — whichever `tracer.c` proves) and comment the coordinate space.
- How to test: Read `tracer_minimap` body and both hud.c call sites to confirm which world axes the parameters represent and whether both callers agree.

### [S4] Lifecycle contract unstated: init/deinit ordering, double-call, use-before-init — Severity: Low (suspected); Category: state machine / resource lifecycle; Location: lines 38-44
- Evidence: `tracer_add`/`tracer_update`/`tracer_render`/`tracer_submit_lights` sit alongside `tracer_init(void)`/`tracer_deinit(void)` with no ordering notes; main.c calls `tracer_init()` (1977) and `tracer_deinit()` (2353), `tracer_update(step)` (2997), `tracer_render()` (508), `tracer_submit_lights()` (1197).
- Why wrong: Whether `tracer_add` before init / after deinit is a no-op or a null-deref, and whether double init leaks or double deinit double-frees the underlying entity storage (tracer.c:204 creates it via `entitysys_create`), is knowable only from the implementation. Map-reload or error paths that re-init are exactly where this bites.
- Trigger/specific case: Early shot fired before `tracer_init`, or a restart path calling `tracer_init` twice without deinit.
- In-game/runtime effect: Crash, leak, or silently missing tracers, depending on implementation guards.
- Suggested fix: One comment line stating required ordering and idempotence (or lack of it).
- How to test: Inspect `tracer_init`/`tracer_deinit`/`tracer_add` bodies for state guards; exercise double-init in a debug build under ASan/LSan.

### [S5] `float created` — epoch/unit unstated, precision loss over long sessions possible — Severity: Low (suspected); Category: numeric precision; Location: line 33
- Evidence: `float created;` with no comment.
- Why wrong: If `created` is an absolute timestamp in seconds since process start, float32 resolution degrades with uptime (ULP ≈ 2 ms at ~4.5 h, ≈ 8 ms at ~18 h); subtracting it from a similarly-large "now" to get tracer age yields quantised lifetimes. If it is instead an age/countdown or a wrapped clock, there is no issue — the header does not say.
- Trigger/specific case: Multi-hour session, tracer lifetime comparable to the ULP at that uptime.
- In-game/runtime effect: Tracers expiring a frame early/late or flickering; cosmetic only.
- Suggested fix: Comment the epoch/unit; consider storing age-remaining or a double/`uint32_t` tick if absolute.
- How to test: Find where `created` is written/read in `tracer.c` and what clock feeds it.

## Gameplay / physics / feel risks
No physics or gameplay logic exists in this header, so no direct dt-dependence, tunnelling, or collision risk originates here. Indirect risks are cross-referenced only: direction-vs-velocity ambiguity in `tracer_add` (S1) affects trail speed/length feel; `type` numbering (S2) affects per-weapon tracer appearance; minimap axis naming (S3) affects positional readability of shots on the minimap. Whether tracers are purely visual or feed hit detection cannot be determined from this file — `struct Tracer` stores a `Camera_HitType hit`, suggesting the hit result is captured at creation; the `tracer.c` audit must confirm tracers never influence damage.

## Suggestions (not bugs)
1. Move `struct Tracer` into `tracer.c` and forward-declare `struct Player`: grep shows `struct Tracer` is used only in `tracer.c` (lines 54, 88, 107, 143, 173, 204) plus this header, so exposing the layout forces every includer (hud.c, main.c, player.c, weapon.c, smoke_ext_turrets.c) to also parse `aabb.h`/`player.h`/`camera.h` and creates needless circular-include risk. Benefit: faster builds, freer internal refactoring. Risk/effort: low; only breaks hypothetical external field access, of which grep shows none.
2. Document each prototype in the style of the existing line-41 comment (units, coordinate space, valid ranges, nullability, lifecycle) — resolves S1/S3/S4 at near-zero cost. Risk: comments must be verified against `tracer.c`, not guessed.
3. Tighten types: `bool large` instead of `int` (the codebase already uses `bool`, e.g. aabb.h:57); `float o[3]` (documentation value despite decay) and `const struct Player* p` in `tracer_pvelocity` if the implementation only reads the player — verify in `tracer.c` before applying. Benefit: call-site readability, accidental-mutation prevention. Risk: low.
4. Align definitions with prototypes: change `tracer_render()` (tracer.c:131) and `tracer_init()` (tracer.c:203) to `(void)` to match lines 40/43 and silence `-Wstrict-prototypes`-style warnings on older C standards. Benefit: consistency. Risk: none.
5. Portability hardening if ever included from C++: wrap declarations in `extern "C"` guards, and consider a less collision-prone guard name than `TRACER_H`. All six current includers are `.c` files, so this is purely preventive. Risk/effort: trivial, but do not add speculatively if the project is C-only by policy.

## Cross-file checks
- `tracer.c` definition first-lines (grep): `tracer_pvelocity` :39, `tracer_minimap` :75, `tracer_add` :87, `tracer_render` :131, `tracer_submit_lights` :164, `tracer_update` :195, `tracer_deinit` :199, `tracer_init` :203 — all eight declarations defined; signatures textually match except `()` vs `(void)` for render/init. `struct Tracer` uses at :54, :88, :107, :143, :173 and `entitysys_create(&tracers, sizeof(struct Tracer), PLAYERS_MAX)` at :204 — struct used only in this TU.
- Call sites (grep): hud.c:4164 and hud.c:4316 `tracer_minimap` (5 args; note `view_z` for `minimap_y`, S3); main.c:508/1197/1977/2353/2997 render/submit_lights/init/deinit/update; player.c:1289-1290 and weapon.c:493-494 `tracer_pvelocity(o, &players[...])` then `tracer_add(players[...].weapon, ...eye.x, ...)` (calls span further lines not captured, so full arity there is unverified); smoke_ext_turrets.c:499 `tracer_add(1, mx, my, mz, fx * 48.0F, fy * 48.0F, fz * 48.0F)` (7 args, velocity-like scaled direction, literal type — S1/S2).
- `camera.h:49-54`: `struct Camera_HitType { char type; float x, y, z, distance; int xb, yb, zb; unsigned char player_id, player_section; }` — confirms the by-value member at tracer.h:29 is a complete type via the include.
- `aabb.h:53-60`: `Ray` typedef ends at :54 with a `direction` member; `aabb_intersection_ray(const AABB*, const Ray*, float*)` at :60 — confirms `Ray r;` (tracer.h:31) is complete via `aabb.h`.
- `player.h:241-243`: snippet shows `player_render(struct Player*, int)` and `player_collision(const struct Player*, Ray*, ...)` — confirms `struct Player`/`Ray` interplay; full `Player` definition not inspected (pointer-only use here).
- Includers of `tracer.h` (grep): hud.c:95, main.c:50, player.c:42, smoke_ext_turrets.c:29, tracer.c:28, weapon.c:31 — all C translation units.

## Coverage statement
Read lines 1-46 in full (the entire file, 1343 bytes) from numbered output; every block above tiles 1 to EOF with no gaps. Cross-file verification was limited to grep first-lines/snippets listed above: `tracer.c` function bodies, the multi-line `tracer_add` arguments in player.c/weapon.c, and the full `Player`/`Ray` definitions were NOT read, so implementation-side guards (null/NaN/range checks, init state, `type` consumption, `created` clock source, minimap axis semantics) could not be verified and are reported as suspected (S1-S5) rather than confirmed or cleared. No compilation or runtime test was performed.
