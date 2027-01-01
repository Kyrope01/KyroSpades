# Audit: src/microui.c
- Lines/bytes: 1920 lines, 64793 bytes. Vendored rxi microui (MIT header L1-21) heavily extended locally: eased hover/focus tint + entrance paint offset/alpha, smooth/direct scrolling, rounded-surface commands + software strip renderer, full textbox selection/clipboard/UTF-8 editing, snap slider, command-list exhaustion returning NULL.
- Role: immediate-mode UI core. Builds a 256KiB command list (microui.h:14) per frame for an external renderer; owns layout, container/treenode pools, focus/hover, scrolling and widget logic. No GL, file or network I/O in this file.
- Findings: 16 confirmed (F1-F7, F9-F17; F8 folded into S3), 8 suspected (S1-S8).
- Overall risk verdict: **Medium.** No remotely-triggerable memory bug found in normal HUD use, and several local hardenings are good (UTF-8-safe input truncation, NULL command handling, textbox bounds). Main risks are NaN from number entry reaching an int cast, latent panel NULL deref, empty-autosize sentinel content size, and pool eviction aliasing. Slider step is dead but no nonzero-step caller was found; NOINTERACT focus retention and direct-scroll dropping are latent/conditional on current caller patterns. Plus classic microui latent API hazards (abort-on-misuse, unchecked sizes/ids).

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-50 | License, includes, `expect`/`push`/`pop` macros | Abort-on-assert stack macros | OK; abort = crash on misuse, S8 |
| 51-133 | `unclipped_rect`, default style, vec/rect/color, expand/intersect/overlap, `draw_frame` | Geometry + frame colour/radius rules | OK; int overflow in rect math S4 |
| 134-176 | `mu_init`, `mu_init_keep_treenodes`, paint reset/motion | Reset context; preserve treenode ids; cubic paint offset/alpha | F6, S4 |
| 177-306 | `anim_control`, interrupt motion/pointer | 16-slot eased rest/hover/focus tint blending | F7, S4 |
| 307-373 | Scroll reset/queue/step, `mu_begin` | Smooth-scroll axes, dt, frame/hover-root rollover | S1, S4 |
| 374-458 | z-sort, `mu_end`, `mu_set_focus` | Wheel dispatch, focus expiry, jump-chain patching, input reset | F10, S1, S8 |
| 459-515 | FNV-1a id hash, id/clip stacks, `mu_check_clip` | Identity + clipping | F16; edge off-by-one in Suggestions |
| 516-616 | Layout push/get, container pool get/create, pool init/get/update | Container lifecycle, LRU eviction | F14, F16, S2 |
| 617-688 | Input handlers: mouse/scroll/direct/key/text | Accumulate input; UTF-8-safe text append | S1; text append itself sound |
| 689-766 | Command push/next, jump/clip, paint-clip helpers, `paint_color` | Command list iteration, offset clip, alpha scaling | F12, S3, S8 |
| 767-866 | `mu_draw_rect/surface`, corner inset, strip emit, `mu_render_surface`, `mu_draw_box` | Rounded rect command + per-row strip rasterisation | OK core; NaN offset S4 |
| 867-927 | `mu_draw_text`, `mu_draw_icon` | Offset-aware clip test, text/icon commands | S3, S5 |
| 928-1031 | Layout columns/rows/width/height/set-next/next | Row layout, negative-size fill convention | F13, F14 |
| 1032-1103 | Hover-root test, control frame/text, mouse-over, update-control | Hover/focus state machine | F2 |
| 1104-1196 | `mu_text`, `mu_label`, `mu_button_ex`, `mu_checkbox` | Word wrap, press-push animation, toggle | F2, F15, S5, S6 |
| 1197-1460 | Textbox UTF-8 helpers, selection, cursor-from-x, `mu_textbox_raw` | Selection/clipboard/typing/scroll/caret drawing | F5; bounds mostly sound |
| 1461-1608 | `number_textbox`, textbox/slider/snap-slider/number | Right-click numeric entry, drag value controls | F1, F9, F11, S7 |
| 1609-1670 | `header`, header/treenode begin/end | Disclosure pool toggle + indent/id push | F4, F6 |
| 1671-1750 | Scrollbar macro, `scrollbars`, container body | Thumb drag, wheel target, body shrink | F10, F14, S6 |
| 1751-1920 | Root container, window, popup, panel begin/end | Drag/resize/close/autosize/popup-dismiss | F3, F14, F17, S2, S6 |

