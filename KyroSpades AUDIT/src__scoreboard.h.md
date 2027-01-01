# Audit: src/scoreboard.h
- Lines/bytes: 93 lines, 4097 bytes.
- Role: Header-only pure arithmetic for scoreboard layout: sizing constants, min/max/centering helpers, scroll clamping, and splitting a vertical budget between side-by-side team rows (taller team wins) and a spectator section below. Its only in-`src` caller is the HUD renderer in `hud.c`; the header comment also claims sharing with regression tests (none found under `src`, unverified elsewhere).
- Overall risk verdict: Low. Small, defensive (negative counts/offsets clamped, no allocation, no pointers), and allocation logic is mostly sound. Remaining issues are boundary float truncation (reachable at window height 1600 with spectators), header heights overflowing extremely short windows, the spectator reserve eliminating team rows in tiny windows, and a latent unreachable-via-current-caller float→int UB case.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1–6 | Include guard + header comment | Guard; states counts are real player counts, headers added by layout | OK; test-sharing claim unverified in `src` |
| 7–13 | Sizing constants | Header 24, row 19.2, text 16, section gap 32, border 1.5, intel reserve 24 (all `float` literals) | OK; S2 (unscaled vs caller scaling) |
| 14–20 | `struct scoreboard_layout` | Row counts, team height, spectator offset/height | OK; field-validity contract undocumented (Suggestions) |
| 21–28 | `scoreboard_min_int` / `scoreboard_max_int` | Branchless-style min/max | OK, no overflow possible |
| 29–32 | `scoreboard_center_offset` | `(container-content)*0.5F`; negative if content larger | OK for current constant-only callers |
| 33–38 | `scoreboard_scroll_limit` | Clamps negatives, returns `max(0,count-visible)` | OK; S1 when `visible_rows==0` |
| 39–44 | `scoreboard_scroll_start` | Clamps offset into `[0,limit]` | OK incl. `INT_MIN`/`INT_MAX` offsets |
| 45–57 | `scoreboard_layout_calculate` prologue | Clamps counts ≥0; `team_total=max(t1,t2)`; `available=top-bottom-header` (−gap−header if spectators); `capacity=floor(available/row)` | F1, S4 |
| 58–66 | Single-list / tiny-capacity branches | No spectators → all capacity to teams; no teams → all to spectators; both but `capacity<=1` → teams only | F3, F4 |
| 67–83 | Split branch | Spectators get `min(count,max(1,capacity/3))` (capped `capacity-1`), teams get the rest, leftover redistributed | OK allocation; dead code (Suggestions) |
| 84–91 | Height computation + return | `team_height=header+row*team_rows` always; `spectator_offset=team_height+gap` always; `spectator_height=header+row*spectator_rows` if any spectators else 0 | F3; phantom offset when no spectators is unused by caller (verified) |
| 92–93 | `#endif` | Closes guard | OK |

## Confirmed bugs
### [F1] Exact-fit capacity loses a row to float truncation — Severity: Low; Category: logic/edge-case; Location: line 57
Evidence: `int capacity = available > 0.0F ? (int)(available / SCOREBOARD_ROW_HEIGHT) : 0;` with `SCOREBOARD_ROW_HEIGHT 19.2F` (line 8).
Why wrong: `19.2F` is inexact (19.20000076…), so some exact-fit budgets divide to just under an integer and truncation floors them down. Verified with float32 arithmetic: `available=288.0F` (mathematically 15 rows) gives `288.0F/19.2F = 14.999999F` → capacity 14; likewise 480→24 not 25, 576→29 not 30. (96/192/384 happen to round correctly.)
Trigger/specific case: Any `top-bottom` giving such an `available` (e.g. 312 with no spectators, 368 with spectators). Reachable via the current caller: window height 1600 with ≥1 spectator gives scale=1600/600, top=1200.0F, bottom=64.0F, `available=1056.0F` (mathematically 55 rows), but `1056.0F/19.2F=54.999996F` → capacity 54 (float32-verified). Direct callers/tests passing round budgets also hit it deterministically.
In-game/runtime effect: One fewer visible row than fits, an unnecessary scrollbar/dead space at the panel bottom; possible row-count flicker between adjacent window sizes.
Suggested fix: Add a sub-pixel epsilon before truncating: `(int)((available + 0.01F) / SCOREBOARD_ROW_HEIGHT)`, and add boundary tests at 288/480/576/1056.

