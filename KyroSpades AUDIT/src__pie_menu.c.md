# Audit: src/pie_menu.c
- Lines/bytes: 513 lines, 24659 bytes.
- Role: Built-in six-slice quick-chat/ping pie (world/teammate/enemy variants, remembered pages) plus server-defined Pie Menu v1: snapshots aim/context/offered pies at open, handles mouse selection/page cycling/animation, sends chat/`/pm`/ping or expanded server slice text on commit, and draws wedges/labels/theme/tooltip/page dots with chat colour codes. No allocation in this file; server pie lifetime is delegated to `pie_menu_ext_freeze/thaw`.
- Overall risk verdict: **Low–medium.** No normal-path memory bug found (stack buffers are bounded, selection/page invariants mostly hold, thaw is guarded by `pm.open`), but server-aim range inconsistency can choose the wrong context/substitutions, and server-controlled page count/label length can break the UI. Remaining issues are input/GL-state/stale-target edges.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-6 | Header/provenance | Built-in vs server menu ownership note | OK |
| 7-24 | Includes | Math/stdio/string + game headers | OK; A4 |
| 25-32 | Constants | 6 slices, deadzone 66, aim range 2048, max offered 255 | F1, S7 |
| 33-55 | Built-in pages/context bits | World/teammate/enemy pages; context enum/bit table | OK |
| 56-68 | Static `pm` state | Open/selection/animation, remembered pages, offered pies, aim snapshot | S5 |
| 69-75 | `pages`, `current` | Variant page table/count; current page pointer | A1 |
| 76-96 | `aim` | Built-in FPS eye/crosshair ray, ping point and target | S2 |
| 97-117 | `drawn_view` | Followed-player orientation or camera angles | S1 |
| 118-162 | `take_aim` | Server-menu ray/block/player/hit in wire coordinates | F1, S1, S2 |
| 163-175 | `take_context` | Spectator/dead/teammate/enemy/block/sky decision | F1, S2 |
| 176-215 | Accessors, `pie_menu_open` | Gates, snapshots, offered-pie filter, remembered page, freeze | F6, S2, S5 |
| 216-242 | Pie accessors | Count/theme/label/enabled/tooltip for built-in or server pie | S6, A1 |
| 243-254 | `pie_menu_move` | Accumulates/clamps mouse vector, deadzone, wedge selection | F4, S7 |
| 255-264 | `pie_menu_cycle` | Next page, remembers it, clears disabled selection | F8, A1, A2 |
| 265-275 | `pie_menu_update` | dt-based phase/page/highlight animation; rejects NaN/negative dt | OK |
| 276-283 | `send_chat` | Connected/logged-in gate, team/global chat | OK |
| 284-295 | `send_slice` | Expands server text once, sends on slice channel | S5, S6 |
| 296-331 | `pie_menu_close` | Snapshots/clears state, commits ping/chat/`/pm`/server slice, thaws | S3, S5, A1 |
| 332-361 | Ink codes/colours | Chat codes 1-7, team colours, highlighted-ink scaling | S8 |
| 362-380 | `pie_plain`, `pie_text_length` | Strips ink/`0xff` codes for measuring, bounded copy | OK assuming terminated strings |
| 381-411 | `text` | Centred shadow + per-colour runs | S4, S8 |
| 412-446 | `slice_label` | Shrinks/splits label into two lines to fit 82px·fit | F3, S8 |
| 447-513 | `pie_menu_draw` | Fit/scale, wedges, labels, centre theme/tooltip, dots, hints, GL state | F2, F3, F5, F7, S4 |

