# Audit: src/killfeed.h

- Lines/bytes: 32 lines, 1421 bytes.
- Role: Declaration-only header for the killfeed-distance/colour feature. It defines three chat-renderer colour-code macros (`'\4'` red, `'\5'` green, `'\6'` white) and declares `killfeed_distance` (3-D eye-to-eye distance, `-1` sentinel for unknown position), `killfeed_append_distance` (bounded append of `" from N.N blocks"`), and `killfeed_text_color` (green/red/white selection from three `int` flags). All behaviour lives in `killfeed.c`; the sole caller found is the kill-packet handler in `network.c`.
- Overall risk verdict: **Low.** No executable code, no storage, no GL/resource handling in this file, so no direct crash/memory bug originates here. The real exposure is contract quality: preconditions (NUL-termination, finiteness, flag precedence) are under-specified relative to what the implementation and caller actually do, which produces one confirmed observable UI inconsistency (F2: an own team/weapon-change line gets white words but a red side bar), four suspected/latent items (S1, S4, S5, S6), and leaves one latent out-of-bounds read (S5) if a future caller trusts the "truncating rather than overflowing" promise literally. The colour macros themselves are correct against `hud.c:1746-1748`.

## Block-by-block coverage

| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-2 | Include guard | `#ifndef KILLFEED_H` / `#define KILLFEED_H` | OK; unique in tree, no C++ includer in `src` |
| 3-5 | Include | `#include <stddef.h>` for `size_t` | OK, correct and minimal |
| 6-10 | Colour macros | `KILLFEED_COLOR_RED/GREEN/WHITE` = `'\4'/'\5'/'\6'`, said to match palette in `hud.c` | Verified vs `hud.c:1746-1748` (`\4` red, `\5` green, `\6` white); magic coupling, see Suggestions |
| 11-18 | Doc: `killfeed_distance` | Defines distance as straight line between eye positions; `-1` if either eye at origin | Overstates exactness, see S4; NaN/Inf unspecified, see S1 |
| 19-21 | Decl: `killfeed_distance` | Six `float` coords (killer xyz, victim xyz) -> `float` | OK; symmetric, so killer/victim swap is harmless |
| 22-25 | Doc+decl: `killfeed_append_distance` | `void (char* line, size_t size, float distance)`; appends suffix, truncating; negative appends nothing | S1, S5 (ex-F1), S6 (ex-F3) |
| 26-30 | Doc+decl: `killfeed_text_color` | `char (int, int, int)`; green = local made kill, red = local killed, white otherwise/team-or-weapon change | F2 (precedence unspecified; own team/weapon change: white words, red bar) |
| 31-32 | Guard close | Blank line, `#endif` | OK |

## Confirmed bugs

### [F2] Colour precedence for overlapping flags is unspecified, and text vs side-bar disagree on own team/weapon change — Severity: Low; Category: logic / UI consistency; Location: lines 26-30
- Evidence: `green for a kill the local player made and red when the local player was the one killed. Team and weapon changes ... stay white.` — no ordering when several flags are true.
- Why wrong: Implementation resolves overlap as team-change > red > green (`killfeed.c:25-27`), but the caller's side-bar colour (`network.c:1233-1237`, comment: "follows the same rule as its words") checks `local_made_kill` (green) then `local_was_killed` (red) and never consults the team-change flag. Note the originally claimed self-kill case does NOT occur: `local_made_kill` at `network.c:1194` requires `p->player_id != local_player_id`, so suicide/fall gives made=0, killed=1, i.e. red words and red bar, consistent. The reachable overlap is killed+team-change: for a team/weapon change `player_id` is the changer (`network.c:1215-1216` prints `players[p->player_id].name` "changed teams/weapons"), so an own change sets `local_was_killed=1` and `team_or_weapon_change=1` (and `local_made_kill=0`).
- Trigger/specific case: Local player changes team or weapon/class.
- In-game/runtime effect: Words render white (team-change wins in `killfeed_text_color`) while the side bar renders red (killed wins in the caller), falsely signalling a death. Self-kills are not affected.
- Suggested fix: State precedence in this header (e.g. "team/weapon change > local killed > local made kill") and have the caller check the team-change flag first for the bar, or derive the bar colour from the same `killfeed_text_color` result instead of re-implementing the decision.

