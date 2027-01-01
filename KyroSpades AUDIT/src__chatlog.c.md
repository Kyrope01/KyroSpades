# Audit: src/chatlog.c
- Lines/bytes: 2492 lines, 90347 bytes. Role: full-screen chat-log HUD — builds a cached visible-line list from persisted chathistory plus the live session log, renders it in microui panels, and implements text selection/copy, player filtering, find-in-chat, URL detection with a confirmation modal, context menus, scroll anchoring/bottom-stick, and keyboard/mouse/touch entry points. Overall risk verdict: **Medium** — no memory-safety break under current cross-file buffer contracts (both raw sources are `char[256]`), but several confirmed functional/UX defects: newest messages can be truncated away entirely, click/selection state races the render frame, indices go stale across rebuilds, overlays are drawn inside a clipped panel, and right-click/hover hit-testing ignores the content rect. Untrusted chat text is handled mostly defensively (bounded copies, URL scheme allowlist, OS-opener safety check downstream).

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-40 | License, includes, fwd decls | GPL header; stdlib/string/stdio/math + game headers; declares hud_common helpers, resolve_mouse_target | OK |
| 41-123 | Constants, `visible_line`, global state, cache state | MAX_LINES 2048, ring 128 (unused here), scaled text/row height, line array, selection, scroll/cache bookkeeping | F1, F5, S8 |
| 124-191 | Context-menu/filter/link-modal state | Scaled menu metrics, menu/filter/modal/pending-URL/cursor/content-rect state | F13 |
| 192-270 | Find-in-chat state | Query/match caps, raw F/A key codes, match array + per-line index, nav/scroll pending, widget rects | OK |
| 271-343 | URL scan, linkmodal open/close | `is_url_byte`, trailing-punct strip, `scan_urls`, `url_at_position`, modal open (clears selection/menu) | F12 |
| 344-403 | Strip/measure/selection helpers | `strip_color_codes_n`, prefix width, char-at-offset, ordered selection, has_selection | F3, F16, S8, S9 |
| 404-438 | build/copy selection text | malloc exact-size copy of selected plain ranges, clipboard | F5, F11 |
| 439-552 | Context-menu show/hit | Copy/filter/clear/select-all menus, preview truncation, window clamping | F13 |
| 553-627 | Filter, select-all, menu commit/render | filter set/clear/active, select all non-placeholders, commit dispatch, menu draw | F5, F11 |
| 628-749 | Link modal layout/render | Font-derived sizing, URL preview truncation, dim+box+buttons | F12, F13, F17 |
| 750-844 | Name/hover/colour helpers | name_at_position, hand cursor, readable_colour lift, inline/packed colours | F3, F18, Suggestions |
| 845-947 | Name extract, day labels, placeholders | extract_player_name, day_index, day/session/hidden separators | F10, F14, S2 |
| 948-997 | emit_chat_segment/line | Per-segment visible rows, `\n` splitting (cap 16), name/colour assignment, URL scan | F10 |
| 998-1096 | Cache invalidation + build_visible_lines | Version/filter/day check; history then live session into lines[] with filtering | F1, F5, F14, S3 |
| 1097-1134 | resolve_mouse_target | Snap mouse y to line, x to char via prefix widths | F3, F16 |
| 1135-1273 | Search find/recompute/nav | ASCII-CI search, match rebuild + per-line index, nav request apply | OK (cap noted) |
| 1274-1452 | Search edit/input/layout | Open/close, selection edit, UTF-8-aware cursor, text input, paste, bar layout | F7, F8, F9 |
| 1453-1632 | Search bar render/click | Query/caret/counter/buttons with clip rect; click dispatch | F13, F19 |
| 1633-1791 | render_chat_line | Layout row, clip cull, placeholder/search/selection highlights, coloured runs, URL pass | F11, F16, F17, S8 |
| 1792-1841 | hud_chatlog_init, ui_images | Reset state, chathistory_reset, cursor reset; icon textures (resize untouched, caller inits it) | S6 |
| 1842-2131 | hud_chatlog_render | Poll, sidebar, search/filter bars, content panel, rebuild, scroll anchor/bottom-stick/search scroll, load-history button, all lines, pending anchor/drag, menu/modal draw, hover cursor | F1, F4, F6, F15, F17, F19 |
| 2132-2283 | hud_chatlog_keyboard | Esc layering, Ctrl+F/A/C/X/V, search editing/nav, copy/select-all | F7 |
| 2284-2469 | hud_chatlog_mouseclick | Modal/menu/search/filter dispatch, content-rect rejection, Ctrl-copy, Shift-extend, pending URL, release commit, RMB menus | F2, F3, F5, F18 |
| 2470-2492 | mouselocation/touch/hud struct | No-op move; touch only sets mouse loc; hud vtable (scroll = NULL) | S4, S10 |

