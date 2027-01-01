# Audit: src/damagenumbers.h
- Lines/bytes: 59 lines, 2622 bytes.
- Role: Public interface for floating client-side damage indicators (adapted from ZeroSpades) plus a server-authoritative "Damage Markers" extension (aosprotocol 0x20). It declares lifecycle (`init`/`clear`), two registration entry points (local estimate with world position; server amount without position), a mode toggle, per-frame `update(dt)`, camera-matrix capture, and HUD-space `render`. No types, constants, or executable code are defined here, so all findings are interface-contract, documentation, and portability issues; runtime behaviour lives in `damagenumbers.c` (audited separately).
- Overall risk verdict: **Low in this file itself.** No memory/GL/logic code to break. The material risks are contract gaps that push unchecked values and lifecycle ordering/reset obligations onto callers and the implementation without stating them. Verification grep of the implementation disproved the former S1 (server id is bounds/connected-checked) and downgraded S2 (clear/init do not reset the authoritative flag, but observed network transition sites do); remaining suspected items S2-S5 are Low.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-18 | License banner | GPLv3 notice | OK |
| 19-22 | Include guard open | `#ifndef/#define DAMAGENUMBERS_H` | OK; no `stdbool.h` pulled in (F1) |
| 23-27 | Feature overview comment | Client-side estimate, server authoritative for HP | OK |
| 28-30 | `damagenumbers_init/clear` decls | Lifecycle, no doc comment | Semantics unspecified (F3, S2) |
| 31-36 | `damagenumbers_add` + doc | Register local hit: victim, damage, world xyz; merging within a window | `victim_id` contract inaccurate/incomplete (F2); no input preconditions (F3, S4) |
| 37-43 | `damagenumbers_add_server`, `damagenumbers_set_server_authoritative` + doc | Server amount (negative = heal); estimate suppressed while authoritative | Uses `bool` without including `<stdbool.h>` (F1); no id/amount range stated (F2; impl bounds-checks id); "estimate below" points the wrong way (F2) |
| 44-45 | `damagenumbers_update(dt)` | Advance/expire indicators | Unit and valid range of `dt` unstated (F3, S4) |
| 46-53 | `damagenumbers_capture_camera` + doc | Snapshot view/projection globals; exactly once/frame after camera finalised | Well specified; never-captured guarded in impl; stale-matrix case unstated (S3) |
| 54-58 | `damagenumbers_render` + doc | 2D draw during HUD ortho pass | Well specified; ordering vs `update` unstated (S3) |
| 59 | `#endif` | Guard close, no trailing comment | OK |

## Confirmed bugs
### [F1] Header is not self-contained: `bool` used without `<stdbool.h>` — Severity: Low; Category: portability/build
- Location: line 42 (guard block lines 20-21 includes nothing).
- Evidence: `void damagenumbers_set_server_authoritative(bool authoritative);` with no `#include` anywhere in the file.
- Why wrong: In C (pre-C23) `bool` is only defined by `<stdbool.h>`; including this header first in a translation unit, or after refactoring an includer's include order, fails to compile. It currently compiles only because every includer transitively includes something defining `bool` first (verified include order: all 9 includers include other project/system headers before this one; e.g. `src/smoke_ext.c:37` after `player.h`, `src/demo.c:21` after `demo.h`).
- Trigger/specific case: new `.c` file with `#include "damagenumbers.h"` as first include; or a header-cleanup pass removing a transitive include.
- In-game/runtime effect: none today; build breakage / fragile include-order coupling tomorrow.
- Suggested fix: add `#include <stdbool.h>` inside the guard (line 22). One line, no ABI change.