## Suspected issues / needs runtime test

### [S1] NaN / Inf / huge coordinates are outside the documented contract — Severity: Low (suspected); Category: edge case / untrusted input; Location: lines 17-24
- Evidence: Header specifies only the `-1` origin sentinel and "negative distance appends nothing"; nothing about non-finite inputs or results.
- Why suspect: Implementation: an eye containing NaN passes the all-zero validity test (`killfeed.c:10-11`, NaN `!= 0`), yielding NaN distance; the caller (`network.c:1230`, `distance >= 0.0F`) and append (`killfeed.c:32`, `!(distance >= 0.0F)`) both suppress NaN, so that path is safe by accident rather than by contract. Inf (or finite-but-huge coordinates whose squared deltas overflow `float` in `killfeed.c:21`) yields `+Inf`, which *passes* `>= 0` and is formatted as `" from inf blocks"`. Whether a server packet can actually drive an eye position to Inf/huge values was not verified in this audit.
- How to test: Unit-call `killfeed_distance`/`killfeed_append_distance` with NaN, `INFINITY`, and `1e30f` coordinates; separately, check whether position-packet parsing sanitises non-finite floats before they reach `physics.eye`.
- Suggested fix: Document "non-finite input or result appends nothing" and enforce `isfinite(distance)` in append (and/or return `-1` from distance).

### [S4] Documented "path the bullet took" / cross-client agreement overstates what is measured; origin sentinel conflates "unknown" with a real position — Severity: Low (suspected); Category: documentation / gameplay feel; Location: lines 11-18
- Evidence: `the straight line between the two eye positions, which is the path the bullet took ... it is the same measure ZeroSpades prints in its hit log, so the two clients agree on the number. Returns -1 when either eye is still at the origin`.
- Why suspect: The caller samples `physics.eye` at kill-packet handling time (`network.c:1225-1229`), not at shot time, and eye-to-eye is not eye-to-hit-point (head/body/leg, spread, movement during flight and latency all shift it), so the printed tenth-of-a-block precision implies more accuracy/agreement than the inputs support. Separately, the `-1` sentinel treats an eye at exactly `(0,0,0)` as "no data" and, conversely, cannot detect a *stale* non-origin eye (e.g. position from before a respawn/teleport if not reset); whether eye positions are reset on respawn/disconnect was not verified. Header wording "still at the origin" also does not say all three components must be zero (implementation requires all three, `killfeed.c:11`), so an eye at `(0, y, 0)` is valid — a reader could easily implement/test the wrong predicate.
- How to test: Compare printed distance against a known surveyed shot at a stationary target from a tower; kill a just-joined/respawned player before their first position update and check no distance (or a bogus map-sized one) is printed.
- Suggested fix: Reword to "current eye-to-eye separation when the kill packet is processed, approximate"; state "all three components zero" explicitly.

### [S5] (ex-F1) Append contract omits the NUL-termination precondition its implementation relies on — Severity: Low (suspected, latent); Category: contract / latent memory safety; Location: lines 22-24
- Evidence: `/* Appends " from 42.5 blocks" to a kill line, truncating rather than overflowing. */ void killfeed_append_distance(char* line, size_t size, float distance);`
- Why wrong: The comment promises truncation instead of overflow and takes an explicit `size`, which invites passing any bounded buffer. It never states that `line` must already be NUL-terminated *within* `size`, that `size` is total capacity including the terminator, or what `NULL`/`size==0` do. The implementation (`killfeed.c:32,35`) handles `NULL`/`0` but then calls unbounded `strlen(line)`, so a non-terminated buffer of length `size` is read past its end before any bound is applied.
- Trigger/specific case: A future caller passes a fixed-size, fully-filled, unterminated name/line buffer (e.g. filled by `memcpy`/`strncpy`) trusting the documented bound.
- In-game/runtime effect: None today — the only caller (`network.c:1231`) passes `m, sizeof(m)` (`char m[256]`, `network.c:1186`) where `m` was just `snprintf`-filled, so it is terminated. Latent OOB read (crash/info-dependent truncation point) for future callers only.
- Suggested fix: Document the precondition, e.g. "`line` must be NUL-terminated within `size` bytes; `size` includes the terminator; `NULL` or `size==0` is a no-op", and preferably harden the implementation with `strnlen(line, size)` and bail if it returns `size`.