## Confirmed bugs

### [F1] Slider `step` quantisation is a no-op — Severity: Low; Category: logic/feature silently broken; Location: 1510
Evidence: `if (step) { v = (((v + step / 2) / step)) * step; }`
Why wrong: `(v+step/2)/step*step == v+step/2` in real arithmetic; the upstream integer truncation that snaps to a multiple of `step` is missing, so it merely adds half a step while dragging. Trigger: any `mu_slider_ex` with nonzero step; caller grep found only step=0 `mu_slider_ex` calls (hud.c:8323, hud.c:8341) plus the separate snap slider, so this is latent/dead in current HUD use, not a live stepped-setting bug. Effect if used: values take arbitrary fractional values offset by step/2, then clamp; snapped-value assumptions downstream break. Typed number entry also bypasses step/snap quantisation (1469-1470) even once dragging is fixed, unless precise entry is intended. Fix: `v = floorf((v + step/2)/step)*step;` guarded for `step>0` and finite `v` (see F9); handle negative ranges with floor, not truncating cast.

### [F2] `MU_OPT_NOINTERACT` controls keep focus and remain activatable/editable — Severity: Low; Category: UI state/input focus; Location: 1085-1101, 1142, 1182, 1274, 1505, 1593
Evidence: `if (ctx->focus == id) { ctx->updated_focus = 1; } if (opt & MU_OPT_NOINTERACT) { return; }` then widgets test only `ctx->focus == id`.
Why wrong: NOINTERACT returns before hover/focus can be cleared and marks focus updated on every frame it is drawn NOINTERACT; button still submits, checkbox toggles, textbox still processes keys/clipboard, slider/number still drag if the control was focused before becoming non-interactive (e.g. a settings row disabled while held/focused, or a modal dimming rows). Trigger: focus a textbox, next frame draw it NOINTERACT, type; current caller grep shows static NOINTERACT labels/buttons and a friend-code textbox (hud.c:7987), with no dynamic disable transition found, so latent in current HUD use. Effect: invisible/disabled UI mutates state. Fix: in `mu_update_control`, if NOINTERACT and `focus==id`/`hover==id`, clear them and do not set `updated_focus`; or gate each widget's action on `!(opt & MU_OPT_NOINTERACT)`.

### [F3] `mu_begin_panel_ex` NULL-dereferences a closed, unpooled panel — Severity: Medium; Category: crash/null deref; Location: 1903-1913 (with 560)
Evidence: `cnt = get_container(ctx, ctx->last_id, opt); cnt->rect = mu_layout_next(ctx);` while `get_container` has `if (opt & MU_OPT_CLOSED) { return NULL; }`.
Why wrong: window path checks `!cnt` (1795), panel path does not. Trigger: `mu_begin_panel_ex(ctx,name,MU_OPT_CLOSED)` for a name not already pooled, or after pool eviction. Cross-file check found current callers pass only 0/`MU_OPT_NOHSCROLL`, so latent, not live. Effect: segfault. Fix: return `int` like window, or if keeping void signature, fall back to `get_container(ctx,id,opt & ~MU_OPT_CLOSED)`; also decide whether panels should honour `cnt->open` (currently ignored).

### [F4] Header/treenode expansion lags the click by one frame — Severity: Low; Category: logic/UI feel; Location: 1617-1646
Evidence: `expanded = (opt & MU_OPT_EXPANDED) ? !active : active;` computed before `active ^= (mouse_pressed && focus==id);`, then icon and `return expanded ? MU_RES_ACTIVE : 0;` use the stale value.
Why wrong: click frame returns collapsed, children/icon appear next frame; a header drawn only on the click frame (screen closes same frame) never shows the toggle. Effect: 1-frame disclosure lag, minor at 60fps, visible at low fps. Fix: move `expanded` computation to after the pool update (after L1631).