### [F3] Header heights exceed the container on extremely short windows; spectator header shown with zero rows — Severity: Low; Category: UI layout/edge-case; Location: lines 63–66, 85–89
Evidence: `layout.team_height = SCOREBOARD_HEADER_HEIGHT + …` unconditionally; `layout.spectator_height = spectator_count > 0 ? SCOREBOARD_HEADER_HEIGHT + … : 0.0F;` even when the `capacity<=1` branch forced `spectator_rows=0`.
Why wrong: Total content height is at least 24 (teams only) or 80 (24+32 gap+24) regardless of `top-bottom`. When `capacity==0` with spectators present, content (80) exceeds the container whenever `top-bottom < 80`; via the caller's scaling (`top-bottom = 0.71*window_height`) that is window height ≲113px, and the spectator panel extends below the screen bottom for height ≲107px. This partly contradicts the line 64–65 comment ("rather than drawing off-screen"): rows are suppressed, headers are not. Caller grep shows the spectator panel is drawn based on `count_spec>0` (`hud.c:3306-3310`, `3505-3509`), not on `spectator_rows>0`, so a header-only "Spectator" panel appears with no names and no way to scroll them into view.
Trigger/specific case: Very short window (or tiny top/bottom budget) with ≥1 spectator; milder form (header-only spectator panel, but on-screen) whenever capacity is exactly 1.
In-game/runtime effect: Clipped/overlapping panels and invisible spectators in tiny windows; cosmetic at normal resolutions.
Suggested fix: Decide a contract: either return zero `spectator_height` (and signal suppression) when `spectator_rows==0` and capacity is 0, or document that headers always draw and may overflow; ideally have the caller skip the spectator panel when `spectator_rows==0 && capacity==0`. Add a minimum-window-size guard if tiny windows are unsupported.

### [F4] Spectator header/gap reserve eliminates all team rows in tiny windows, contradicting stated intent — Severity: Low; Category: UI layout/edge-case; Location: lines 54–66
Evidence: `available` subtracts `SCOREBOARD_SECTION_GAP + SCOREBOARD_HEADER_HEIGHT` (56) whenever `spectator_count > 0` (lines 55–56) before `capacity` is computed (line 57); the `capacity<=1` branch then sets `team_rows = min(team_total, capacity)` (line 66), so `capacity==0` yields zero team rows.
Why wrong: For container height `80 <= top-bottom < 99.2`, `available` is in `[0,19.2)`, so capacity is 0 and neither list shows any names, even though the 80px of headers/gap fits the container. Without the spectator reserve the team list alone would fit `floor((top-bottom-24)/19.2)` = 2–3 rows in that range. This defeats the lines 64–65 comment ("Keep the primary team list usable"). Distinct from F3 (header overflow below 80px / header-only spectator panel at capacity 1); milder form at capacity 1 still trades 3–4 potential team rows for 1 team row plus a header-only spectator panel.
Trigger/specific case: Via the caller (`top-bottom = 0.71*window_height`), window height 113–139px with ≥1 team player and ≥1 spectator.
In-game/runtime effect: No player names at all despite room for 2–3 team rows; only headers draw, and scrolling is dead (see S1).
Suggested fix: Reserve the spectator section only if capacity after reserving is at least 2; otherwise recompute team capacity without the spectator reserve and suppress the spectator panel/`spectator_height` in that mode (coordinate with the F3 contract and caller skip condition).

## Suspected issues / needs runtime test
### [S1] Dead scroll notch when a section has zero visible rows — Severity: Low; Category: UI feel; Location: lines 34–38 (interaction with caller)
Evidence: `scoreboard_scroll_limit(count,0)` returns `count`; caller aggregates `scoreboard_scroll_max` as the max limit over all three sections (`hud.c:3294-3302`).
Why suspected: In the F3 tiny-capacity case (`spectator_rows=0`, many spectators), the spectator limit can exceed the team limit, so the shared scroll offset can advance past the last offset that changes anything on screen — one or more dead wheel notches. Whether this is this file's fault (limit semantics for `visible_rows==0`) or the caller's aggregation is a design call.
How to test: Shrink window until capacity ≤1 with e.g. 10 team + 20 spectator players; scroll to the end and count notches with no visual change. Fix candidate: caller ignores limits of sections with `visible_rows==0`, or document that `scroll_limit(count,0)==count` must not drive a shared offset.

