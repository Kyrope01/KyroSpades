# Audit: src/grenade.h

- Lines/bytes: 57 lines, 2108 bytes.
- Role: Client projectile interface for this KyroSpades fork. It defines the in-flight `Grenade` state (team/owner, special-kind flags, fuse/timestamp, current/previous position, velocity), reserved thrower IDs for Tower Defense boss projectiles, RPG rocket tuning constants, and the init/add/update/render API implemented elsewhere.
- Overall risk verdict: **Low-to-moderate.** No executable code, allocation, or memory operation exists in this header. The material risks are contract risks: it is not self-contained, `owner_id` is overloaded with non-player sentinel IDs without a stated bounds invariant, projectile kind is three independent flags with no exclusivity rule, and rocket speed implies one block of travel per tick. The strongest remaining suspected issue is S2 (a head+rocket flag combination); the sentinel IDs are in-bounds for `players[PLAYERS_MAX=256]` (verified in pass 1).

## Block-by-block coverage

| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-19 | Blank line, GPL license/provenance | Copyright 2017-2020 ByteBit, KyroSpades | OK; original project header with later TD/RPG additions below, not a vendored library |
| 20-22 | Include guard | `GRENADE_H` guard | OK; see Suggestion 5 |
| 23-29 | Boss thrower sentinels | Documents bolt/head boss projectiles; defines IDs 254/255 | OK; in-bounds vs `PLAYERS_MAX=256`; see Suggestion 2 |
| 30-36 | Rocket constants | Speed 60, gravity 0.138, range 300, with behaviour comment | S3, Suggestion 2 |
| 37-49 | `struct Grenade` | 5 `unsigned char` fields, fuse/creation floats, `pos`, `prev_pos`, `velocity` | F1, S2, S4 |
| 50-55 | API declarations | `grenade_init/deinit/add/update/render` prototypes, correctly using `(void)` | OK as declarations; contract gaps in Suggestion 2 |
| 56-57 | Blank line, `#endif` | Closes guard | OK |

## Confirmed bugs

### [F1] Header is not self-contained: embedded `Position`/`Velocity` are never declared — Severity: Low; Category: build/portability

- Location: lines 46-48; no `#include` anywhere in lines 1-57.
- Evidence: `struct Position pos;` / `struct Position prev_pos;` / `struct Velocity velocity;`
- Why wrong: These are by-value members, so complete types are required at the point of definition. Including `grenade.h` first, or alone in a new translation unit, is a compile error; correctness silently depends on every includer including the defining header first. Cross-checks show the types are defined in `player.h` (lines 112-114 and 170-172, as members of a larger struct) and only three files include `grenade.h` (`grenade.c:29`, `main.c:53`, `network.c:35`), none of them `player.h`, so no direct include cycle was found.
- Trigger/specific case: A new `.c` file, test, or tool that includes `grenade.h` before `player.h`.
- In-game/runtime effect: None at runtime; build breakage and include-order fragility only.
- Suggested fix: Add `#include "player.h"` after the guard, or preferably move `Position`/`Velocity` into a small common-types header included by both. Verify no indirect cycle when doing so.

## Suspected issues / needs runtime test

### [S2] Projectile kind is three independent flags with no exclusivity or per-kind fuse rule — Severity: Medium; Category: logic/state machine (suspected)