### [F5] Cut silently does nothing when no clipboard callback is installed — Severity: Low; Category: logic/ignored capability; Location: 1306-1320
Evidence: `if ((key_pressed & (COPY|CUT)) && selection && ctx->set_clipboard) { ... if (CUT) delete }`.
Why wrong: gating deletion on `set_clipboard` conflates copy with cut. Trigger: context without clipboard callbacks (headless/test/secondary HUD), select text, Ctrl+X. Effect: text stays, no `MU_RES_CHANGE`. Fix: delete on CUT regardless; only the copy-out needs the callback. Same pattern makes paste a no-op without `get_clipboard` (1374), which is at least unavoidable.

### [F6] `mu_init_keep_treenodes` discards `last_update`, breaking LRU eviction — Severity: Low; Category: state corruption; Location: 144-151, 586-599
Evidence: restores only `ctx->treenode_pool[i].id = nodes[i].id;` after `mu_init` zeroed `last_update` and `frame`.
Why wrong: comment promises disclosure state survives reopening, but all 48 entries look equally ancient. If pool is full and a new node expands, `mu_pool_init` evicts the first not-yet-updated slot (`last_update < frame`, after which `f` drops to 0) regardless of recency, possibly a node drawn later that frame, which then reads inactive/collapsed. If the pool is full, a new node toggles active, and a header ran before first `mu_begin` (`frame==0`, all `last_update==0`, no empty slot to break on), `n` stays -1 and `expect` aborts. Fix: copy whole `mu_PoolItem`s and set `last_update` to a small staggered value, or restore then `mu_pool_update` each in original order over successive frames.

### [F7] Animation assumes colour triplets and nonzero ids without validation — Severity: Low; Category: OOB read/logic; Location: 193, 258-274, 197-225
Evidence: `ctx->draw_frame(ctx, rect, colorid + target);`, `colors[colorid+2]`, slot search `if (id && ctx->anim_ids[i] == id)`.
Why wrong: `mu_draw_control_frame` is public; passing `MU_COLOR_SCROLLTHUMB` (last enum) or any id > `MU_COLOR_BASE` reads `colors[]` out of bounds on hover/focus/blend paths (rest-state draw is in bounds; reads land in following style/context fields). Passing id 0 (or an FNV hash that yields 0) never finds its slot, allocates/evicts a slot every frame and restarts the ease, so tint sticks near rest and churns other controls' slots. Internal callers use BUTTON/BASE only and no external `mu_draw_control_frame` caller was found. Fix: clamp/validate `colorid` to BUTTON/BASE (or assert in debug, clamp in release); treat id 0 as rest-state draw without slot allocation.

### [F9] Typing `nan` in numeric entry poisons slider value and hits UB int cast — Severity: Medium; Category: NaN handling/crash-UB; Location: 1469-1470, 1513, 1520 (also 1561/1566, 1594)
Evidence: `*value = strtod(ctx->number_edit_buf, NULL);` no endptr/finite check; `*value = v = mu_clamp(v, low, high);` with `mu_clamp` macro (microui.h:31) propagates NaN; `x = (int)((v-low)*(base.w-w)/(high-low));`
Why wrong: right-click a slider, type `nan`, Enter: `strtod` accepts it, clamp keeps NaN, float→int conversion of NaN is UB (on x86 yields INT_MIN thumb position), value stays NaN every subsequent frame and `MU_RES_CHANGE` fires repeatedly (`last != v`). `inf` clamps fine in slider but persists in `mu_number_ex`. Empty/invalid text (`""`, `"abc"`, `"-"`) parses as 0 and partial text (`"1abc"`) as 1, silently replacing the old value rather than reverting. Locale decimal-comma also silently truncates `1.5`. Fix: parse with endptr, reject non-finite/no-conversion (keep old value), and `if (!isfinite(v)) v = low;` after clamp in slider/snap/number.