## Confirmed bugs

### [F1] Visible-line cap truncates the *newest* messages, not the oldest — Severity: High; Category: logic/data loss; Location: 1038, 1080, 2051-2053
Evidence: `for(i=0;i<hc && line_count<CHATLOG_MAX_LINES;i++)` (history oldest→newest), then live loop `for(k=0;k<session_log_count && line_count<CHATLOG_MAX_LINES;k++)`.
Why wrong: the 2048 budget is spent oldest-first; once history (plus separators/placeholders/segments) fills it, the current session is never emitted. Nothing reserves space for live lines or drops from the front.
Trigger: session log alone suffices — SESSION_LOG_MAX is 4096 (common.h:185), double the visible cap, so after 2048 session rows the newest are never emitted even with no history; likewise history rows ≥2048 or history+session >2048. Cross-file, chathistory storage is a dynamically grown array (chathistory.c:45-64) with no cap seen.
Effect: chat log bottom-sticks to ancient history; new messages invisible in the log (search/filter/copy also miss them) while appearing in the live HUD — looks like logging stopped.
Suggested fix: build newest-first or compute a start offset: count total rows (incl. separators) and skip oldest history rows so the last ≤2048 rows, always including all session rows, are emitted; or cap chathistory_count below 2048−session.

### [F2] Press/release can outrun the render frame: URL clicks fail/open wrongly, phantom selection — Severity: Medium; Category: state race/frame dependence; Location: 2056-2075, 2373-2422
Evidence: press only sets `pending_anchor=1; lmb_dragging=1;` anchor is resolved later in render; release computes `dragged = !(sel_anchor_line==sel_active_line && ...)` from whatever selection state exists then; release never clears `pending_anchor`. `pending_url_press_x/y` are stored (2388-2389) and never read.
Why wrong: a fast click (press+release between frames, or low FPS) is judged against the *previous* selection: with a prior selection `dragged=1` so the URL never opens; with none it opens, then next render still applies pending_anchor at the release point, leaving a caret selection after the click/modal. Early-return press paths (ctxmenu 2302, search 2313, filter 2315/2321, outside-content 2332, Ctrl-copy 2348, Shift-extend 2355) also don't clear a stale `pending_url_*` from an earlier press whose release was missed, so a later unrelated release can commit it.
Trigger: click a URL quickly after selecting text; or press URL, release outside window/focus loss, then click a menu. Touch tap is guaranteed to hit this — window.c:1611-1613 synthesises press+release back-to-back with no render between.
Effect: intermittent link clicks, selection appearing after click, rare unexpected modal.
Suggested fix: resolve anchor synchronously on press (rects from last frame are already used for URL resolution), clear `pending_anchor`/`pending_url_*` on release and on every consumed-press path, and use press x/y distance for the drag test as the comment promises.

### [F3] Character hit-testing uses caret rounding: right half of last URL/name char misses, neighbour falsely hits — Severity: Medium; Category: input/geometry; Location: 374-385, used 758-764, 2383-2384, 2438-2441
Evidence: `return (rel_x - prev_w < w - rel_x) ? (i-1) : i;` — nearest boundary, correct for caret placement.
Why wrong: reused for cell hit-tests (`url_at_position` requires `char_offset < urls[i].end`; name requires `ch < ne`). Clicking the right half of the final URL/name glyph returns `end`/`ne` → miss; clicking the right half of the glyph before the span returns `start` → false hit. Hover hand-cursor flickers identically.
Trigger: click right half of last character of a link or player name.
Effect: links/names feel broken at edges; filter menu fails to open; occasional wrong-span activation.
Suggested fix: add a floor variant for hit-testing (largest i with prefix_width(i) ≤ rel_x, clamped to plain_len−1 for cell purposes) and keep rounding only for selection caret/drag.