### [S6] (ex-F3) "Truncating" append can emit a misleading partial distance — Severity: Low (suspected, latent); Category: UI correctness; Location: lines 22-23
- Evidence: `Appends " from 42.5 blocks" to a kill line, truncating rather than overflowing.`
- Why wrong: Truncation is character-wise, not all-or-nothing. The implementation formats the suffix then `strncat`s as much as fits (`killfeed.c:34-37`), so a nearly-full line gets a prefix of the number. The header mandates this behaviour rather than forbidding it.
- Trigger/specific case: Not demonstrated for the current caller: `m` is `char[256]` (`network.c:1186`), so a normal suffix (~18 chars) is only cut if the formatted kill line already exceeds ~237 chars, which would require very long player names (maximum name length not verified). The behaviour also matches the header's literal "truncating" wording, so this is a design flaw rather than a contract violation. Separately, a very large finite distance (see S1) whose `%.1f` expansion exceeds the implementation's 32-byte suffix buffer is itself truncated before appending.
- In-game/runtime effect: If triggered, player reads a wrong, much smaller distance (or a dangling `" from 42."`) instead of no distance — worse than omitting it, since the feature's purpose is the number.
- Suggested fix: Change the contract to "appends the whole suffix, or nothing if it does not fit" (`if (used + strlen(suffix) + 1 > size) return;`), and note the maximum representable distance.

## Gameplay / physics / feel risks

No physics is implemented in this header. Feel risks are the UI ones already filed: white-words/red-bar own team/weapon-change lines (F2), potentially misleading partial distances if a line ever nearly fills its 256-byte buffer (S6), possible `"from inf blocks"` (S1), and over-precise `%.1f` presentation of an approximate, packet-time eye separation (S4). Distance itself is frame-rate independent (computed once per kill packet, not per frame), and 3-D rather than ground-projected, so tower/rooftop shots are not understated — that design choice in lines 11-15 is sound.

## Suggestions (not bugs)

1. Use `int` flags -> `_Bool`/`bool` (or an enum for the colour outcome) in `killfeed_text_color` (line 30): documents boolean intent at call sites (it would not reject non-boolean ints -- they convert to true -- and would not by itself resolve the F2 precedence). Benefit: clarity; risk/effort: trivial, one caller.
2. Replace the `-1` sentinel with `bool killfeed_distance(..., float* out)` or document that `-1` is the only negative ever returned: prevents a future negative-distance bug being silently treated as "unknown". Benefit: robustness; effort: small.
3. Share palette constants with the renderer instead of duplicating `'\4'/'\5'/'\6'` (lines 7-9) (palette verified at `hud.c:1746-1748`). Benefit: single source of truth; effort: small header move.
4. Note in the header that the colour macros are `char` codes for `%c`, not strings, so nobody tries `KILLFEED_COLOR_RED "text"`. Benefit: avoids a confusing compile error; effort: one comment line.
5. Optionally mark `killfeed_distance`/`killfeed_text_color` as pure/const via compiler attributes if the project uses them elsewhere. Benefit: negligible (once per kill); effort: trivial — skip if not house style.

## Cross-file checks