### [F2] `victim_id` contract contradicts actual callers and states no valid range — Severity: Low; Category: interface contract/documentation
- Location: lines 31-35, 37-41.
- Evidence: "`victim_id` (a player index)"; server comment says "the client-side estimate below is dropped" although `damagenumbers_add` is declared *above* (line 35), not below.
- Why wrong: Cross-file grep shows `src/smoke_ext.c:406` calls `damagenumbers_add(0x100 + (int)id, damage, x, y, z)` — a synthetic non-player id namespace the header never mentions — and `src/network.c:338` passes `packet[0]`, an untrusted network byte, to `damagenumbers_add_server`. The header neither says ids are opaque merge keys (which the smoke caller assumes) nor gives a valid range / who must clamp. A maintainer trusting the doc could add a `victim_id < MAX_PLAYERS` check in `add` and silently break smoke indicators, or assume `add_server` ids are pre-validated when they are not.
- Trigger/specific case: maintenance change based on the documented contract; malformed/hostile server marker packet (see S1).
- In-game/runtime effect: none proven today; latent feature breakage and unclear validation ownership.
- Suggested fix: document ids as opaque merge keys (verified: `add` only compares/stores the id, `damagenumbers.c:94-97,136-158`, never indexes players, so `0x100+` smoke ids are safe), reserve/document the `0x100+` synthetic range (ideally a named constant, e.g. `DAMAGENUMBERS_ID_SMOKE_BASE`), state that `add_server` ids outside `[0, PLAYERS_MAX)` or not connected are ignored (verified `damagenumbers.c:187-188`), and fix "below" to "above"/name the function.

### [F3] No preconditions stated for lifecycle, `dt`, damage, or coordinates — Severity: Low; Category: interface contract/documentation
- Location: lines 28-29, 35, 41, 44.
- Evidence: `void damagenumbers_init(void); void damagenumbers_clear(void);` (no comments at all); `void damagenumbers_update(float dt);` (no unit); `damage`/`amount`/x/y/z with no range or finiteness requirement.
- Why wrong: Callers cannot tell from the header: whether `init` must precede other calls, whether re-`init` is safe, how `clear` differs from `init`, that `clear`/`init` do NOT reset the server-authoritative flag (verified `damagenumbers.c:81-92`), whether `dt` is seconds or milliseconds, or whether zero/negative damage, `INT_MIN` heal amounts, and NaN/Inf coordinates are accepted, clamped, or UB-by-contract. The one ordering contract that *is* documented (capture/render, lines 46-57) shows the intended standard; the rest is guesswork, and grep shows callers already improvising paired resets (`network.c` calls `set_server_authoritative(false)` at 2193/2319/2441/2622 separately from `clear` at 842/2233/2630).
- Trigger/specific case: new caller (demo playback, reconnect path, test harness) wiring these up from the header alone.
- In-game/runtime effect: silently suppressed or never-expiring indicators, wrong animation speed if `dt` unit is guessed wrong (see S2/S4).
- Suggested fix: 1-2 line doc per function: init-before-use, clear vs init, that neither resets the authoritative flag (or make them do so, see S2), "`dt` in seconds" (implementation age/fade are seconds) and that `update` currently applies `dt` unclamped (`damagenumbers.c:223-240`), accepted damage/coordinate ranges (see S4).

## Suspected issues / needs runtime test
### [S2] Server-authoritative flag survives `clear()`/`init()`; stuck state only via an unpaired transition — Severity: Low (suspected, downgraded from Medium); Category: stuck state / feature silently not working
- Location: lines 29, 42.
- Evidence: header never says `clear` resets the flag, and verification shows it does not: `damagenumbers_clear` (`damagenumbers.c:86-92`) only deactivates indicators, and `damagenumbers_init` (`:81-84`) only memsets indicators and clears `cached_valid`. However, observed session transitions do reset it: `network.c` calls `set_server_authoritative(false)` at 2193/2319/2441/2622 and sets it from negotiation (false if unsupported) at 1878; `demo.c:653` clear is in a seek/map-reset context, not proven demo entry. `network.c` also clears alone at 842/2233 in map/disconnect contexts.
- Why suspected: a present or future path entering demo/plain-server play without one of those network resets would drop every client-side estimate (lines 39-40) with no visible error. No such path was proven from the grep evidence, hence Low not Medium.
- How to test: trace demo-entry (not seek) for a flag reset; runtime: join marker server, go directly to demo/plain server by every UI path, shoot a player, confirm numbers appear.
- Suggested fix if confirmed: reset flag in `clear`/`init` (and state it in the header), removing reliance on paired caller resets.