## Confirmed bugs
### [F1] Server aim ranges disagree with each other and the stated no-limit aim — Severity: Medium; Category: logic/protocol
- Location: lines 29-31, 119-122, 138, 151-161, 172-174.
- Evidence: comment says aim has “no length limit”; block uses `camera_terrain_pickEx(1, camera_x, camera_y, camera_z, vx, vy, vz)` while player/hit uses `camera_hit(..., PIEM_AIM_RANGE)` (2048). Cross-check: `camera.c:627-628` makes pickEx use `camera_hit_range()`, and `camera.c:353-355` defines that as `sqrt((settings.render_distance + 2)^2 + map_size_y^2)`, not 2048/unlimited.
- Why wrong/trigger: With a modest render distance, a visible block beyond terrain-pick range but within 2048 gives `hit=true` for a block yet `has_block=false`; `take_context` then returns `CTX_SKY`, and block substitutions are empty despite a hit point. Conversely a far spectator camera can have `has_block=true` with no hit/player beyond 2048. The 2048 player bound is acknowledged at lines 29-30, but the terrain bound is neither acknowledged nor consistent.
- Effect: Wrong server pies offered (sky instead of block, or block/sky instead of teammate/enemy at extreme range) and inconsistent `%b`/`%h`/`%p`-style substitutions.
- Suggested fix: Give terrain pick an explicit range parameter and use one documented policy for block/player/hit (ideally world-bounded DDA for block, same large bound for player), e.g. `camera_terrain_pick_range(1,...,PIEM_AIM_RANGE)`; derive context from the nearest classified hit where possible. Add tests at render-distance boundary and from outside-world spectator positions.

### [F2] Page dots overflow the screen and cost grows with server page count — Severity: Low; Category: UI/performance, untrusted server input
- Location: lines 65, 195-199, 502-507.
- Evidence: `offered[PIEM_MAX_OFFERED]` with cap 255; dots use `x = cx + (i - (count - 1) * .5f) * 13.f * fit`.
- Why wrong/trigger: Span is `(count-1)*13*fit`: already 403·fit at 32 pages (design width in `fit` is 390), and 3302·fit at 255 pages. A server offering many pies for one context makes most dots off-screen and issues up to 255 24-step ring draws per frame.
- Effect: Page position unreadable, minor per-frame cost, cycling through many pages is painful; menu itself still works.
- Suggested fix: Scale spacing, e.g. `spacing = fminf(13*fit, 360*fit / fmaxf(1,count-1))`, or window dots around current page and/or draw `page+1/count` text for large counts.

### [F3] Long server labels can vanish from wedges; centre/theme/tooltip text has shrink floors/no shrink — Severity: Low; Category: UI
- Location: lines 416-445, 485-498. Cross-check: `pie_menu_ext.h:19` `PIE_MENU_LABEL_MAX 64`.
- Evidence: `slice_label` only splits when `length < sizeof(first)` (64), tries sizes down to `8*fit`, max width `82*fit`, and otherwise returns drawing nothing. Centre chosen text stops shrinking at `9*fit` (line 492), tooltip at `7*fit` (497), theme at 485/489 does not shrink at all.
- Why wrong/trigger: A 64-char label gets no split attempt; a long two-word label whose halves still exceed 82·fit at minimum size is omitted entirely rather than truncated. Centre/theme/tooltip can overflow the inner circle/screen for long strings.
- Effect: Blank-looking (but selectable) wedges, or overlapping centre text; especially bad because empty Label falls back to raw Text (line 229), which may be a long command.
- Suggested fix: Add ellipsis truncation on the plain/code-aware string, allow 3 lines or a lower minimum, split at `length <= 64` with correctly sized buffers, and apply the same fit-to-width shrink/truncate helper to theme/chosen/tooltip.

### [F4] `pie_menu_move` has UB/spurious selection for non-finite or huge deltas — Severity: Low; Category: robustness/UB
- Location: lines 244-253.
- Evidence: no `isfinite(dx/dy)` check (unlike `pie_menu_update` line 266); `len < PIEM_DEADZONE`, `atan2f`, then `(int)floorf(...)`.
- Why wrong/trigger: `pie_menu_move(NAN,0)` makes `pm.dx/len/a` NaN, comparisons false, and casts NaN to `int` (UB). Finite huge deltas can make `hypotf` return Inf, scale factor `196/Inf == 0`, vector becomes `(0,0)`, then `atan2f(0,-0)` selects the bottom wedge. Normal mouse/touch deltas should not do this, hence Low.
- Effect: Formal UB or a phantom selection from a bad input driver/touch value; NaN permanently poisons `pm.dx/dy` until close/reopen.
- Suggested fix: Reject non-finite input, clamp each delta before accumulation, recompute `len` after clamping, and return with `selection=-1` if clamped length is below deadzone.