One batched grep over `/mnt/data/game_src_audit/src` for `killfeed_distance`, `killfeed_append_distance`, `killfeed_text_color`, `KILLFEED_COLOR`, `killfeed` (with context), consulted to judge this header's contracts:
- `src/killfeed.c:5,10-38` — implementation: all-zero eye test, `sqrtf` of squared deltas, colour precedence team>red>green, NULL/0/NaN guards, 32-byte suffix, unbounded `strlen`, partial `strncat`. Basis for F2, S1, S4-S6.
- `src/network.c:63,1195-1205,1223-1238` — sole caller: flag derivation (`local_made_kill` at :1194 excludes self-kills; `player_id` is the changer at :1215-1216), `char m[256]` at :1186, distance gating (setting on, not self-kill, not team/class change), `distance >= 0` check, append into `snprintf`-filled `m`, and the side-bar colour at :1233-1237, which ignores the team-change flag. Basis for S5 (currently safe), F2, S1, S4, S6.
- `src/hud.c:1725,1742-1748` — chat colour codes 1..7; `'\4'` red, `'\5'` green, `'\6'` white (reset), verifying lines 7-9 and resolving ex-S3.
- `src/config.c:41,464,713,2519-2526`, `src/config.h:156`, `src/main.c:2666` — `settings.killfeed_distance` is a same-named config toggle (default on, 0/1), unrelated to the function; noted to avoid conflating them. No issue.
- `src/CMakeLists.txt:217` — `killfeed.c` is in `CLIENT_SOURCES`; header is reachable in the client build.

## Coverage statement

Read all 32 lines / 1421 bytes of `src/killfeed.h` (lines 1-32) with line numbers. Cross-file evidence is limited to the grep snippets listed above; I did not read `killfeed.c`, `network.c`, or `hud.c` in full. Verified in pass 1: the `hud.c` palette mapping (`hud.c:1746-1748`), that no C++ TU in `src` includes this header (only `killfeed.c`/`network.c`), and that the caller's buffer is `char m[256]` (`network.c:1186`). Not verified: whether network position parsing rejects non-finite/huge coordinates (S1); whether eye positions are reset on respawn/disconnect/join (S4); and maximum player-name length, which determines whether S6 can trigger with a 256-byte buffer. No runtime testing was performed.

## Verification pass 1
- Source lines re-read: 32; findings checked: 7 (F1-F3, S1-S4); corrections: 10 -- (1) verdict/counts: two observable inconsistencies -> one confirmed (F2) + four suspected (S1,S4,S5,S6); (2) coverage-table verdict refs updated; (3) F2 self-kill claim removed and finding narrowed to own team/weapon change (see below); (4) F1 downgraded to S5; (5) F3 downgraded to S6 with `char m[256]` reachability caveat; (6) S2 removed; (7) S3 removed, palette verified; (8) gameplay section suicide claim fixed; (9) Suggestion 1 corrected (bool does not reject non-boolean ints); (10) cross-file/coverage statements updated (`hud.c:1746-1748` palette, `network.c:1186,1194,1215-1216,1233-1237`).
- False positives removed/downgraded: F2's self-kill sub-claim (false: `network.c:1194` excludes victim==local from `local_made_kill`, so suicide is red/red); F1 -> S5 (latent future-caller only, sole caller safe); F3 -> S6 (documented truncation, trigger not demonstrated with 256-byte buffer); S2 removed (no C++ files/includers in `src`, only `killfeed.c`/`network.c` include the header, `KILLFEED_H` unique in tree); S3 removed (palette verified correct: `hud.c:1746-1748` maps \4 red, \5 green, \6 white).
- Missed findings added: None. Block-by-block re-scan (guard, include, macros, three declarations/docs) found no other real bug; remaining edge cases are already covered by S1/S4-S6.
- Coverage fixes: None to ranges -- table already tiles 1-32 contiguously (1-2,3-5,6-10,11-18,19-21,22-25,26-30,31-32); only verdict-column references corrected as above.
- Remaining unverified: whether position-packet parsing sanitises non-finite/huge coordinates (S1); whether eye positions reset on respawn/disconnect/join (S4); maximum player-name length vs the 256-byte caller buffer (S6 reachability).