### [S3] Skipped capture after a prior capture uses stale matrices (never-captured case is guarded) — Severity: Low (suspected); Category: gameplay/visual jank, ordering
- Location: lines 46-57.
- Evidence: capture "must be called exactly once per frame" and render during HUD; sole call sites `main.c:1213` (capture, gated by `settings.damage_numbers` at 1212) and `hud.c:3167` (render); ordering of `update` (`main.c:3000`, passed `step`) relative to both is undocumented. Verification: `cached_valid` starts false, `init` clears it, and projection returns false if unset (`damagenumbers.c:74,83,258-260`), so render-before-first-capture draws nothing — not origin/zero-matrix numbers as originally suspected. But `clear` does not invalidate `cached_valid`.
- Why suspected: a frame path that draws HUD without the 3D camera pass after an earlier capture (menus, demo scrub, resize, second viewport) would project indicators with stale matrices. Cannot confirm such a path from header + call-site grep alone.
- How to test: instrument/assert a per-frame capture counter in debug builds; visually check menu-over-game and demo playback.
- Suggested fix: document required call order (capture -> update -> render or actual); consider invalidating the cache in `clear`.

### [S4] Extreme/NaN inputs may poison a merged indicator — Severity: Low (suspected); Category: edge cases
- Location: lines 35, 41, 44.
- Evidence: plain `int damage/amount`, `float x/y/z/dt`, no stated clamping (F3). Verification narrows this: `add` rejects `damage <= 0` (`damagenumbers.c:133`), `add_server` rejects `amount == 0` (`:185`), and heal/hit never merge (`:193,201`). But no `isfinite`/saturating clamp was found: merged `ind->damage += damage` (`:138,194`), `heal ? -amount : amount` (`:191`, UB for `INT_MIN` at API level), and `update` applies `dt` unclamped (`age/fade` at `:238-241`, so NaN `dt` makes `fade <= 0` false and an indicator may never expire; NaN coords pass the `out[3] <= 0.0001F` and off-screen comparisons at `:269,303-304`).
- Why suspected: real callers pass weapon-table/grenade damage, a length-checked packet amount (`network.c:333-338`; exact amount width unverified), and `step`, so normal play likely never triggers this; it is an API-robustness gap, not a proven in-game bug.
- How to test: unit-call `add` with `INT_MAX` twice, `add_server` with `INT_MIN`, NaN coords, `update(NAN/-1/1e9)`; observe expiry and displayed value under UBSan.
- Suggested fix: clamp/saturate in implementation; state guarantees in header.

### [S5] `add_server` is not gated on the authoritative flag, so an unnegotiated marker could double-draw — Severity: Low (suspected); Category: interface contract / double-draw
- Location: lines 37-42.
- Evidence: header says the estimate is dropped *while* the server is sending markers, but states no precondition that `add_server` only be called when authoritative. Verification: `add` drops estimates only if the flag is set (`damagenumbers.c:130-132`), while `add_server` (`:184-188`) checks settings, non-zero amount, id range and connectedness but not `server_authoritative`; the flag is set from extension negotiation at `network.c:1874-1878` and the packet handler calls `add_server(packet[0], amount)` at `network.c:338`.
- Why suspected: a server sending a Damage Markers packet without negotiating the extension (or after a reset) would show the server number plus the client estimate for the same hit, unless packet dispatch upstream already gates this handler on negotiation — that dispatch was not verified.
- Trigger/specific case: non-negotiating/rogue server or fuzzer sending opcode 0x20 while the local player deals damage.
- In-game/runtime effect: two conflicting numbers for one hit; no crash.
- How to test: check packet dispatch for an EXT_DAMAGE_MARKERS gate; runtime: fake marker packet without negotiation while shooting a player.
- Suggested fix: ignore `add_server` when not authoritative (or document/enforce the caller precondition in the header).

## Gameplay / physics / feel risks
No physics in this file. Feel risks are indirect: stale-matrix misplacement (S3), indicators silently absent if the authoritative flag sticks via an unpaired transition (S2), and double-drawn/conflicting numbers if a server marker arrives while the flag is not set (S5; toggle timing vs in-flight hits is also unspecified). Merge window duration and indicator cap/eviction are unspecified in the header, so tuning expectations cannot be checked against it.