### [F10] Mouse wheel over the scrollbar strip itself does not scroll — Severity: Low; Category: UI input; Location: 1683-1685, 1712, 1726
Evidence: scrollbar `base.x = b->x + b->w;` (outside body, body already shrunk by `body->w -= sz`) but target set only `if (mu_mouse_over(ctx, *b))`.
Why wrong: pointer exactly on the visible scrollbar (a natural place to wheel) is outside `*b`, so `scroll_target` stays whatever an outer container set, or NULL; same for title/frame area outside the body. Also containers whose content fits never become scroll target (harmless) and horizontal-only overflow with `MU_OPT_NOHSCROLL` never does. Effect: dead wheel zone / outer panel scrolls instead. Fix: test mouse over `expand_rect(*b, ...)` covering both strips, or set target when over `base` too.

### [F11] Right-click numeric entry uses last frame's hover — Severity: Low; Category: UI state; Location: 1462, 1498, 1541, 1586 vs 1501
Evidence: `if (mouse_pressed == MU_MOUSE_RIGHT && ctx->hover == id) number_edit = id;` runs in `number_textbox` before `mu_update_control` refreshes hover for this frame.
Why wrong: move mouse off a slider and right-press in the same frame (fast flick, or slider moved under a stationary cursor by layout change): edit mode opens for a control not under the pointer, and the pressed frame's focus logic then fights it; conversely a slider newly appearing/moving under a stationary cursor misses right-click entry that frame because hover is stale/absent. Fix: call `mu_update_control` first, or additionally require `mu_mouse_over(ctx, r)`.

### [F12] `mu_push_command` accepts negative/huge sizes; commands are routinely misaligned — Severity: Low; Category: memory/portability; Location: 693-704, 884, 707-717
Evidence: `if (ctx->command_list.idx + size >= MU_COMMANDLIST_SIZE) return NULL;` — negative `size` passes and rewinds `idx` (very negative sizes can signed-overflow `idx + size` first); `sizeof(mu_TextCommand)+len` with huge `len` can signed-overflow the check. Text command size varies with `len`, so the next `mu_Command*` cast into the char buffer is commonly misaligned (UB, faults on strict-alignment targets, benign on x86/ARM64 in practice).
Why wrong: public API with no external caller found; internal callers pass fixed sizes except text length from callers (chat log lengths). Fix: `if (size < (int)sizeof(mu_BaseCommand) || size > MU_COMMANDLIST_SIZE - idx) return NULL;` and round text command size up to `_Alignof(mu_Command)`. Note `>=` also rejects an exact-fit final command.

### [F13] Layout entry points deref `items[-1]` / huge-memcpy on bad arguments — Severity: Low; Category: crash/API misuse; Location: 527-529, 940-949, 953-958
Evidence: `get_layout` returns `&layout_stack.items[idx-1]` unchecked (also reached by row/width/height/set-next/next outside a container/column); `mu_layout_end_column` pops then calls it; `mu_layout_row` checks `items <= MU_MAX_WIDTHS` but not `items >= 0` before `memcpy(layout->widths, widths, items*sizeof(...))` (memcpy only when `widths` is non-NULL; negative `items` is otherwise stored).
Why wrong: negative `items` becomes a huge `size_t` memcpy; unbalanced end-column reads/writes before the stack array instead of the clean `expect` abort used elsewhere (clip/container getters do check). Fix: `expect(idx > 0)` in `get_layout`, `expect(items >= 0 && items <= MU_MAX_WIDTHS)`.

### [F14] Empty/absolute-only container leaks layout sentinel into `content_size`, destroying autosize windows — Severity: Low; Category: state corruption/UI stuck; Location: 516-524, 532-536, 993, 1857-1862
Evidence: `layout.max = mu_vec2(-0x1000000, -0x1000000);` then `cnt->content_size.x = layout->max.x - layout->body.x;` and autosize `cnt->rect.w = cnt->content_size.x + (cnt->rect.w - r.w);` (same for h). Absolute `mu_layout_set_next` returns at 993 without updating `layout->max`.
Why wrong: a body with no `mu_layout_next` content (empty conditional content, or absolute-only widgets) leaves the -16.7M sentinel in `content_size` instead of 0. Trigger: autosize window/popup drawn empty for one frame; next frame autosize sets rect to huge negative size. Effect: body/clip/layout go huge-negative and the window is likely stuck invisible until reinit/eviction; panel/non-autosize containers only get bogus negative content size/scrollbar maths. Fix: clamp `content_size` to `mu_max(0, ...)` in `pop_container` (and/or init `max` to body origin); make absolute layout update `max` or document that it does not count as content.