- Location: lines 41-44.
- Evidence: `unsigned char acid; unsigned char head; unsigned char rocket;` with no invariant stated.
- Why suspected: Three booleans admit 8 combinations in the type (the sole network constructor's `else if` chain at `network.c:1297-1305` makes acid+head unreachable, but head+rocket is reachable as shown below), and consulted code prioritises them inconsistently: model choice checks head, then rocket, then acid (`grenade.c:68-72`), movement checks rocket first (`grenade.c:190-191`), and network conversion to rocket is suppressed by acid but not by head (`network.c:1311`: `if(p->fuse_length < 0.0F && !grenade.acid)`). So a boss-head packet (ID 255) carrying a negative wire fuse would become head+rocket: rendered as a head, moved as a rocket, airbursting on the rocket timer instead of "burst[ing] as a grenade" (line 27). Symmetrically, an acid projectile retains a negative fuse (conversion suppressed; network validation at `network.c:1274` caps fuse above at 60 but sets no lower bound), and the burst test at `grenade.c:339` is then true on the first update, before any movement (the move is in the `else if` at `grenade.c:351`), so the pool lands at the spawn point rather than on impact — which may or may not be intended. Whether the server ever sends these combinations was not verifiable from this header or the snippets.
- Trigger/specific case: Thrower 255 with `fuse_length < 0`, or a spitter/boss bolt with negative fuse where a timed pool was expected.
- In-game/runtime effect: Wrong movement model, wrong burst type/timing for boss projectiles; feature silently behaving as a different projectile kind.
- Suggested fix / how to test: Capture/log server values for thrower 254, 255, and spitter packets (fuse sign per kind). Then either replace the flags with one `kind` enum (normal/acid/head/rocket) or document and assert exclusivity in `grenade_add`, including the fuse sign/magnitude contract per kind.

### [S3] Rocket speed implies one block per tick: corner clipping and tick-rate coupling — Severity: Low; Category: gameplay/physics (suspected)

- Location: lines 30-36.
- Evidence: `#define GRENADE_ROCKET_SPEED 60.0F` and "a straight cruise a block a tick"; range/speed gives a 5.0 s lifetime.
- Why suspected: Verified in pass 1: the fixed step really is 1/60 s (`main.c:2961,2973`), and `grenade_rocket_move` (`grenade.c:156-187`) tests only the endpoint cell for world collision (`grenade_clipworld(floor(pos))` at 174-176), while the boss-ball test takes the from/to segment (`grenade.c:120-125,171`). At exactly one block per step an axis-aligned rocket cannot step over a one-block-thick wall (a length-1 interval always contains a sample at step 1, and diagonal flight has a smaller per-axis step), so the original tunneling claim was overstated. What remains: corner/single-block grazes can enter and leave a cell between endpoints undetected, gravity raises the vertical step marginally above one block late in a straight-down flight (added speed 0.138*5=0.69 blocks/s, step ~1.011), and "a block a tick" silently assumes the 60 Hz step. The constants are used with a `/ 32.0F` scaling at both consulted sites (`grenade.c:167`, `network.c:1319-1323`, undone by `* dt * 32.0F` at `grenade.c:168-170`), a unit convention the header never states; a future use omitting it would be 32x too fast. Gravity arithmetic is consistent with a light bow only under that convention: 0.138 blocks/s^2 over 5 s drops about 1.73 blocks.
- Trigger/specific case: Rocket grazing a block corner / single isolated block at varied sub-block offsets; long straight-down flight at a one-block floor; or a physics-step change.
- In-game/runtime effect: Occasional corner hits passing through, rare floor skip late in a dive, or range/airburst feel changing with tick rate. Note "range" is really a 5 s timer, so angled shots airburst after 5 s regardless of horizontal distance travelled.
- Suggested fix / how to test: In-game test matrix against single blocks/corners and floors at several angles and offsets; consider substepping or a swept cell test in `grenade_rocket_move`. Document speed/gravity units and the `/32` velocity convention in the header, and tie the comment to the actual step rate.

### [S4] `created` is a float absolute timestamp; precision and epoch undocumented — Severity: Low; Category: timing/edge case (suspected)

- Location: lines 44-45.
- Evidence: `float fuse_length; float created;` with no unit/epoch comment.
- Why suspected: `grenade_add` sets `g->created = window_time()` (`grenade.c:86`) and burst uses a float subtraction (`grenade.c:339`). Verified in pass 1: `window_time()` returns `float` (`window.h:172`; the GLFW build returns `glfwGetTime()`, `window.c:457-459`, i.e. seconds since init cast to float). Float spacing is about 0.00024 s at 1 h, 0.0078 s at 1 day, 0.0625 s at 1 week, and 0.25 s at 30 days, so fuses quantise (and can fire a tick early/late) in long sessions. The SDL build's epoch was not fully read, but it is likewise a float seconds counter. The sole construction site zero-initialises unspecified fields via a designated initializer (`network.c:1281-1284`) and `grenade_add` sets `created`/`prev_pos` (`grenade.c:86-87`), so uninitialised-field risk looks mitigated for current callers.
- Trigger/specific case: Multi-day client uptime, then any grenade/rocket.
- In-game/runtime effect: Fuse timing jitter growing with uptime; worst case visibly early/late bursts.
- Suggested fix / how to test: Check `window_time()` origin/type; simulate by stubbing a large start time and measuring burst error. Prefer storing a double timestamp or a remaining-fuse countdown decremented by `dt`.

## Gameplay / physics / feel risks

- S3 is the main feel risk (corner/single-block clipping at one block per tick, tick-rate coupling, range-as-timer on angled shots).
- S2 can silently swap a boss head's movement/burst behaviour.
- Interpolation support looks correctly contracted: `prev_pos` (line 47) is initialised to `pos` on add (`grenade.c:87`) and snapshotted per tick (`grenade.c:337`), with render blending at `grenade.c:261-263`; no streak-from-origin risk found for the sole add path (`network.c:1326`).
- No dt/frame-rate term is defined here; `grenade_update(float dt)` is called with a fixed step (`main.c:2973`), but the header does not state dt units or valid range (Suggestion 2).

## Suggestions (not bugs)

1. **Encode kind as an enum and assert sentinel bounds.** One `unsigned char kind` removes invalid combinations (S2) at zero size cost, since the five `unsigned char` fields already incur 3 bytes of padding before `fuse_length` (assumed layout: size 52, offsets fuse 8, created 12, pos 16, prev_pos 28, velocity 40, given 3-float `Position`/`Velocity`). Risk/effort: touches all flag readers; moderate churn, low risk with compiler checking.
2. **Document the API contract.** That `owner_id` may be a `GRENADE_THROWER_BOSS_*` sentinel rather than a player (its line-40 comment says only "player who threw it", though lines 24-27 state the exception) and that a rocket's `fuse_length` is the derived range/speed airburst timer despite the line-43 "no fuse" comment (`network.c:1316`, burst test `grenade.c:339`); units for speed/gravity/range/dt/`created`, the `/32` stored-velocity convention, `grenade_add` ownership (sole caller passes a stack object, `network.c:1326`, so it must copy; it also mutates `created`/`prev_pos`, hence the non-const pointer), non-null requirement, and init/deinit ordering/idempotency. Benefit: prevents S2/S3-class misuse. Risk/effort: comment-only, negligible.
3. **Make `grenade_add` take `const struct Grenade*`** by applying `created`/`prev_pos` fixups to the stored copy instead of the caller's object. Benefit: clearer ownership, prevents caller-visible mutation. Risk/effort: small change in `grenade.c`, needs its audit.
4. **Guard the layout if it ever matters.** No serialisation of `struct Grenade` itself was found (wire uses a separate `PacketGrenade`, field-wise construction at `network.c:1281`); keep it that way, or add `_Static_assert`s on size/offsets before any `memcpy`/file use, since padding bytes are indeterminate. Benefit: avoids ABI/padding bugs. Risk/effort: negligible.
5. **Namespace the include guard** (e.g. `KYROSPADES_GRENADE_H`) and consider `extern "C"` guards only if a C++ translation unit ever includes it; current includers are C. Benefit: avoids collision with another `grenade.h`. Risk/effort: trivial, but only worth bundling with other edits.

## Cross-file checks

One batched grep pass over `src/` (excluding this header) for the sentinel/rocket macros, API names, `struct Grenade`, `owner_id`, kind flags, `fuse_length`/`created`, `prev_pos`, `Position`/`Velocity` definitions, `memcpy`/`sizeof` uses, `PLAYERS_MAX`, and includers of `grenade.h`. Snippets actually relied on:

- `grenade.c:59-72` model priority head/rocket/acid (S2); `77-88` deinit/init/`entitysys_create(...,32)` and `grenade_add` setting `created`/`prev_pos` (S4, interpolation); `156-159`, `189-192` rocket move dispatch (S2/S3); `167` gravity `/32` use (S3); `252-254` in-water check; `257-263` render interpolation; `332-340` prev-pos snapshot and fuse burst test (F2/S2/S4); `361` acid branch existence; `395-400` owner-attribution player indexing; `437` update definition.
- `network.c:1265-1266` `PacketGrenade` size check; `1274` fuse finiteness/cap validation (condition truncated in snippet); `1270-1271` `player_id >= PLAYERS_MAX` rejection; `1281-1284` designated-initializer construction incl. `players[p->player_id].team`; `1297-1316` sentinel handling (team overwritten to `TEAM_2`), acid/head setting, negative-fuse rocket conversion and fuse override (S2); `1319-1326` rocket velocity `/32` scaling and sole `grenade_add` call.
- `main.c:509, 1982, 2354, 2973` render/init/deinit/update call sites and fixed-step argument (S3); `main.c:1319-1326`, `hud.c:4933-4957` `PacketGrenade` construction (not `struct Grenade`).
- `player.h:112-117, 170-174` `Position`/`Velocity` definitions (F1, layout); `player.h:185` analogous `prev_pos`.
- Pass-1 checks: `player.h:32-34` `PLAYER_ID_SERVER 255`, `PLAYERS_MAX (PLAYER_ID_SERVER+1)` = 256; `players[PLAYERS_MAX]` at `player.h:199`/`player.c:303`; `PacketGrenade.player_id` is `unsigned char` (`network.h:273-274`), so 254/255 index in-bounds and the pre-sentinel `players[p->player_id].team` read at `network.c:1282` is safe (and overwritten at 1299/1302). `PHYSICS_STEP_TIME` is 1/60 (`main.c:2961`); `window_time()` returns float seconds (`window.h:172`, `window.c:457-459`); rocket world collision is endpoint-only while the boss-ball test is segment-based (`grenade.c:120-125,171-176`).
- No `memcpy`/`sizeof` serialisation of `struct Grenade` found; only `entitysys_create` sizing at `grenade.c:82`.

## Coverage statement

Read every line of `src/grenade.h`, lines 1-57 of 57 (2108 bytes), in full. Cross-file evidence is limited to the grep snippets listed above; no other file was read in full. Not verified: server fuse values per projectile kind (decides S2), the SDL `window_time()` epoch in full, entity-system copy/growth semantics, and init/deinit idempotency. (`PLAYERS_MAX`/`players[]` extent, packet `player_id` type/validation, rocket collision method, `PHYSICS_STEP_TIME`, and `window_time()` type/epoch were verified in pass 1.) Findings depending on those are labelled suspected with a test, not asserted.

## Verification pass 1
- Source lines re-read: 57; findings checked: 6 (F1-F2, S1-S4) plus 5 suggestions; corrections: (1) F2 downgraded from confirmed bug to Suggestion 2 — documentation incompleteness only, exceptions already stated at lines 24-27/30-33 and mitigated at call sites; (2) S1 removed (see false positives); (3) S2 narrowed/strengthened — acid+head unreachable via `network.c:1297-1305` else-if chain, acid with negative fuse bursts pre-move at spawn (`grenade.c:339,351`), no fuse lower bound in validation (`network.c:1274`); (4) S3 narrowed and severity Medium->Low — axis-aligned/diagonal flight at step 1 cannot skip a one-block-thick wall, remaining risk is corner/single-block clipping and ~1.011-block vertical step late in a dive; 60 Hz step and endpoint-only world collision verified (`main.c:2961`, `grenade.c:174-176`); (5) S4 kept, `window_time()` verified float seconds since init in GLFW build (`window.h:172`, `window.c:457-459`); (6) header verdict, coverage-table IDs, cross-file checks and coverage statement updated for consistency. F1 and Suggestions 1,3,4,5 verified unchanged (layout size 52/offsets recomputed correct).
- False positives removed/downgraded: S1 removed — `PLAYERS_MAX=256` (`player.h:32-34`), `players[256]` (`player.h:199`), `player_id` is `unsigned char` (`network.h:274`) with `>= PLAYERS_MAX` rejection (`network.c:1270`), sentinel team overwritten (`network.c:1299,1302`), so no OOB read; F2 downgraded to suggestion (above).
- Missed findings added: none (header re-scanned block by block; no other reachable defect found in 57 lines).
- Coverage fixes: none needed — table already tiles 1-57 contiguously; only finding-ID references in rows 23-29/30-36/37-49 updated.
- Remaining unverified: server fuse sign per projectile kind (S2 trigger), SDL `window_time()` epoch details, entity-system copy/growth semantics, init/deinit idempotency.