### [S2] Layout constants are unscaled while caller scales top/bottom — Severity: Low; Category: UI scaling; Location: lines 7–12 vs `hud.c:3285-3287`
Evidence: Caller: `scoreboard_scale = window_height/600; top=450*scale; bottom=24*scale;` but row/header/text stay 19.2/24/16 px, and renderer width/rows are likewise fixed (grep `hud.c:3363-3511`).
Why suspected: Internally consistent (capacity matches drawn row height), so not a correctness bug; but at 4K the scoreboard shows ~78 tiny 16px-text rows, and at small heights very few rows. May be intended fixed-pixel design.
How to test: Visual check at 720p/1440p/2160p for readability and whether row count growth is desired; if not, scale constants by the same factor in both layout and renderer.

### [S3] Border width not reserved in heights — Severity: Low; Category: UI visual; Location: lines 11, 85–89
Evidence: `SCOREBOARD_BORDER_WIDTH 1.5F` is used by the caller's outline drawing (`hud.c:851-856`, `3496-3509`) with `layout.team_height`/`spectator_height`, but capacity/heights reserve no border space.
Why suspected: Outline appears drawn inside the panel rect, potentially overlaying the outer 1.5px of header/last row. Purely cosmetic and depends on draw code not fully read.
How to test: Screenshot a full scoreboard and inspect top/bottom row edges for border overlap.

### [S4] Float→int conversion would be UB for huge/Inf `available` (unreachable via current caller) — Severity: Low; Category: crash/UB (defensive/latent); Location: line 57
Evidence: Same line as F1; the only guard is `available > 0.0F`.
Why wrong: If `top` is `+Inf`, `bottom` is `-Inf`, or `top-bottom` exceeds roughly `INT_MAX*19.2F`, `(int)(available / SCOREBOARD_ROW_HEIGHT)` converts an out-of-range/Inf float to `int`, which is undefined behavior in C. (NaN is safe: `NaN > 0` is false → capacity 0. Inverted `top<bottom` is also safe → capacity 0.)
Trigger/specific case: Not reachable from the current caller (`hud.c:3285-3289` derives top/bottom from an `int` window height, always finite and small); only a future/test caller passing non-finite or enormous coordinates triggers it.
In-game/runtime effect: None today; latent UB if the helper is reused with untrusted/computed coordinates.
Fix candidate: Clamp `available` before converting (e.g. to a sane pixel bound, or to `(team_total+spectator_count)*SCOREBOARD_ROW_HEIGHT` computed in float/int64 to avoid overflow). Note clamping `capacity` after the conversion would not prevent the UB, and clamping it to `max(team_total,spectator_count)` would under-allocate the split branch (both lists can use rows simultaneously).
How to test: Unit-test `scoreboard_layout_calculate` with Inf/huge top/bottom under UBSan; confirm no current caller can pass such values (`hud.c:3285-3289`), and document a finite-coordinate precondition if not fixing.

## Gameplay / physics / feel risks
No physics/gameplay simulation here. UI-feel risks are F1 (row flicker/one-row loss at boundary sizes), F3/F4/S1 (invisible spectators, zero team rows, and dead scroll in tiny windows), and S2 (fixed-pixel readability at extreme resolutions). Shared-offset scrolling across unequal teams is handled correctly: per-section start is clamped independently (`hud.c:3295-3296`), so the smaller team pins to its last page while the larger keeps scrolling — presumably intended.