### [F15] Button press offset snaps in, only release is eased — Severity: Low; Category: UI feel/animation; Location: 1145-1165
Evidence: comment promises offset "never snap to (or from)" but code is `ctx->paint_offset_y += held ? 2.0f : 2.0f * remaining;` with cubic `remaining`.
Why wrong: on the press frame `held` is already true, so paint jumps 0 -> 2px instantly; only the release path eases back over the cubic curve. Trigger: press any button at least 12x12 (not reduced-motion/NOFRAME/NOINTERACT). Effect: perceptible snap-in inconsistent with the stated motion language. Fix: ease in while held too, e.g. `2.0f * (1.0f - remaining)` for the held phase with separate press/release timing, or amend the comment if snap-in is intended.

### [F16] Id/pool helpers accept negative size, bad index, and id 0 matching empty slots — Severity: Low; Category: memory/API misuse; Location: 462-476, 586-614
Evidence: `hash` loops `while (size--)` with no `size >= 0` check; `mu_pool_update` writes `items[idx].last_update` unchecked; `mu_pool_get` returns the first slot with `items[i].id == id`, so id 0 matches an empty slot, and `mu_pool_init(...,0)` leaves the slot id 0 (still empty).
Why wrong: public helpers (microui.h:289,300-302) do no validation. Negative hash size reads out of bounds, bad pool index writes out of bounds; a hash yielding 0 makes `get_container` return an unopened pooled container (window never opens) and a treenode read as active/never persist. No external pool caller was found and internal sizes are strlen/sizeof/constants, so latent. Fix: `expect(size >= 0)`/data non-NULL for size>0, range-check pool `idx`/`len`, and remap hash 0 to a nonzero sentinel in `mu_get_id` or make pool lookup skip/reject id 0.

### [F17] Window title text is drawn full-width under the close button — Severity: Low; Category: rendering/UI overlap; Location: 1817-1840
Evidence: title text drawn with full `tr`, then close rect computed and `tr.w -= r.w;` after the text, with close icon drawn last; narrowed `tr` is not used again.
Why wrong: the reservation for the close square happens too late. Trigger: long title with close button enabled. Effect: title glyphs run under/around the close icon (icon itself stays on top). Fix: compute/reserve the close rect before drawing title text and draw text in a narrowed rect, keeping full `tr` for drag `mu_update_control`.

## Suspected issues / needs runtime test

### [S1] Direct (drag/touch) scrolling may be dropped while mouse is down — Severity: Low (suspected); Category: UI input; Location: 392-399, 640-656
Evidence: smooth path queues only `else if (!ctx->mouse_pressed && !ctx->mouse_down)`, and deltas are cleared at 418 regardless; `mu_input_scroll` also ignores wheel input entirely once `scroll_direct` is set that frame.
Why suspect: `mu_input_scroll_direct` callers are TOUCH_MOVE drag-pan handlers (hud.c:7523, hud.c:8841, hud.c:9550) and window.c:1681 guarded by `!holding_widget` (`mouse_down != MU_MOUSE_LEFT`); grep context does not show the touch handlers setting `mouse_down`, so the direct path may deliberately bypass the gate. If synthetic touch does set `mouse_down`/`mouse_pressed` before move events, every direct delta is discarded and drag-scroll does nothing in smooth mode. Relatedly, `mu_input_scroll_direct(ctx,0,0)` still clears pending wheel deltas and sets `scroll_direct`, blocking wheel input for that frame (650-656). Test: instrument/log `scroll_delta_y`+`mouse_down` at `mu_end` during a server-list drag; or simply exempt `scroll_direct` from the mouse-down gate and compare feel. Wheel-while-dragging being dropped should be confirmed as intended either way.