### [F5] Control hints are hardcoded despite remappable/touch input — Severity: Low; Category: UI/input
- Location: lines 509-510.
- Evidence: draws `"Move Mouse: Choose    G: Next Page"` and `"LMB: Select    RMB: Cancel"`. Cross-check: caller uses abstract `WINDOW_KEY_PIE_MENU` (`hud.c:5098,5120-5123`) and config lookup for that key (`hud.c:5258-5260`); touch also drives `pie_menu_move` (`window.c:1635-1637`).
- Why wrong/trigger: Remap the pie-menu key and G no longer cycles (the new key does), but hint still says G. On touch, mouse/LMB/RMB wording is wrong. Hint also says “Next Page” even for a one-page menu.
- Effect: Discoverability/confusion only.
- Suggested fix: Format the current binding name, choose touch wording when touch is active, and omit/dim next-page hint when `pie_count()==1`.

### [F6] Built-in menu opens in spectator/bodyview camera, then caller immediately auto-closes it — Severity: Low; Category: UI state
- Location: lines 181-189, 205-214. Cross-check: `hud.c:3000-3005` closes a non-server menu when `camera_mode` is spectator/bodyview; open caller snippet `hud.c:5120-5123` gates demo/chat/screen but not camera mode.
- Evidence: `pie_menu_open` blocks only `!pm.server && team == TEAM_SPECTATOR`; it does not block spectator/bodyview camera for a teamed alive player. `aim()` returns false outside FPS, so it opens variant 0.
- Why wrong/trigger: Press pie key while bodyview/spectating from a team: menu opens, next HUD update closes it without commit; press is consumed and may flicker. Server menus in those modes are intentional and must remain allowed.
- Effect: Dead key press/flicker; no message sent.
- Suggested fix: In `pie_menu_open`, if `!pm.server` and camera is spectator/bodyview (decide death/selection explicitly), return false before mutating state; keep server-menu contexts unchanged.

### [F7] Invisible menu remains selectable/committable when viewport fit is non-positive — Severity: Low; Category: UI edge case
- Location: lines 448-456; input paths 244-264, 296-306.
- Evidence: `fit = min(1, (width-32)/390, (height-110)/360); if(fit <= 0) return;` in draw only.
- Why wrong/trigger: Window/drawable ≤32px wide or ≤110px high (including a 0-size/minimised drawable if settings track it) draws nothing, but `pm.open`, mouse selection, cycling and LMB commit still operate.
- Effect: Blind chat/ping/server-slice send from an invisible menu.
- Suggested fix: Treat non-positive fit as a cancel condition in update/input (close without commit), or refuse open until drawable size is sane; at minimum do not commit while the last draw was suppressed for size.

### [F8] Cycling from a blank wedge to an enabled one does not select it — Severity: Low; Category: UI state
- Location: lines 244-264.
- Evidence: `pie_menu_move` sets `selection=-1` when the aimed wedge is blank (line 253); `pie_menu_cycle` only clears a selection that became disabled (line 262) and never recomputes selection from the retained `pm.dx/dy` vector.
- Why wrong/trigger: Hold the mouse beyond the deadzone on a blank server slice, press the pie key to cycle to a page where that wedge is enabled: nothing is selected (centre shows theme, LMB does not commit) until the mouse moves again, even though the pointer vector already aims at the wedge. Cycling also resets `page_phase` even for a one-page menu, replaying the label fade on the same page.
- Effect: Apparent dead click / extra mouse wiggle needed after paging; minor fade replay on single-page menus.
- Suggested fix: After changing page, recompute selection from `pm.dx/dy` (shared helper with `pie_menu_move`, respecting deadzone/enabled), and skip the `page_phase` reset when `count==1`.

## Suspected issues / needs runtime test
### [S1] Followed-player exclusion in `take_aim` does not match `drawn_view` conditions — Severity: Medium; Category: suspected logic
- Location: lines 101-116 vs 147-151. Evidence: drawn view uses followed player when `bodyview_mode && camera_mode != FPS` and player alive; exclusion uses followed player only when `camera_mode == CAMERAMODE_BODYVIEW`, otherwise local player. Modes include selection/FPS/spectator/bodyview/death (`camera.h:26-29`).
- Trigger/test: Log context/`aim.player` in spectator/death/selection follow, bodyview with dead/invalid followed player, and FPS with bodyview mode still set. Check whether ray hits the followed/local body and yields teammate/enemy/`%p` instead of block/sky beyond them.
- Fix if confirmed: Compute one `view_subject` used by both direction and exclusion; exclude it whenever its facing/eye defines the drawn view.