## Suggestions (not bugs)
- Remove dead redistribution at lines 78–80: `extra` for teams is provably always 0 (if `team_rows<team_total` then `team_rows==capacity-spectator_rows`, so `remaining==0`; else `team_total-team_rows==0`). Keep only the spectator top-up (lines 81–82). Benefit: less misleading maintenance surface; risk: none, behavior identical. Similarly line 73's `min(…,capacity-1)` is redundant given `capacity>=2` in that branch — keep as defensive or drop with a comment.
- Make helpers `static inline` instead of plain `static` (lines 22–46): any TU (e.g. a test) including the header but using only some helpers gets `-Wunused-function` warnings. Benefit: warning-free reuse; risk: none in C99+.
- Document the contract in the header comment: precondition `top>bottom` and finite; `spectator_offset` is only meaningful when `spectator_count>0` (currently `team_height+32` even with no spectators — verified unused by the caller, but a trap for new callers); heights always include headers even with zero rows. Benefit: prevents S4/F3/F4-class misuse; effort: trivial.
- Parenthesize macro values (lines 7–12), e.g. `#define SCOREBOARD_ROW_HEIGHT (19.2F)`. Currently safe single literals, but hygiene against future edits to expressions. Effort: trivial.
- Add/keep regression tests for: exact-fit capacities (F1), `capacity` 0/1/2 with both lists present, spectator-only and team-only, negative counts, `INT_MAX` counts, scroll clamping at both ends. The header comment claims tests exist; none were found under `src`, so confirm they live elsewhere and cover these.

## Cross-file checks
- `hud.c:3285-3302` (sole `scoreboard_layout_calculate` caller): top/bottom derived from window height; `section_visible={team_rows,team_rows,spectator_rows}`; per-section `scoreboard_scroll_start/limit`; shared offset clamped via `scroll_start(offset,scroll_max,0)`. Why: establishes reachability for S4 (finite inputs), S1 aggregation, and that both teams share `team_rows`.
- `hud.c:3303-3321, 3359, 3407-3423, 3472-3481, 3496-3511` (grep lines for `layout.`/`y_offset`/`spectator_panel_drawn`): spectator section skipped only when `count_spec==0`; `spectator_offset` used only for section 2; outlines drawn with `team_height`/`spectator_height`. Why: verifies phantom `spectator_offset` is unused without spectators, and header-only spectator panel is drawn (F3).
- `hud.c:3267-3277`: counts are zero-initialized and only incremented. Why: negative-count clamping is defensive only.
- `hud.c:3377-3378, 3422-3423, 3462`: `scoreboard_center_offset` called only with constants where content<container. Why: negative-offset case unreachable today.
- `SCOREBOARD_*` grep across `src` (30 hits, all `hud.c`): constants used consistently with layout assumptions; no other includer/caller in `src`, no test file found there.
- Float32 arithmetic simulation (Python `struct`): verified F1 examples 288→14, 480→24, 576→29, 1056→54 (caller float sequence at window height 1600 with spectators) and that 96/192/384 round correctly.

## Coverage statement
Read all 93 lines (1–93) of `src/scoreboard.h` with line numbers; block table tiles 1–EOF with no gaps. Cross-file evidence is grep-level only (hit lines plus small context) in `hud.c`; the full HUD draw loop, scroll-input handling, and any tests outside `src/` were not read, so S1–S4 and the test-sharing claim could not be fully verified. No runtime execution of the game was performed; float claims were verified by float32 simulation, not by compiling the header.

## Verification pass 1
- Source lines re-read: 93; findings checked: 6 original (F1–F3, S1–S3); promoted: none; corrections: (1) F1 trigger corrected — exact-fit loss is reachable via current caller at window height 1600 with spectators (`available=1056.0F`, 55 rows mathematically, capacity 54, float32-verified), not merely rare/unconfirmed; (2) F2 downgraded/renumbered to S4 in Suspected (see below) with all references updated; (3) flawed fix in former F2 corrected — post-conversion capacity clamp cannot prevent UB and `max(team_total,spectator_count)` would under-allocate the split branch, replaced with pre-conversion clamp; (4) overall verdict softened from "allocation logic is sound" and updated for F1 reachability/F4/S4; false positives removed/downgraded: F2→S4 (arithmetic/UB claim itself correct, but trigger is Inf/huge coordinates unreachable via current caller, so not a confirmed in-game bug); missed findings added: F4 (spectator 56px reserve makes capacity 0 and zero team rows at window height 113–139px despite room for 2–3 team rows, contradicting lines 64–65 intent); coverage fixes: table already tiled 1–93 contiguously with no range changes; verdict IDs updated in rows 45–57 (F2→S4) and 58–66 (added F4); remaining unverified: regression tests outside `src/`, full HUD draw/scroll-input handling, any minimum-window-size enforcement elsewhere, and runtime rendering (S1–S4 visual/design aspects).