### [S2] Pool eviction can alias a live container/treenode — Severity: Medium (suspected); Category: state corruption; Location: 550-568, 586-599, 1751-1760
Evidence: 48-entry pools (microui.h:20-21); `mu_pool_init` evicts least-recently-updated, `get_container` `memset`s the reused slot.
Why suspect: if >48 distinct windows/panels are alive in one frame, an earlier root container still referenced by `root_list`/`hover_root`/`scroll_target` is memset and reused for a later one: duplicate pointer in root list, head/tail overwritten, jump chain draws one window twice and drops another. Same for >48 expanded treenodes (flicker/collapse). Needs count of simultaneously drawn panels in HUD (many `mu_begin_panel` call sites, but per-screen count unknown). Test: debug counter of distinct container ids per frame; assert/warn at 40+.

### [S3] Paint-clip nesting and clip test use inconsistent rects during entrance animation — Severity: Low (suspected); Category: rendering/clipping; Location: 739-758, 876-881, 906-912
Evidence: `pop_widget_clip` unconditionally `paint_clip_depth = 0`, so an inner widget clip destroys the outer widget's paint clip; `mu_draw_text/icon` shift rect by `paint_offset_y` then `mu_check_clip` against the unshifted clip-stack top, while the emitted clip is `paint_clip()` (shifted).
Why suspect: nested widget clips are a public-API case (internal textbox/control-text paths use one widget-clip level), but text/icon near a widget edge mid-entrance can be culled by the unshifted widget clip even though the emitted `paint_clip()` is shifted — especially when offset exceeds widget height — causing a one-frame visual pop/disappearance. Test: slow-motion entrance (`MU_ANIMATION_SPEED` lowered) with a textbox + long label at panel bottom edge; screenshot diff. Fix direction: save/restore previous depth+clip in push/pop, and clip-test against `paint_clip()`.

### [S4] Non-finite/degenerate time and motion inputs propagate to UB casts — Severity: Low (suspected); Category: NaN/Inf; Location: 166-174, 243, 327-343, 761-764, 828-836
Evidence: `mu_paint_motion` divides by `duration` unchecked (duration 0 gives +/-Inf, which clamps, or NaN for 0/0, which `mu_clamp` propagates); `paint_color` casts `color.a*paint_alpha+0.5f` to `unsigned char` (out-of-range float→uchar is UB if alpha outside [0,1]); `step_scroll` `(int)roundf(current)` UB if wheel delta/time is NaN; `mu_render_surface` `(int)floorf(clip.y-offset_y)` likewise. `ctx->time` is float seconds (microui.h:219): after hours of uptime dt quantises to ~ms steps, making eased tint/scroll steppy.
Why suspect: current callers pass sane durations (0.135 etc.) and `window_time()`; only a clock glitch/suspend or future caller triggers it. Test: feed NaN time/delta in a harness; add `isfinite` guards in `mu_begin` and clamp `paint_alpha`.

### [S5] `mu_text` measures one byte at/past string end; long words overflow row — Severity: Low (suspected); Category: callback contract/rendering; Location: 1115-1125
Evidence: `w += ctx->text_width(font, p, 1);` when `p` points at `'\0'` (empty text, or final word) — comment at 1228-1231 says the engine callback treats `len<=0` as whole-string, implying len==1 reads that byte; a word wider than the row is drawn anyway, clipped only by panel clip, not row rect.
Why suspect: depends on `mu_text_width` implementation (not read); if it stops at NUL, harmless. Test: ASan with heap-allocated exact-size string ending a paragraph; check callback reads. Fix: skip width add when `*p=='\0'`.