### [S2] Hit/local-player filtering invariants are assumed, not enforced — Severity: Medium; Category: suspected logic (byte-target OOB disproven)
- Location: lines 81, 88-94, 158-160, 168-173, 184-189, 317-321.
- Evidence: `players[local_player_id]` is read without bounds check (other code bounds-checks it, `camera.c:197`); built-in target is any byte `hit.player_id != local` and is used at line 189, while close later requires `target < 255`; server context bounds `aim.player < PLAYERS_MAX` but does not exclude server/spectator/dead/disconnected slots. Verified in verification pass 1: `PLAYER_ID_SERVER=255`, `PLAYERS_MAX=256` (`player.h:32-34`), so a byte target/`aim.player` cannot index out of bounds; the open question is only whether the server slot (255) or a spectator/dead/disconnected slot can be returned and misclassify variant/context, plus whether `local_player_id` itself is always in `[0,256)` when logged in.
- Trigger/test: Verify whether `camera_hit/camera_hit_fromplayer` filter self/dead/disconnected/spectator/server (255) slots, whether free-aim hit direction matches line 84 crosshair vector, and whether logged-in state guarantees valid `local_player_id` (including demo/aim-trainer transitions).
- Fix if needed: Central `valid_player(id)` excluding server slot, require connected/alive/team checks for target/context, and guard local id at open/aim/context.

### [S3] Stale built-in target can turn a private message into team chat, or hit a reused ID — Severity: Low; Category: suspected gameplay/privacy
- Location: lines 298, 317-325.
- Evidence: target is only an ID snapshot. If `players[target].connected` becomes false before commit, non-global teammate labels fall through to `send_chat(label, page.global)` (team chat). If the ID is reused or target changes team, `/pm #id` still goes to whoever now has that ID.
- Trigger/test: Aim at teammate, have them disconnect/change team/reconnect as another player while menu held, then commit Warn/Cooperate slice; check channel/recipient. This may be intended “don't lose the message” fallback, hence suspected.
- Fix if undesired: Snapshot name/team/connection generation and drop private slices if identity/team changed; keep global taunt fallback explicit.

### [S4] GL/font state is changed and not restored — Severity: Low; Category: suspected render state
- Location: lines 459-460, 475, 480, 484, 501, 508-512.
- Evidence: Enables blend, sets blend func/colour/font, re-enables blend after labels (suggesting font rendering changes it), finally sets white and disables blend unconditionally.
- Trigger/test: Inspect HUD elements drawn after `pie_menu_draw` (`hud.c:4580` then TD/store renders) for blend/font assumptions; toggle pie over translucent HUD and compare. If caller convention is “blend off, select font before use”, this is fine.
- Fix if confirmed: Save/restore blend enable/func, current colour and font selection, or document/enforce caller convention.

### [S5] Freeze/thaw lifetime depends on no re-entrant open during send and on external reset behaviour — Severity: Low; Category: suspected lifetime
- Location: lines 195-204, 296-330. Cross-check: freeze/thaw are a bool plus freeing retired menu (`pie_menu_ext.c:99-103`); `network_send_chat` can intercept some chat (`network.c:2129-2134`).
- Evidence: `pm.open/server` are cleared before `send_slice/send_chat/teamplay_send_ping`, but `pie_menu_ext_thaw()` runs after sending because `pie` is still read during expansion. A synchronous nested `pie_menu_open` during send would freeze a new menu, then the outer close would thaw it. Separately, open scans `pie_menu_ext_count()` in the loop condition with no scan cap; parser cap was not verified.
- Trigger/test: Server slice text that triggers chat interception/UI, disconnect/reset while server menu open, and a menu with very many non-matching pies; check offered pointers remain valid until close and open does not stall.
- Fix if confirmed: Copy slice text/flags before clearing state, thaw before sending, add re-entry guard, cache count and cap scanned pies.