### [F4] "Load previous chat" triggers in render, bypassing menu/modal and starting a selection — Severity: Medium; Category: input dispatch; Location: 2016-2039, 2300-2394
Evidence: `if(!loading && hov && (ctx->mouse_pressed & MU_MOUSE_LEFT)) chathistory_request_load();` with no `ctxmenu_visible`/`linkmodal_visible` check; the same press in mouseclick falls through to `pending_anchor=1` because the button is inside `content_body_rect`.
Why wrong: two independent dispatch paths for one press. A click meant to dismiss/commit the context menu (consumed at 2302-2306) still loads history if it lands over the button; a modal button click overlapping it (small window) likewise. Every load click also anchors/clears text selection on release (2420-2422).
Trigger: right-click menu over the load button, left-click it; or simply click Load with an existing selection.
Effect: unexpected history load, lost selection.
Suggested fix: handle the button in mouseclick with the same priority chain as search/filter buttons (after menu/modal), store its rect during render, and exclude its rect from selection anchoring.

### [F5] Selection / pending-URL / search-current indices go stale across rebuilds — Severity: Medium; Category: stale state; Location: 1946-1955, 1960-1968, 554-568, 596-606
Evidence: rebuild on version/filter/day change does not invalidate selection except the narrow prepend case `cur_hc>prev_hc && prev_count>0`; `filter_set/clear` and the server-toggle (2324) don't clear selection; search recompute only clamps `search_current` (1235-1241).
Why wrong: indices are positional. Filtering, day rollover, hidden-placeholder merge/split, or session-log shift-on-full (main.c:263-268 memmoves all entries down) renumbers lines under a live selection/pending URL. Copy then yields different text than highlighted; a pending URL can resolve to a different link with the same span index; search focus jumps to a neighbouring match on each new message once the session log is full.
Trigger: select text, right-click a name → filter (selection now points elsewhere), Ctrl+C; or keep selection while chat flows in a full session log.
Effect: wrong text copied, wrong URL modal, search highlight hopping.
Suggested fix: clear selection + pending URL on any rebuild that isn't a pure append; for appends, adjust indices by the known delta; track search_current by (line content/offset) or re-anchor to nearest match ≥ old position.

### [F6] Auto-scroll detection misses new messages once session log is full — Severity: Medium; Category: logic; Location: 1971-1999
Evidence: `live_changed = (session_log_count != prev_session_count); messages_changed = live_changed || top_raw pointer changed || top_len changed;` where top_raw is `lines[line_count-1].raw`.
Why wrong: when the session log is full, count stays at max and entries shift in place (main.c:263-275), so the last line's raw pointer is the same array slot; if the new message's plain_len equals the previous last message's, `messages_changed=0`. Same if the last line is a placeholder (`raw==NULL`, stable len). A version counter exists (`session_log_version`, already used for cache invalidation) but isn't used here.
Trigger: long session at cap, user parked at bottom, incoming message same length as previous (e.g. "gg" after "gg").
Effect: view stops following chat intermittently; user misses messages thinking they're at bottom.
Suggested fix: `messages_changed = (session_log_version != prev_session_version) || history version changed with append`, keeping prepend exclusion via the existing history-count logic.

### [F7] Search bar captures Ctrl+C even with no search selection, contradicting stated behaviour — Severity: Low; Category: logic; Location: 2173-2196 vs 2276-2278
Evidence: comment says "Ctrl+C still copies the chat selection"; code: inside `search_visible`, `if(key==WINDOW_KEY_C && mods){ search_copy_selection(0); return; }` and `search_copy_selection` no-ops when no search selection (1362). Chat copy at 2276 requires `!search_visible`.
Trigger: open Ctrl+F, select chat text with mouse, Ctrl+C.
Effect: nothing copied, silently.
Suggested fix: fall through to `copy_selection_to_clipboard()` when `!search_sel_active()` (same for Ctrl+X).

### [F8] Text input reaches the search query while the link modal is up — Severity: Low; Category: modal leak; Location: 1395-1425; caller main.c:2042-2044
Evidence: `chatlog_search_text_input` checks only `search_visible`; dispatcher forwards whenever `chatlog_search_active()`. Keyboard handler blocks keys under modal (2161) but the separate text-input path doesn't. `linkmodal_open` also doesn't clear `lmb_dragging/pending_anchor`.
Trigger: Ctrl+F, click a URL, type while modal shown.
Effect: query changes/highlights jump behind modal; on cancel the search has silently mutated.
Suggested fix: early-return in text input (and clear pending/drag state in linkmodal_open) when `linkmodal_visible`.

### [F9] Paste into search is rejected wholesale if it contains any control byte — Severity: Low; Category: input handling; Location: 1403-1406, 1429-1433
Evidence: `if(c < 0x20) return;` over the whole clipboard string.
Trigger: paste "gg\n" or any multi-line clipboard (very common) into find bar.
Effect: paste silently does nothing; user concludes paste is broken. DEL (0x7F) is conversely accepted into the query and rendered.
Suggested fix: truncate at first control byte (or strip them) instead of rejecting; also reject 0x7F.