### [S6] One-frame stale geometry: scrollbar reservation and button press re-entry — Severity: Low (suspected); Category: UI feel; Location: 1726-1729, 1157-1165
Evidence: `scrollbars` decides `body->w -= sz` from `cnt->body.h` (previous frame) vs current `body`; `pressed_button`/`button_was_held` never cleared when button stops being drawn.
Why suspect: window resize crossing the overflow threshold jitters content width for a frame; a button pressed, hidden while held, then re-shown after release sees `button_was_held && !held`, resets `press_time`, and plays a phantom 2px push. Test: resize a scrolling panel across threshold; press-hide-release-show a button. Fix: compare against `body->h`; clear press state in `mu_begin` if not drawn last frame (track frame stamp).

### [S7] Unbounded `sprintf` into 128-byte format buffers — Severity: Low (suspected); Category: buffer overflow (latent); Location: 1490/1524, 1534/1569, 1579/1602, 1464
Evidence: `char buf[MU_MAX_FMT+1]; sprintf(buf, fmt, v);` with caller-supplied `fmt`.
Why suspect: found callers use `""`, `"%.0f"`, `MU_SLIDER_FMT`; with float values those fit easily (max ~39 chars). A future `"%200.2f"`-style fmt or double `MU_REAL` change overflows stack. Fix: `snprintf(buf,sizeof buf,fmt,v)` — zero behaviour change today.

### [S8] Command-chain assumptions on exhaustion / pre-root drawing — Severity: Low (suspected); Category: rendering/state; Location: 427-449, 707-717, 884-897
Evidence: `mu_end` assumes `command_list.items[0]` is the first root's jump and overwrites its `dst`; `mu_next_command` loops `while (ptr != end)` following `jump.dst` with no NULL/cycle/bounds check; text/icon clip-reset `mu_set_clip(unclipped)` can itself fail on a full list, leaving the renderer clipped for jump-reached commands allocated earlier in another root (later internal commands are larger than a clip command, so they would also fail).
Why suspect: requires drawing outside a root container, rendering before `mu_end`, or filling 256KiB of commands (very long chat/server list in one frame). Test: force small `MU_COMMANDLIST_SIZE` build and open busiest screen; check for missing/clipped tail UI rather than hang. Fix: track first-command-is-jump explicitly; bound jump following by list range.

## Gameplay / physics / feel risks
No gameplay/physics simulation here; risks are UI feel: slider stepping (F1) is dead code for current callers; disclosure lag (F4), button press snap-in (F15), title/close overlap (F17), scrollbar wheel dead zone (F10), possible drag-scroll drop (S1), entrance clipping pops (S3) and stale-geometry jitter (S6) are the perceptible ones. Animation/scroll easing itself is frame-rate independent (exponential in dt, L243/L338) and correctly snaps under reduced motion or dt>0.25s. Any-mouse-button focus steal (1099: right/middle press focuses a button without submitting) is worth a feel check but may be intentional for right-click numeric entry.

## Suggestions (not bugs)
- Replace remaining `sprintf` with `snprintf` (S7) and `strtod` with checked parse (F9 fix covers it). Low effort, removes a class.
- `mu_check_clip` edge strictness (508-509): rect exactly abutting clip returns PART not ALL, emitting useless clipped text/icon commands. Change `>`/`<` to `>=`/`<=` for culling; tiny command-list saving.
- Identity by pointer (`&state`, `&buf`, `&value` at 1177/1481/1494): reused stack slot for a different control inherits focus/edit state. Document, or prefer label-based ids where available. Medium effort, behaviour risk — audit call sites first.
- `textbox_cursor_from_x` is O(n^2) via repeated prefix measuring (1242-1248) on every drag frame; cache prefix widths or binary-search if fields get long (chat input). Low priority at current lengths.
- `expect` aborts in release on stack imbalance/pool exhaustion (31-48): consider returning error/degrading for pool-full instead of aborting a match. Design decision, medium effort.
- Deduplicate `draw_frame` vs the blend branch's frame rules (120-131 vs 280-289) before they drift; extract a helper taking fill colour.
- `mu_begin` dt has no upper clamp except scroll's 0.25s snap; clamp dt to e.g. 0.1s for animation to avoid post-suspend jumps. One line.