### [S6] Label-only slice sends empty text — Severity: Low; Category: suspected spec/UX (blank-tooltip half removed: by spec)
- Location: lines 231-242, 289-294, 485-499.
- Evidence: Label-only slice is enabled (line 236 `text[0] || label[0]`) and `send_slice` expands/sends its empty text. (Blank slice tooltip being unreachable is not a bug: `pie_menu_ext.h:39-40` states a blank slice cannot be chosen whatever its Tooltip.)
- Trigger/test: Server pie with a label-only slice; compare against Pie Menu v1 spec/server expectations and observe empty chat packet handling.
- Fix if spec requires: Suppress/no-op empty expanded sends unless spec says send them.

### [S7] Mouse deadzone/clamp are fixed pixels while pie scales with viewport — Severity: Low; Category: suspected feel
- Location: lines 28, 244-249, 453-458.
- Evidence: Deadzone 66 and clamp 196 are unscaled; drawn outer radius is `176*scale`, `scale <= fit <= 1`.
- Trigger/test: Small window (fit ≪1), high-DPI, touch drag: selection may require moving well beyond the drawn wedges, or feel twitchy if caller deltas are already scaled. Caller delta scaling was not fully retrieved.
- Fix if confirmed: Pass/store current fit in `pm` and scale deadzone/clamp, with a minimum usable pixel threshold.

### [S8] Colour-run layout may drift; split label loses colour state; centre caption positions look inverted vs comment — Severity: Low; Category: suspected visual
- Location: lines 382-410, 424-442, 487-498.
- Evidence: Each colour/`0xff` run advances `font_length(run) - size*.125f`, so many one-char colour runs accumulate subtraction versus the centred plain shadow. `slice_label` second line is rendered as a fresh string, losing colour set in first line. With y-up layout (first split line at `y+8fit`, controls below at `cy-outer-...`), theme at `cy-26fit` is below centre and tooltip at `cy+24fit` above, while comment says chosen/tooltip go below theme.
- Trigger/test: Screenshot labels with alternating colour codes, colour code before split space, and selected slice with tooltip; compare shadow/run alignment and intended caption order.
- Fix if confirmed: Measure runs with the font's true advance/kerning contract, carry active ink code into second line, and swap theme/tooltip offsets or fix comment.

## Gameplay / physics / feel risks
- No physics integration here; animation is dt-based and clamped (265-275), so frame-rate dependence is limited to large hitches completing the 0.10-0.12s transitions in one step.
- Main gameplay risks are wrong server context from aim range/exclusion/filtering (F1, S1, S2), stale snapshot target/aim by design but with channel consequences (S3), invisible/oversized UI states (F2, F3, F6, F7), and unscaled selection travel (S7) and stale no-selection after paging (F8). Wedge angle mapping itself checks out: up/right/down/left map to wedges 0/2-boundary/3/5-boundary consistent with drawn slice centres.

## Suggestions (not bugs)
- A1: Defensive invariants: positive-modulo/guard `pie_menu_cycle` direction (known caller passes only `+1`, `hud.c:5120`), bounds-check `current/pie_theme/pie_slice_*` page/index, and make server-page-invalid in close send nothing instead of falling back to built-in page (lines 299-313). Benefit: future caller/state bugs fail safe; effort low.
- A2: Add reverse cycling (Shift+pie key and/or wheel while open) and page `x/y` text for large menus. Benefit: server menus with many pages are navigable; risk: input conflicts need checking.
- A3: Cache slice-label layout per page/fit; currently every frame re-measures shrink/split candidates for six labels. Benefit: less hot-path font measuring with long server labels; risk: cache invalidation on resize/page/menu change.
- A4: Use `PIEM_SLICES` consistently instead of hardcoded 6 in struct/pages/wedge/update/close/draw, and remove apparently unused includes (`sound.h`, `texture.h`, `window.h` if truly unused). Benefit: less drift/header coupling; verify build.
- A5: Interpolate label ink around highlight threshold instead of abrupt flip at `selected > .55f`, and scale highlight expansion/contour by `fit`. Benefit: smoother small-window animation; effort low.
- A6: Remember server page per server/menu generation, or reset remembered server pages when a new Menu is applied. Benefit: index does not silently point at a different pie after menu replacement/reconnect.
- A7: Use precision-bounded name formatting (`%.16s` for `players[target].name[17]`, `player.h:111`) or assert termination at network parse. Benefit: defence if a name ever fills its array without NUL.
- A8: Add unit/fuzz tests for move vectors (NaN/Inf/boundaries), cycle counts 1/2/255, draw fit sizes, long/colour-coded labels, and aim-context matrix. Benefit: locks down the edge cases above.