### [F10] Newline-segment handling: >15 segments truncated; name extraction ignores segment bound — Severity: Low; Category: logic; Location: 854-875, 961-964, 980-997
Evidence: split loop emits at most 15 newline-terminated segments (`seg < MAX_SEGMENTS-1`), then emits the remainder as a 16th segment; `strip_color_codes_n`/render stop that remainder at its first `\n`, so segments 17+ vanish. `extract_player_name(vl->raw,...)` has no length parameter and scans to `\0`, past the segment's `\n`.
Trigger: message with ≥16 newlines; or first segment `\x01Name` with `\x06` only in a later segment.
Effect: tail of long multi-line messages lost in log (copy/search too); bogus name span (name_len > segment plain_len, includes newline/second segment) → wrong filter colour/name hit area. Also a 0xFF byte inside a name is kept by extract but stripped from plain (354), so extracted name ≠ plain name, RMB-filter never matches it, and name_len overruns the plain name by one char into the following text.
Suggested fix: raise/emit remainder segments in a loop (bounded by line cap); pass raw_len to extract and stop at `\n`/bound; treat 0xFF consistently in both.

### [F11] Placeholder rows are selectable and copied as if they were chat — Severity: Low; Category: consistency; Location: 405-431, 2056-2075, 576-594
Evidence: `build_selection_text` copies `lines[i].plain` for every row in range, including placeholders; pending-anchor/drag resolution doesn't skip placeholders; only select-all endpoints and search skip them.
Trigger: select-all → copy; or drag across a day separator.
Effect: clipboard contains "Today • …", "Session • 12:03", "3 messages hidden" lines the user never saw as messages; pasting into chat re-posts UI chrome.
Suggested fix: skip placeholder rows in build_selection_text (still emitting the newline join), and snap anchors off placeholders.

### [F12] URL detection/preview weaknesses: case-sensitive scheme, balanced-paren stripping, host can be hidden in preview — Severity: Medium; Category: security/UX; Location: 271-318, 659-678
Evidence: only lowercase `http://`/`https://` match (302-303); `url_strip_trailing` unconditionally strips `) ] }` (287); modal preview truncates to inner width/156 bytes with "..." (663-677) while the real URL can be ~255 bytes.
Why wrong: `HTTPS://…` never linkifies; Wikipedia-style `…/Foo_(bar)` opens a truncated URL; and `https://trusted.example.<long padding>@evil.example/…` shows only the trusted-looking userinfo in the confirmation, hiding the real host — undermining the modal's purpose. Mitigations present: scheme allowlist, quote/backslash/control exclusion, downstream `window_open_url` safety check (window.c:1743-1746).
Trigger: another player posts such a link; victim clicks, reads preview, confirms.
Effect: phishing via confirmation dialog; broken legit links.
Suggested fix: case-insensitive scheme match; strip trailing `)` only if unbalanced; in preview, always show scheme+host (parse authority, flag userinfo with a warning) even when truncating the path.

### [F13] Fixed-pixel metrics break at UI scale / small windows (menu, modal, filter, search) — Severity: Medium; Category: layout; Location: 482-509, 640-692, 1492-1495, 1882
Evidence: `ctxmenu_label_width` has no window clamp (unlike `ctxmenu_width` 128-136) so filter menu can run off-screen with x clamped to 0; linkmodal width clamps to 92% but height/buttons never clamp — `y = window_height/2 - h/2` can go negative and buttons overflow the box/off-screen on short windows, while clicks are still consumed modally (2288-2298, Esc only escape); filter "Clear" button fixed `btn_w=72` unscaled while bar height/font scale; search `counter_reserved=70` unscaled and query has no horizontal scroll — caret pins at `query_max_x-2` (1529) and typed tail is clipped invisible.
Trigger: UI scale 200%/mobile base, long player name filter, small/short window, long search query.
Effect: clipped/unreachable controls, typing blind in find bar, modal buttons off-screen.
Suggested fix: clamp label width like ctxmenu_width; clamp modal h and button widths to window; derive 72/70 from text_width; scroll query so caret stays visible.