## Cross-file checks
- microui.h (grep extracts): `MU_COMMANDLIST_SIZE` 256KiB, pools 48/48, `MU_REAL float`, `MU_REAL_FMT "%.3g"`, `MU_MAX_FMT 127`, `mu_clamp/min/max` macros (NaN-propagating, F9), colour enum order ending `MU_COLOR_SCROLLTHUMB` (F7), `input_text[1024]`, `number_edit_buf[127]`, anim/textbox/scroll field layout.
- Caller greps across src/ (excluding microui.c): panel callers pass 0/`MU_OPT_NOHSCROLL` only (F3 latent); `mu_slider_ex` callers pass step=0 (hud.c:8323,8341; F1 latent), NOINTERACT callers are static labels/buttons plus friend-code textbox hud.c:7987 (F2 latent), and no external `mu_draw_control_frame`/`mu_push_command`/`mu_set_clip`/pool-helper caller was found; slider/number fmts are `""`/`"%.0f"`/`MU_SLIDER_FMT` (S7); `mu_init_keep_treenodes` at hud.c:555 with callbacks reinstalled after (hud.c:561-564); `ctx->time = window_time()`, `reduced_motion` set per frame (main.c:1816-1817); `smooth_scroll` off for chatlog (hud.c:558); direct-scroll callers are TOUCH_MOVE handlers hud.c:7523/8841/9550 and window.c:1681 guarded by `!holding_widget` (S1); paint-motion settings-row travel is `5.0F * hud_ui_scale()`, duration 0.135 (hud.c:581-584, S3); renderer loop `mu_next_command` main.c:1832, `mu_render_surface` main.c:1846/hud.c:2275. No other files read in full.

## Coverage statement
Read all 1920 lines: 1-1600 and 1601-1920 numbered, plus one batched cross-file grep call (header constants + caller sites above). Not verified: `mu_text_width` callback contract (S5), direct-scroll caller context (S1), per-frame distinct container count (S2), renderer handling of command types/clip state (S8), and any runtime/visual behaviour — animation, clipping and scroll feel findings are from code reasoning only. F8 was folded into S3 and is not counted separately; verification pass 1 re-read all 1920 lines and re-grepped caller/header contracts (see log).


## Verification pass 1
- Source lines re-read: 1920; findings checked: 20 (12 confirmed + 8 suspected originally; F8 placeholder not counted); corrections: 10 grouped - (1) coverage ranges tile contiguously and IDs/findings count updated; (2) header verdict and F1 severity/caller status (Medium->Low, no nonzero-step caller, typed-entry bypass note); (3) F2 severity/caller status/qualification (Medium->Low, static NOINTERACT callers); (4) F6 eviction-slot and abort conditions qualified; (5) F7 OOB path condition and caller status; (6) F9-F13 minor expansions/qualifications (invalid numeric parse, wheel area, stale-hover false negative, negative-size overflow, layout memcpy/get_layout scope); (7) S1 severity/context (Medium->Low suspected, TOUCH_MOVE/window guard, zero-direct note); (8) S3/S4/S8 qualifications/mechanism corrected; (9) removed F8 placeholder heading; (10) gameplay/cross-file/coverage-statement consistency updates.
- False positives removed/downgraded: none removed; no finding judged a false positive. Severity downgrades only: F1, F2, S1. Promoted: none.
- Missed findings added: F14 (empty/absolute-only container sentinel content_size vs autosize), F15 (button press offset snap-in), F16 (id/pool helper validation and id-0 pool match), F17 (title text under close button).
- Coverage fixes: blank-line gaps closed; ranges now tile 1-1920 contiguously (51-133, 134-176, 177-306, 307-373, 374-458, 459-515, 516-616, 617-688, 689-766, 767-866, 867-927, 928-1031, 1032-1103, 1104-1196, 1197-1460, 1461-1608, 1609-1670, 1671-1750); finding IDs in coverage rows updated for F14-F17.
- Remaining unverified: `mu_text_width` callback contract (S5), whether synthetic touch sets `mouse_down` before TOUCH_MOVE (S1), per-frame distinct container count (S2), renderer clip/command handling on exhaustion (S8), whether an autosize popup/window is ever drawn empty in practice (F14), long-title occurrence (F17), and all runtime/visual behaviour.