## Cross-file checks
- `player.h:32-34` `PLAYER_ID_SERVER 255`, `PLAYERS_MAX (PLAYER_ID_SERVER + 1)` = 256; `player.h:41-44` team colours; `player.h:111` `name[17]` — bounds/name/ink assumptions (S2, A7). `PLAYER_ID_SERVER` value itself was not in retrieved snippets.
- `pie_menu_ext.h:18-23` text/label/tooltip/theme/UTF-8 maxima (255/64/128/64/765), `39-40` blank-slice definition, `27-37` flag/context bits, `41-68` `PieSlice/PieMenu/PieAim` shapes, `78-87` owner/count/pie/freeze/thaw/expand contract — F2, F3, S5.
- `pie_menu_ext.c:96-103` owner/count/pie bounds, freeze bool, thaw frees retired; `209-213` expand null/empty handling start — S5; full expand/parser not audited here.
- `camera.h:26-29` camera modes, `53` byte `player_id`, `56-58` hit types — S1, S2.
- `camera.c:353-355` hit range from render distance, `358-378` hit-from-player origin/invalid-id handling (partial), `381-384` `camera_hit` wrapper, `627-635` terrain pick range and local eye, `197-200` local-id bounds check elsewhere — F1, S1, S2.
- `hud.c:796,2182` forced close paths; `3000-3006` auto-close/update gates; `4580` draw order; `4704` mouse move; `4764-4776` LMB commit/RMB cancel; `5095-5133` pie key cycle/open/escape; `5258-5260` configurable pie key — F5, F6, S4, A1/A2.
- `window.c:1635-1637` touch move into pie; `teamplay.c:247-252` ping validation; `network.c:2129-2134` chat UTF-8 prefix/intercept start; `config.h:46-47` window size ints; `font.h:32-41`, `glx.h:141-142`, `map.h:57` declarations — F5, F7, S4/S5.

## Coverage statement
- Read every line of `src/pie_menu.c` (1-513) from numbered output; block table tiles 1-EOF contiguously.
- Cross-file consultation was limited to the snippets listed above; no whole other file was read.
- Not verified: ext parser caps/string-termination guarantees, full `pie_menu_ext_expand`, `camera_hit_mask` filtering/free-aim direction, terrain-pick internals, font advance metrics, HUD mouse-delta scaling, GL caller state convention, and runtime behaviour in bodyview/spectator/death/demo transitions. Findings depending on those are labelled suspected rather than confirmed.

## Verification pass 1
- Source lines re-read: 513; findings checked: 23 (F1-F7, S1-S8, A1-A8); corrections: 4 — (1) F1 terrain-range formula corrected to sqrt((render_distance+2)^2+map_size_y^2) per camera.c:353-355; (2) S2 narrowed after verifying PLAYER_ID_SERVER=255/PLAYERS_MAX=256 (player.h:32-34), so byte target/aim.player cannot be OOB, only server/spectator/dead slot filtering and local_player_id validity remain; (3) S6 blank-tooltip half removed as by-spec per pie_menu_ext.h:39-40, label-only empty send kept suspected; (4) cross-file/coverage lists updated with verified player/ext maxima (theme 64, tooltip 128). Coverage table already tiled 1-513 contiguously; only its cycle row gained F8.
- False positives removed/downgraded: none confirmed removed; 2 suspected narrowed/downgraded (S2 OOB half disproven, S6 blank-tooltip half by spec).
- Missed findings added: F8 (cycle from blank wedge to enabled wedge does not recompute selection from retained dx/dy; page_phase reset on one-page menu).
- Coverage fixes: none needed for ranges (verified contiguous 1-EOF); F8 added to 255-264 row.
- Remaining unverified: camera_hit_mask slot filtering/free-aim direction, ext parser caps/string termination and full expand, font advance metrics/GL caller convention, HUD delta scaling, window-size minimum enforcement (F7 reachability), runtime bodyview/spectator/death transitions (S1).