### [F14] Separator/placeholder ordering and labelling glitches — Severity: Low; Category: cosmetic logic; Location: 890-947, 1036-1095
Evidence: hidden-placeholder is emitted before the day separator (1050-1056) so a hidden run spanning midnight is attributed to the previous day; `diff<=0` labels future-dated lines "Today" (896); "This week/month" are rolling 7/30-day windows, not calendar periods; current-session separator is emitted before filtering live lines (1077-1092) so it can appear with zero visible session lines (all filtered) followed by a hidden placeholder, and is omitted entirely when history is empty (line_count==0) though present otherwise; separators are emitted even if the following chat line then hits the line cap; a hidden run left over from history is flushed only inside the live loop (1090), after the "Current session" separator (1077-1078), so hidden history is labelled as current-session; `emit_hidden_placeholder` also leaves `hidden_run` unreset when the line cap is full (904-914), so the count is silently dropped/re-attributed.
Effect: misleading grouping; minor visual inconsistency.
Suggested fix: emit day separator before flushing hidden run (splitting run by day if cheap), label future dates with the date only, emit session separator lazily on first visible session line.

### [F15] Scroll-anchor math: search jump uses overwritten scroll; prepend anchor ignores row spacing/button delta — Severity: Medium; Category: scroll logic; Location: 1960-1963, 2088-2125
Evidence: bottom-stick sets `panel->scroll.y = true_max` (2092), then search override computes `content_y = line_screen_y - panel->body.y + panel->scroll.y` (2111) although rects were laid out with the scroll captured at `mu_begin_panel` (layout body offset, microui.c:520; changing scroll.y afterwards does not move this frame's rects). Prepend anchor: `added_h = (line_count-prev_count)*chatlog_text_height()` ignores inter-row spacing (`mu_layout_next` advances by h+style->spacing, microui.c:1018, value set outside this file) and the load-button row appearing/changing height (28 vs 22 vs absent, 2017/2041).
Trigger: press Enter/next-match the same frame a message arrives while at bottom; or load older history.
Effect: jump lands off by the scroll delta (match not at one-third, possibly off-screen); reading position shifts by spacing×added rows on prepend.
Suggested fix: capture scroll.y used for layout before overwriting; compute added height from content_size delta across rebuild, or include spacing and button-row delta.

### [F16] Hot-path quadratic text measurement — Severity: Low; Category: performance; Location: 365-385, 758-770, 1671-1790, 2051-2053
Evidence: `plain_char_at_offset` calls `plain_prefix_width` for every prefix (each re-measures from scratch via font_length, font.c:336+), and `update_hover_cursor` runs it every frame; render_chat_line re-measures prefixes per search hit, selection edge, colour run boundary and URL. A 255-byte line = 255 font_length calls / ~32k char measurements for hover alone; colour-code-per-char chat (untrusted) makes each visible line O(n²) per frame. All 2048 lines also get `mu_layout_row/next` every frame even when clipped (needed for rects/content size, but not free). `visible_lines_inputs_changed` also does localtime+mktime (day_index) every frame.
Effect: frame-time cost while log open, worst with adversarial coloured chat; battery on mobile.
Suggested fix: cache per-line prefix widths at build time (plain is immutable in cache), binary-search char-at-offset, memoise day_index per second.

### [F17] Context menu and link modal drawn inside the clipped content panel (promoted from S1) — Severity: Medium; Category: rendering/clipping; Location: 608-627, 694-704, 2077-2080
Evidence: `ctxmenu_render/linkmodal_render` are called before `mu_end_panel(ctx)` for ChatLogContent; `mu_begin_panel` pushes the panel-body clip (microui.c:1913), `paint_clip` falls back to the clip-stack top (microui.c:739-742), and `mu_draw_rect`/text intersect with it (microui.c:767-775, 880-882). The modal centres on the *window* and dims `mu_rect(0,0,window_width,window_height)`; the menu is clamped to the window, not the content body.
Why wrong: the dim is clipped to the ChatLogContent body (sidebar and search/filter bars stay undimmed), and any part of the menu/modal extending beyond that body is invisible while `ctxmenu_hit`/`linkmodal_hit` (548-552, 629-631) still accept clicks there.
Trigger: open a link modal (dim never covers sidebar/bars); right-click near a content edge so the menu extends over the scrollbar/past the panel, or a small window where the centred modal extends past the panel.
Effect: partially invisible menu/modal with clickable invisible regions; modal does not visually isolate the whole window. Severity Medium, not High: the invisible-button case needs the overlay to extend beyond the panel body.
Suggested fix: render overlays after `mu_end_panel`/`mu_end_window` (or push a full-window clip for them); alternatively clamp the menu to `content_body_rect`.

### [F18] Right-click name/copy menus and hover cursor ignore the content/clip rect — Severity: Low; Category: input/geometry; Location: 758-770, 1098-1134, 2429-2467
Evidence: RMB handling loops every line rect (2430-2452) and checks the copy menu (2454-2457) *before* the content-body rejection (2458-2465); `plain_char_at_offset` returns 0 for `rel_x<=0` (374-375), so a click left of the line rect (e.g. on the sidebar at the same y) yields ch=0, inside a name span starting at 0. A scrolled-off line whose rect lies under the search/filter bar can likewise match. `update_hover_cursor`/`resolve_mouse_target` snap any mouse position to a line/char with no content check, so the hand cursor can appear over the sidebar/search bar when char 0 is a name/URL.
Trigger: right-click the sidebar level with a player line; hover the sidebar/search bar level with a line starting with a name/link.
Effect: filter menu opens from outside the chat area; misleading hand cursor; copy menu available anywhere.
Suggested fix: gate RMB name/copy handling and hover on `content_body_rect` (and mx within the line rect), reusing the LMB outside-content rejection.

### [F19] Search bar renders one frame stale: drawn before lines/matches are rebuilt — Severity: Low; Category: state ordering/jank; Location: 1860-1869 vs 1946-1955
Evidence: `search_render_bar` (counter, red/green query colour from `search_match_count/search_current`, 1500, 1542-1555) runs before `build_visible_lines`/`search_recompute_matches`/`search_apply_nav_request` later in the same render.
Trigger: type/delete in the find bar, or a new message arrives while searching (visible at low FPS / frame hitches).
Effect: for one frame the new query text is shown with the previous query's counter and no-results colouring, then it corrects itself — flickering counter.
Suggested fix: perform the input-change rebuild + match recompute before rendering the search/filter bars (keeping the panel scroll bookkeeping that depends on pre-rebuild counts), or recompute matches before `search_render_bar`.


## Suspected issues / needs runtime test

### [S2] Unchecked localtime dereference + uninitialised date buffer on strftime failure — Severity: Medium (suspected); Category: crash; Location: 893-895, 941-944 (contrast day_index 879-880 which checks)
Evidence: `struct tm tm = *localtime(&when);` twice; `strftime` return ignored, `date[32]`/`buf[16]` uninitialised.
Trigger: history timestamp parsed from the log file (chathistory.c:286) with no range validation in parse_log_timestamp (chathistory.c:157-169: sscanf + mktime, no field checks; mktime failure returns -1, indistinguishable from a real 1969 time) reaching a value localtime/strftime cannot represent on the target libc.
Test: craft history log with extreme timestamps (year 0/99999, negative) and open log. Fix: check NULL, fall back to epoch label; initialise buffers / check strftime return.

### [S3] Stored raw pointers into session storage vs concurrent mutation (history part disproven) — Severity: Low (suspected); Category: lifetime/threading; Location: 957, 1039-1066, 1722-1765; chathistory.c:125-129
Evidence: `lines[].raw` points into chathistory/session arrays and is dereferenced at render; `chathistory_get` returns `&public_state.lines[i]` after unlocking the mutex. Session log shifts in place on append-when-full (main.c:264-267).
Why downgraded: history is now verified safe by design — the worker builds a separate result, `chathistory_poll` (render thread, 1844) prepends it and bumps the version (chathistory.c:360-373), and `chathistory_get` documents the line stays put until poll/reset on the reader thread (chathistory.c:123-129). The remaining unknown is only whether `chat_add`/session-log mutation (main.c:263-275) is always on the render thread; if a network thread called it, the in-place shift would race render.
Test: ThreadSanitizer build, load history + receive chat while log open. Fix if needed: copy raw into visible_line (plain already copied; colour runs could be precomputed), or hold lock across build+render.

### [S4] Touch: tap/long-press/scroll synthesised upstream, but text-selection drag likely unavailable — Severity: Low (suspected); Category: input/platform; Location: 2475-2477, 2487
Evidence: `hud_chatlog_touch` ignores finger/action/dx/dy, only `window_setmouseloc(x,y)`; scroll callback is NULL (2486). Upstream window.c does synthesise tap as LMB press+release (1611-1613), long-press as RMB (1690-1697), and drag as panel scroll (1679-1684), so basic tap/menu/scroll work (tap hits F2). But drag LMB press is only synthesised when `ctx->hover_is_draggable` (1673-1674), which text rows presumably are not, so drag-select/copy on touch likely scrolls instead.
Test: on Android/iOS build, drag across chat text and check selection vs scroll; tap a URL (F2). Fix if confirmed: synthesise LMB press on drag-start over the content body, or add a long-press-drag selection mode.

### [S5] Hand cursor and drag state not reset on leaving the HUD / focus loss — Severity: Low (suspected); Category: stuck state; Location: 758-770, 1828-1831, 2156-2158
Evidence: cursor reset only in init; Esc path `hud_change(&hud_ingame)` doesn't reset `hand_cursor_active`, menu/modal/search/filter state; no focus-loss hook clears `lmb_dragging`.
Test: hover a URL (hand cursor), Esc to game — check cursor; press-drag, Alt-Tab, release outside, return — check selection following mouse. Fix: reset in a leave/deinit path or on hud_change away.

### [S6] One-frame-stale hit rects after resize/layout toggle — Severity: Low (suspected); Category: input; Location: 164, 266-269, 190, 1929
Evidence: filter/search/content rects are captured during render and consumed by mouseclick; a resize or Ctrl+F between render and click uses previous geometry. First frame before any render: content_body_rect is 0×0 so the outside-content rejection (2332) is skipped and a press anywhere anchors selection.
Test: resize window and click immediately; click during first frame. Likely minor/self-healing next frame.

### [S8] Latent unbounded strip / read-before-bound-check, safe only by current contracts — Severity: Low (suspected); Category: memory robustness; Location: 348-359, 1736-1740
Evidence: `strip_color_codes_n` writes `dst[j++]` with no dst capacity; sole dst is `plain[256]` and both sources are `char[256]` NUL-terminated (common.h:186, chathistory.h:14), so max plain is 255+NUL — safe today. Render loop reads `raw[i]` before checking `i>=raw_len` (1736-1737), relying on a readable byte at segment end.
Test: none needed now; add dst cap parameter and reorder bound check to keep it safe if raw size ever grows.

### [S9] UTF-8/CP437 byte handling: 0xFF deleted, selections/previews can split characters — Severity: Low (suspected); Category: text encoding; Location: 354, 1739, 452-463, 663-678, 374-385
Evidence: byte 0xFF is stripped from plain and skipped in render (reserved marker? no producer found in grep); selection offsets are byte-based with per-byte prefix widths, so drag-select/copy and menu/modal previews can cut a multibyte sequence, producing invalid UTF-8 for clipboard/font.
Test: post emoji/accented text and a 0xFF byte, select partial glyph, copy/paste; check rendering of truncated preview. Fix: snap selection/preview boundaries to UTF-8 lead bytes (search editing already does this, 1347-1359).

### [S10] Mouse wheel likely scrolls log behind modal/menu — Severity: Low (suspected); Category: modal leak; Location: 2486 (scroll NULL), 1849-1923
Evidence: no scroll handler to swallow wheel events; scrolling is presumably microui panel handling, which doesn't know about linkmodal/ctxmenu state.
Test: open link modal, scroll wheel over panel. Fix: gate panel scroll on modal/menu visibility in render or add scroll callback.

## Gameplay / physics / feel risks
No physics/world simulation in this file. Feel risks are UI-feel only: F2/F3 (clicks intermittently missing), F6/F15 (scroll not following/jumping), F16 (frame cost while log open, adversarial coloured chat), F17/F18 (clipped overlays, sidebar hit-testing), S4 (touch selection). Chat-log is a menu HUD (render_world off in vtable), so no in-world jank beyond frame time.

## Suggestions (not bugs)
- Precompute per-line prefix widths and colour runs at build time; removes most of F16 and simplifies render_chat_line. Effort: medium; risk: cache invalidation on font/scale change must be added (scale change currently doesn't invalidate visible lines — widths are recomputed per frame, which is why it works today).
- Unify the four ctxmenu_show_* clamp blocks and the repeated hit-rect tests into helpers; the duplication is how F13's missing clamp happened. Effort: low.
- readable_color phase-2 overshoots TARGET substantially (pure blue → ~(200,200,255), luminance ~203 vs target 85; documented as intentional) and inline code 4 (pure red, luminance ~54) bypasses the lift entirely (829) while team red is lifted — consider lifting codes 4/7 for consistency. Effort: trivial; purely aesthetic.
- Add keyboard scrolling (PageUp/PageDown/Home/End) for the log; currently mouse-wheel only. Effort: low-medium (needs panel scroll access from keyboard handler).
- Show a "+N more" indicator when search matches hit the 4096 cap instead of a clamped counter that looks exact (205, 1546-1547); likewise indicate when F1 truncation drops lines. Effort: low.
- `CHATLOG_RING_SIZE` (56) and `prev_content_h` (1931, cast to void) are dead; remove to avoid implying a dependency on chat[][] that no longer exists. Effort: trivial.

## Cross-file checks
- common.h:169,183-192 — `chat[3][128][256]`; SESSION_LOG_MAX 4096, `session_log_raw[][256]`, count/version contract. Why: F1, F6, strip dst bound (S8).
- main.c:229-275,301-323 — session log shift-on-full, strncpy+NUL, version++ on append/clear. Why: F5, F6, S3.
- main.c:2042-2044 — search text-input dispatcher gates only on search_active. Why: F8.
- main.c:1860-1865 — ui_images caller initialises `resize=false`. Why: 1834 ignoring resize is safe.
- chathistory.h:13-16, chathistory.c:45-64,106-129,157-169,284-297,360-373 — raw[256], dynamic growth/no cap seen, count/version/get (pointer returned after unlock, stable until poll/reset), unvalidated timestamp parse, poll merges worker result on reader thread. Why: F1, S2, S3.
- hud.c:425-430 — hud_ui_scale clamps pct 100-200 (base scale not read). Why: scaled metrics can't be ≤0 via settings.
- hud.c:452-458,561-562 — mu_text_width treats len≤0 as strlen. Why: `text_width(...,0)` calls throughout are correct, not zero-width.
- hud.c:1743-1745 — inline codes 1/2 team, 3 spectator white. Why: colour mapping sanity.
- font.c:336-344 — font_length does font_find + per-char stbtt loop. Why: F16 cost model.
- microui.c:520,739-742,767-775,1017-1018,1902-1919 — layout body offset by scroll at push time; paint_clip falls back to clip-stack top; mu_draw_rect/text intersect it; layout_next adds style spacing; mu_begin_panel pushes panel-body clip. Why: F17 (promoted from S1), F15.
- window.c:1743-1762 — window_open_url safety check + SDL/ShellExecute. Why: F12 mitigations.
- window.c:237,403-410,1423-1430 — mods masked to Ctrl|Super (GLFW) / Ctrl|GUI (SDL) before dispatch, so S7 removed. window.c:1611-1613,1673-1684,1690-1697 — touch tap/long-press/drag-scroll synthesis. Why: F2, S4. hud.h:34-40 — hud vtable field order (scroll slot NULL). Why: S10.
- Arithmetic: hover worst case 255 prefix measures ≈32,640 char-steps/frame; linkmodal preview max 156+"..."+NUL = 160 exactly fits.

## Coverage statement
Read in full: lines 1-1600 and 1601-2492 (entire file, 2492 lines), plus the single batched cross-file grep above (snippets only, no other file read whole). Could NOT verify: exact sidebar geometry / how far F17 clipping extends in practice, libc localtime range for S2, whether chat_add is ever called off the render thread (S3), hover_is_draggable over text rows (S4), style->spacing value (F15), hud_ui_base_scale range, font renderer behaviour on invalid UTF-8 (S9), and any runtime/visual behaviour — no build or execution was performed. Verification pass 1 additionally checked paint_clip/panel clip, SESSION_LOG_MAX, mods masking, touch synthesis, and chathistory parse/poll (see cross-file checks).

## Verification pass 1
- Source lines re-read: 2492; findings checked: 26 (F1-F16, S1-S10); corrections: 13 — (1) header/coverage/cross-file ID updates, (2) F1 SESSION_LOG_MAX=4096 trigger, (3) F2 touch-tap trigger, (4) F10 segment count 17+ and 0xFF span overrun, (5) F14 hidden-run-after-session-separator and cap-full unreset count, (6) F15 layout-scroll capture and spacing conditional, (7) S2 unvalidated parser evidence, (8) S3 downgrade, (9) S4 rewrite/downgrade, (10) S7 removal, (11) S1 promoted to F17 at Medium, (12) F18 added, (13) F19 added; false positives removed/downgraded: S7 removed (mods are masked to Ctrl|Super/GUI in window.c), S3 and S4 downgraded Medium->Low; missed findings added: F18 (RMB/hover ignore content rect), F19 (search bar one frame stale); coverage fixes: none to ranges (table already tiled 1-2492 contiguously), only finding-ID references updated (S1->F17, S7 dropped, F18/F19 added); remaining unverified: sidebar geometry/F17 extent, libc localtime range (S2), chat_add thread (S3), hover_is_draggable over text (S4), style spacing value (F15), hud_ui_base_scale, invalid-UTF-8 font behaviour (S9), all runtime/visual behaviour.