## Suggestions (not bugs)
1. Add `<stdbool.h>` and consider `extern "C"` guards for C++ includers — benefit: self-contained header; risk/effort: trivial.
2. Introduce named constants/typedef for id namespaces (`0x100` smoke base, max player id) instead of magic offsets at call sites — benefit: contract in one place; effort: small, touches smoke caller.
3. Document merge window, max simultaneous indicators, and overflow behaviour (impl `alloc_slot` scans for the oldest-fade slot when full, `damagenumbers.c:103-113`) — benefit: predictable behaviour under grenade/multi-hit spam; effort: comment only if implementation already does something sane.
4. State thread affinity (main thread only?) since a network packet path calls `add_server` — benefit: prevents future data-race if networking is threaded; effort: comment, or assert.
5. Rename/document `amount` sign convention at the declaration (already in comment; keep) and consider `int32_t` for wire-derived values — benefit: explicit width for protocol data; effort: small, check printf formats in implementation.

## Cross-file checks
Batched greps over `src/` for all `damagenumbers_*` symbols, includers, and implementation guard lines (file:line plus small context, no whole files read):
- `src/damagenumbers.c`: definitions at 81/86/120/130/184/223/280/286 match header signatures exactly, including `bool` at 120; includes this header at 33 after 11 other headers. Guards verified: `add_server` id range/connected check at 187-188 (disproves former S1), `add` damage<=0 at 133, `add_server` amount==0 at 185, heal/hit non-merge at 193/201, `cached_valid` projection guard at 258-260, `clear`/`init` not resetting the authoritative flag at 81-92, no `isfinite`/dt clamp found.
- Includers (9): `damagenumbers.c:33`, `demo.c:21`, `grenade.c:35`, `hud.c:102`, `main.c:87`, `network.c:60`, `player.c:49`, `smoke_ext.c:37`, `weapon.c:34` — all include other headers first (supports F1 being latent, not active).
- Callers: `weapon.c:442` and `grenade.c:418` pass player id + computed dmg + eye/hit position to `add`; `smoke_ext.c:406` passes `0x100+id` (F2, safe as merge key); `network.c:338` passes `packet[0]` to `add_server` (bounds-checked in impl); `network.c:1878` sets authoritative from `supports_damage_markers`, resets at 2193/2319/2441/2622, clears at 842/2233/2630 (S2); `demo.c:653` clears in seek/map-reset context with no flag reset in that file (S2); `main.c:1984` init, `main.c:1212-1213` capture gated by settings, `main.c:3000` update(step), `hud.c:3167` render (S3). No callers of `add`/`add_server` in `player.c` despite the include (possibly unused include there — not verified, grep only).

## Coverage statement
Read every line of `src/damagenumbers.h` (1-59 of 59, 2622 bytes) from numbered output; coverage table tiles 1-59 contiguously. Cross-file evidence is limited to batched symbol/include/guard greps listed above: full implementation bodies, caller context beyond small windows, packet amount width, packet-dispatch gating, demo-entry path, transitive `bool` definition source per includer, build C standard, and runtime behaviour were NOT fully verified, hence S2-S5 remain suspected. No other files were audited in full.

## Verification pass 1
- Source lines re-read: 59; findings checked: 7 (F1-F3, S1-S4) plus suggestions/coverage/cross-file claims; corrections: (1) verdict and coverage-row annotations updated for S1/S3 outcomes, (2) F1/cross-file includer header count 12 corrected to 11, (3) F2 fix updated with verified opaque-id and PLAYERS_MAX ignore behaviour, (4) F3 flag behaviour stated as verified not-reset and wrong dt-clamp example removed (update is unclamped), (5) S1 removed, (6) S2 evidence/severity corrected, (7) S3 zero-matrix claim corrected to stale-matrix only, (8) S4 narrowed and gameplay/cross-file/coverage sections updated to match implementation grep.
- False positives removed/downgraded: S1 removed (add_server bounds/connected-checks id at damagenumbers.c:187-188; add never indexes players by id); S2 downgraded Medium to Low (mechanism confirmed, unpaired-transition trigger unproven given network resets).
- Missed findings added: S5 (add_server not gated on authoritative flag; possible double-draw from unnegotiated marker, dispatch gating unverified).
- Coverage fixes: none to tiling (1-59 contiguous, ranges match); annotations on rows 37-43 and 46-53 updated.
- Remaining unverified: demo-entry flag-reset path, upstream packet-dispatch gating for S5, packet amount width/reachability of INT_MIN, threading, build C standard, runtime behaviour.
