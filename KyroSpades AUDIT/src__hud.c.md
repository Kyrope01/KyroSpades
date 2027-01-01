# Audit: src/hud.c
- Lines/bytes: 10080 lines, 544584 bytes.
- Role: The entire client HUD/menu layer: in-game overlay (health/ammo/chat/minimap/scoreboard/objectives), all input handling (keyboard/mouse/touch) for gameplay actions (tools, grenades, block lines, team/weapon select), and every menu screen (server list + news strip, Tower Defense, settings, skins, controls, macros, demos, recording/replay, singleplayer). It also owns several network/file surfaces: server-list JSON, a remotely-fetched news book and its pictures, pinned-server and TD score files, and join/connect orchestration (`server_c`).
- Overall risk verdict: **Medium.** 16 confirmed findings (1 High, 5 Medium, 10 Low) and 11 suspected. No remotely-triggerable memory corruption was confirmed in this file — recent hardening is visible throughout (bounded copies, clamped JSON counts, deferred joins, mutex around the server list). The confirmed defects are mostly state/logic bugs with real player impact: Escape from several menus disconnects a live match, macros fire while typing in chat, the TD map pick goes stale, both TC score displays count only team-1 territories, a failed server-list fetch retries with no backoff, and the remote news book can trigger unbounded downloads. A tail of low-severity conversion/UB issues needs cleaning before they bite.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-107 | License, includes, platform headers | SDL/Win32/macOS/Linux conditional includes, ~50 project headers | OK; duplicate `player.h` (66,85) harmless |
| 108-161 | Globals, stats, `hud_game_scale`, hit tests | Player stats counters, palette/objective constants, clamped HUD scale | OK |
| 162-298 | Objective + palette geometry | Capture-bar/icon layout math, palette rect/cell mapping, selection border | OK; div-by-height at 214 guarded only by caller having a window (S8) |
| 299-312 | `format_comma` | Thousands separators | S10 (latent; callers non-negative) |
| 313-350 | `hud_init` | Allocates 11 microui contexts, enters server list | S11 |
| 351-446 | Accent colour, UI scale | RGB accent animation, platform+preference UI scale, `hud_ui_len` | OK; accent settings unclamped (S8) |
| 447-523 | microui text measure, IME focus | Bounded substring measure, textbox focus → soft-keyboard toggling | S11 (`hud_ime_update` NULL deref if init failed), S8 |
| 524-588 | `hud_change`, entrance motion | HUD switching, settings/macros commit-on-leave, paint motion | OK |
| 589-807 | In-game state, chat input helpers | Chat cursor/selection/wrap/offset-at-pixel, `hud_ingame_init` | S5 |
| 808-858 | Scoreboard helpers | Player table sort, solid-rect/outline drawing | F11 |
| 859-1099 | `hud_ingame_render3D` | Tool-switch overlay models, team/gun select models, objective icons | OK; aspect div at 864 (S8) |
| 1100-1304 | `hud_ingame_onscreencontrol` | Touch buttons (chat/score/team/tool/LMB/RMB/jump/crouch/cam) | OK; score toggle static state (S7) |
| 1305-1436 | Backdrops, `hud_common_render`, font helpers | Wallpaper/accent wash, update popup, shadow-aware text | OK |
| 1437-1600 | Health bar, ammo ring (start) | Smoothed health bar, segmented ammo crosshair ring | OK; frame-rate-independent smoothing done right |
| 1601-3200 | Ammo ring end, chat-message render, demo overlay, aim projection, custom crosshair, colour picker, join bar, TD intro/store overlays, start of `hud_ingame_render` (loading/debug/team-select) | Mention highlighting, HSV picker, smoke/TD store + intro pages, join progress | OK overall; mouse-reseed present at 2203/2705; see S4, F19 |
| 3201-3575 | Live team counts, scoreboard render, spectate label | TC/CTF live + scoreboard headers, sorted player rows, bodyview name | F3, F11, S3, S9 |
| 3576-3950 | Hover label, zoom/crosshair/item HUD, trainer/stats | ADS zoom texture, spread ring, held-item + counts, health/ammo text, player/technical stats | S2 (uninitialised texture ptrs), S10 |
| 3951-4450 | Stats tail, chat render, killfeed, objective bar, minimap | Chat lines/shadow, killfeed, capture progress, small+big minimap, hit label | S3, S6, S8 |
| 4451-4800 | Render tail (drag/FPS/touch plates), scroll, mouse location, mouse click (start) | Wheel tool/chat/scoreboard scroll, camera look, click dispatch | S4, S7 |
| 4801-5010 | `hud_ingame_mouseclick` (rest) | ADS toggle, block-line drag+packet, grenade throw packet, spectate cycling, store open | S7 |
| 5011-5074 | Autocomplete | Player/command completion scoring | F9 |
| 5075-5821 | `hud_ingame_keyboard` | All key handling: macros, chat editing, tools, team/weapon select packets, colour pick | F6, F7, F8 |
| 5822-6162 | `hud_ingame_touch` | Demo scrub bar, selection thirds, on-screen controls, joystick, palette, chat swipe | S7 |
| 6163-6178 | `hud_ingame` struct | Callback table | OK |
| 6179-6481 | Server-list request + news fetch/load | HTTP request lifecycle, news book base-URL discovery, picture downloads, tile parsing | F5, F12 |
| 6482-6506 | `hud_deinit` | Stops request, joins news thread, frees contexts/list/news | F13 |
| 6507-6594 | Aim-trainer request, `hud_serverlist_init` | Deferred aim-trainer start; server-list screen init/refresh | S1 (locking) |
| 6595-6771 | Sort comparators, ping update, pinned servers | qsort orders, async ping callback, `pinned_servers.txt` load/save/toggle | S1 |
| 6772-6858 | `server_c` | Join by address/room code/local .vxl, last-address persistence | OK; see Suggestions |
| 6859-7028 | UI images, sidebar | Icon lookup incl. news tiles, shared nav sidebar, updater button | OK |
| 7029-7516 | `hud_serverlist_render` | News strip, address box, server table, password/disconnect modals, list fetch parse, deferred join | F4, F12, S1 |
| 7517-7541 | Server-list touch + struct | Drag-scroll, callback table | OK |
| 7542-7891 | Tower Defense data layer | Map roster scan/sort, score book parse, coop poll, map-advance hook, init | F12 |
| 7892-8158 | TD render + join | Map list, coop panel, deferred embedded-server start + join | F2 |
| 8159-8559 | Settings helpers | Search match, commit/remesh logic, sliders/textboxes, category map, crosshair editor reset/random | S8 |
| 8560-8859 | Settings render/overlay/keyboard/touch + struct | Category list, two-pass subcategory rendering, crosshair preview | F17 |
| 8860-9188 | Skins menu | Category grid, deferred 3D previews with scissor clips, overlay pass | S8 (cell width div) |
| 9189-9413 | Controls state, demo list | Demo file list, delete/rename dialogs | F15 |
| 9414-9539 | Controls menu | Keybind list, reset, help popup, bind capture | F14 |
| 9540-9640 | Macros menu | Macro list add/edit/delete, bind capture | F1, F14 |
| 9641-9828 | Recording + replay menus | FPS/bitrate/hotkey, replay buffer/duration/hotkey | F1 |
| 9829-10080 | Singleplayer menu, hud structs, chatlog wrappers | Local server options/map search/start/join; callback tables | OK |

## Confirmed bugs

### [F1] Escape from Macros/Recording/Replay menus disconnects a live match — Severity: High; Category: UI state/input focus
- Location: 9554-9560, 9652-9658, 9740-9747 (cf. correct handling 8829-8835, 9150-9156, 9517-9521)
- Evidence: `if(key == WINDOW_KEY_ESCAPE && action == WINDOW_PRESS) { ... hud_change(&hud_serverlist); }` in `hud_macros_keyboard`, `hud_recording_keyboard`, `hud_replay_keyboard`; `hud_serverlist_init` (6536-6540) calls `network_disconnect()`.
- Why wrong: Settings/Skins/Controls check `show_exit` and return to `hud_ingame` with cursor recaptured; these three menus unconditionally go to the server list, whose init disconnects. The sidebar exposes Macros/Recording/Replay while connected (6955-6957), so the path is reachable mid-match via pause menu.
- Trigger: In a match, Esc → sidebar "Macros" (or Video Recording / Replay Settings) → Esc.
- In-game/runtime effect: Player is kicked out of the match to the server list instead of back into the game. Match progress/position lost.
- Suggested fix: Mirror `hud_settings_keyboard`: `if(show_exit){ hud_change(&hud_ingame); show_exit=0; window_mousemode(WINDOW_CURSOR_DISABLED); } else hud_change(&hud_serverlist);` — ideally one shared `hud_menu_escape()` used by every menu. (Singleplayer 9862-9865 is not part of this: it is only reachable offline, so Esc-to-serverlist/stop-server is its intended exit.)

### [F2] Tower Defense "Start" replays the previously picked map after re-selecting Termina Fields — Severity: Medium; Category: logic/stale state
- Location: 8090-8113
- Evidence: `static char td_picked_map[512];` … `if(td_selected > 0 && td_selected <= td_count) snprintf(td_picked_map, …);` … `if(td_picked_map[0]) td_map_path = td_picked_map;`
- Why wrong: The buffer is `static` and never cleared. Once any roster map has been picked, selecting index 0 ("Termina Fields", `td_selected==0`) leaves the old path in place, and it wins over the default-map fallback below.
- Trigger: TD menu → pick roster map A → Start (or just pick A, leave, return) → select "Termina Fields" → Start.
- In-game/runtime effect: Embedded server hosts map A while UI says Termina Fields is selected; best-wave/selection bookkeeping then disagrees with what is played.
- Suggested fix: Make it a plain local `char td_picked_map[512] = {0};` (the join is synchronous within the render pass; nothing needs it to persist), or clear it before the locked copy.

### [F3] Both TC score displays count only team-1 territories (both panels/boxes) — Severity: Medium; Category: logic/copy-paste
- Location: 3220-3226 (live count) and 3344-3350 (scoreboard); in each, the `i==0`/`i==1` loop body is identical
- Evidence: Both sites: `for(int k = 0; k < gamestate.gamemode.tc.territory_count; k++) if(gamestate.gamemode.tc.territory[k].team == TEAM_1) t++;` with no `i`-dependent team selection (contrast the CTF arm directly above, which does select on `i`).
- Why wrong: Team 1's box/header is correct by accident; team 2's should count `TEAM_2` but repeats `TEAM_1`, in both the live-count strip and the scoreboard.
- Trigger: Any Territory Control match (live count needs `show_live_player_count`; scoreboard always).
- In-game/runtime effect: Both team headers show team 1's territory count; players cannot read the actual TC score from the HUD.
- Suggested fix: Select the team by `i` at both sites; better, compute both counts once before either display.

### [F4] Failed server-list fetch retries immediately, forever, with no backoff — Severity: Medium; Category: ignored errors/hot loop
- Location: 7490-7502, 6215-6222
- Evidence: `case HTTP_STATUS_FAILED: hud_serverlist_request_stop(); hud_serverlist_request_start(); break;` — executed every render frame in which the request reports failure.
- Why wrong: If the endpoint is down/refusing/DNS-failing fast, each failure immediately spawns a new HTTP request. There is no delay, attempt cap, or user-visible error; the list just says "Fetching servers..." while hammering `services.buildandshoot.com` / `checkpoint.aos.coffee` at whatever rate failures return (frame rate if they fail fast).
- Trigger: Open server list with no network route that fails fast (e.g. connection refused, captive portal RST), or endpoint down.
- In-game/runtime effect: CPU/thread churn, battery drain on mobile, and abusive request rate against a community master server; can get the client IP rate-limited/banned, making the list permanently empty.
- Suggested fix: Record failure time + consecutive-failure count; restart only after `min(30, 1<<failures)` seconds; show "Fetch failed — retrying in Ns / Refresh" in place of "Fetching servers...".

### [F5] Remote news book triggers unbounded picture downloads and can redirect its own source — Severity: Medium; Category: untrusted input/resource exhaustion
- Location: 6311-6327 (source), 6333-6362 (pictures), 6387-6395 (fetch)
- Evidence: `hud_serverlist_news_base` accepts any `http://`/`https://` `source` from the book; `hud_serverlist_news_fetch_pictures` loops `for(k = 0; tiles && k < json_array_get_count(tiles); k++)` with no cap (display is capped at `SERVERLIST_NEWS_MAX` 7, downloads are not), writing each to `Banner/<image>`.
- Why wrong: (a) A book with 10,000 tiles = 10,000 sequential downloads every launch, filling disk with attacker-named files in `Banner/` (name check bars `/\:` but not overwriting `news.json` itself via `"image":"news.json"`; `.`/`..` alone only name directories and fail). (b) The self-referential `source` means one compromised/mirrored book permanently repoints future fetches (persisted in the local copy) to an arbitrary host, including LAN addresses — the client will happily GET `http://192.168.…/news.json` + pictures at startup.
- Trigger: Compromised or malicious news repo/book; or a user is given a crafted `Banner/news.json`.
- In-game/runtime effect: Startup network/disk abuse, news strip hijack that survives until the local file is manually deleted, internal-network request probing from the player's machine.
- Suggested fix: Cap picture downloads at `SERVERLIST_NEWS_MAX`; reject `news.json` (and `.`/`..`) as image names; only honour `source` if it is `https://` and (ideally) same-host as the built-in base, or drop self-redirection entirely; cap downloaded picture size in the httpclient options if supported.

### [F6] Macros fire while chat is open, colour picker is open, or exit menu is shown — Severity: Medium; Category: UI state/input focus
- Location: 5153-5171 (before chat handling at 5172+, before `show_exit`/`cp_open` guards)
- Evidence: `if(action == WINDOW_PRESS && internal > 0) { for macros… network_send_chat(CHAT_ALL, line); … return; }` — no `chat_input_mode == CHAT_NO_INPUT`, `!cp_open`, `!show_exit`, or `screen_current == SCREEN_NONE` check. Only TD intro/store (5077-5086), team-overlay and pie-menu keys pre-empt it; it also fires during demo playback and while the pie menu is open.
- Why wrong: Typing a message containing the macro key sends the macro to all-chat mid-sentence and swallows the keystroke; same while picking a colour or on team/weapon select.
- Trigger: Bind macro to e.g. `k`; open chat, type "ok" → macro fires on `k`, `k` never reaches the input.
- In-game/runtime effect: Accidental public chat spam, broken chat typing for common letters, macros firing from menus.
- Suggested fix: Gate on `chat_input_mode == CHAT_NO_INPUT && !cp_open && !show_exit && screen_current == SCREEN_NONE && !pie_menu_opened()`.

### [F7] Chat history recall destroys the in-progress draft and cycles empty slots — Severity: Low; Category: logic/UX
- Location: 5686-5724
- Evidence: `strncpy(chat[0][0], chat[2][++chat_history_pos], …)` — current input is overwritten without being saved anywhere; history slots beyond what was sent are empty strings, yet `chat_history_pos < 127` allows walking into them.
- Why wrong: Pressing Up once too many (or Down past the newest) replaces the draft with `""`; there is no way back. Standard shells stash the draft at position 0.
- Trigger: Type a long message, press Up, Up, … past oldest entry.
- In-game/runtime effect: Lost chat draft; confusing empty input.
- Suggested fix: On first Up from pos 0, save draft into a static buffer; Down to pos 0 restores it; stop Up at the first empty history slot.

### [F8] Clipboard paste truncated at `room` can split a UTF-8 sequence — Severity: Low; Category: edge case/encoding
- Location: 5633-5655
- Evidence: `if(paste_len > room) paste_len = room;` then byte-copy; `\r`→`\n` conversion stores `\n` in `chat[0][0]` despite the file's own invariant (601-603: "newlines never get stored").
- Why wrong: Truncation at `room` can cut a multi-byte character in half, leaving invalid UTF-8 that cursor movement (continuation-byte skipping) and font rendering then mishandle. (The stored `\n` is not itself the bug: `chat_wrap` hard-breaks on it at 691 and send flattens it at 5786-5787, despite the stale 601-603 comment.)
- Trigger: Paste long non-ASCII text into a nearly-full chat input so `room` lands mid-sequence.
- In-game/runtime effect: Garbled final character, possible cursor landing inside a sequence.
- Suggested fix: Back `paste_len` off to a UTF-8 boundary.

### [F9] Autocomplete: signed-char `tolower` UB and shorter candidate replaces longer typed word — Severity: Low; Category: UB/logic
- Location: 5057-5072
- Evidence: `tolower(candidates[k].str[i]) == tolower(s[i])` with plain `char` (negative for UTF-8 bytes ≥0x80 → UB); loop bound `i < strlen(candidates[k].str) && i < strlen(s)` means a candidate that is a strict prefix of the typed word scores full acceptance and is returned, and 5180-5185 then overwrites the typed word with the shorter candidate.
- Trigger: Player name / typed text with non-ASCII; type "DeuceX" with player "Deuce" present, press Tab → becomes "Deuce".
- In-game/runtime effect: Technically UB (in practice glibc table lookup with negative index), and Tab sometimes deletes characters instead of completing.
- Suggested fix: Cast to `unsigned char`; require `strlen(candidate) >= strlen(s)` (or score 0 when candidate shorter than input unless exact).

### [F11] Scoreboard sort comparator subtracts unsigned scores — Severity: Low; Category: UB-adjacent/logic
- Location: 808-817
- Evidence: `return bb->score - aa->score;` with `unsigned int score` — result converted to `int`; differences > `INT_MAX` wrap and invert order, violating qsort's strict-weak-ordering contract.
- Trigger: Score values differing by >2.1B (corrupt/hostile server state; scores are server-fed).
- In-game/runtime effect: Wrong scoreboard order; qsort behaviour formally undefined with an inconsistent comparator.
- Suggested fix: Relational compare like the server-list sorts at 6613-6618 already do.

### [F12] Unchecked double→int conversions from JSON (news tiles, coop games) — Severity: Low; Category: untrusted input/UB
- Location: 6444-6447 + 7081 (`tile_h * current->tile_size` → layout int), 7811 (`int entries = json_array_get_count(games)` truncates `size_t`), 7823 (`(int)json_object_get_number(g, "players")`)
- Evidence: `current->tile_size = json_object_get_number(s, "tilesize"); if(current->tile_size <= 0.0F) current->tile_size = 2.0F;` — NaN passes the `<=0` test; `current->color = json_object_get_number(s, "color");` — NaN/1e30 → int is UB. Note the server-list counts right above (6233-6240) were explicitly hardened against exactly this; these paths were missed.
- Trigger: Crafted `Banner/news.json` (which F5 shows is remotely fetched) with `"tilesize":1e999`/`"color":1e999`, or a coop endpoint returning huge `players`.
- In-game/runtime effect: UB conversion — in practice `INT_MIN` layout widths/colours, broken strip layout, possible microui assert/crash depending on build.
- Suggested fix: Reuse a clamp helper (`isfinite` + range) for `tile_size` (e.g. 0.25-8), `color` (0-0xFFFFFF), coop `players`; clamp `entries` like 7430 does.

### [F14] Keybind capture binds releases, Escape, and "no key" — Severity: Low; Category: input logic
- Location: 9510-9522 (controls), 9561-9568 (macros), 9659-9666/9748-9755 (recording/replay)
- Evidence: `hud_controls_keyboard`: `if(hud_controls_edit){ hud_controls_edit->def = internal; … }` with no `action == WINDOW_PRESS` check and no `internal > 0` check; the Escape-to-game handler below then also runs on the same event. Macros/recording/replay check PRESS and Escape cancels there (9554-9559, 9652-9656, 9741-9745), but all four accept `internal == 0` (an unmapped key press) as a binding.
- Trigger: In Controls, click a binding, press Esc intending to cancel → Esc becomes the binding (and the pause-menu handler below also runs); or a release event arriving first binds whatever `internal` carries; in any of the four, pressing an unmapped key binds 0.
- In-game/runtime effect: Broken/unbindable-feeling controls, bindings silently set to 0 (dead key) and persisted via `config_save()`.
- Suggested fix: Only capture on `WINDOW_PRESS && internal > 0`; treat Escape as cancel in Controls too, as the other three already do.

### [F15] Demo rename silently overwrites an existing demo; `.DEMO` gets a second extension — Severity: Low; Category: data loss/edge case
- Location: 9351-9394
- Evidence: `rename(demo_files[demo_rename_index], new_path)` with no existence check (POSIX rename replaces); extension test `strcmp(ext, ".demo") != 0` is case-sensitive.
- Trigger: Rename `a.demo` to the name of existing `b.demo`; rename `x.DEMO` (kept name) → `x.DEMO.demo`.
- In-game/runtime effect: Irrecoverable loss of the overwritten demo recording.
- Suggested fix: Refuse if `file_exists(new_path)` (and it's not the same file); case-insensitive extension compare.

### [F17] 32nd settings subcategory is recorded as "seen" then dropped — Severity: Low; Category: off-by-one
- Location: 8733-8737
- Evidence: `strncpy(seen_subcats[num_seen], …); num_seen++; if(num_seen >= 32) break;` — the break happens *before* the treenode for that subcategory is rendered, and exits the whole pass.
- Trigger: A category with ≥32 distinct subcategories.
- In-game/runtime effect: The 32nd (and any later) subcategory's settings are unreachable in the UI (still findable via search).
- Suggested fix: Check capacity before recording; if full, render without recording (or size the array from the settings list).

### [F18] Recording/replay sliders write the config file on every drag frame — Severity: Low; Category: jank/ignored cost
- Location: 9697-9702 (bitrate), 9795-9801 (replay duration)
- Evidence: `int_slider(...); if(value != old) { ...; config_save(); }` inside the render pass — a drag changes the value most frames, so `config_save()` (a file write) runs per frame for the whole drag. Contrast settings, which commit on leave/release (524-549).
- Why wrong: Per-frame file I/O on the render thread during a routine slider drag; on slow/mobile storage this hitches the menu and wears flash for intermediate values nobody chose.
- Trigger: Drag the bitrate or replay-duration slider.
- In-game/runtime effect: Menu stutter while dragging; dozens of redundant config writes.
- Suggested fix: Save on release/leave (like `hud_settings_commit`), or debounce to ~0.5 s after the last change.

### [F19] TD page/store text silently drops the tail of any word over ~159 chars — Severity: Low; Category: logic/truncation
- Location: 2452-2483 (`td_page_line`)
- Evidence: Words are copied with `snprintf(line, sizeof(line) /*160*/, "%.*s", word_len, ...)` and then `i = word` advances past the whole word; the `join[192]` measure copy truncates the same way, so an over-long word is neither wrapped nor continued — its remainder vanishes.
- Why wrong: Intro/store text comes from the pak/server; a long URL/token/compound word renders truncated with no indication, and the wrap measurement is done on the truncated string.
- Trigger: TD intro card or store description containing a >159-char unbroken word (or a line+word over 191 chars).
- In-game/runtime effect: Missing text on the TD page/store card; cosmetic only.
- Suggested fix: Split words longer than the line buffer across rows (advance `i` by what was actually emitted), or size the buffers to the longest source line.

## Suspected issues / needs runtime test

### [S1] Server-list state mutated without `serverlist_lock` in init/refresh vs async ping callback — Severity: Medium (suspected); Category: race
- Location: 6546-6550, 6592 (`pinned_load`), 7214-7324 (lock held across full render incl. `pinned_toggle` file I/O at 7290); callback 6680-6709.
- Evidence: `hud_serverlist_pingupdate` reallocs/qsorts under the lock, implying it runs on a ping thread; `hud_serverlist_init` zeroes `server_count`, clears selection, restarts the request and reloads pins with no lock. Render holds the lock across all row drawing and a file write.
- Why suspected: `ping_stop()` (ping.c:314-318) only clears the ping queue — no join is visible — so a callback may already be executing during init; whether `channel_clear` waits for in-flight work was not verified. The render-long lock hold is separately a stall risk.
- How to test: TSan build; spam Refresh / enter-leave server list while pings are outstanding; check `ping_stop` for join vs flag.

### [S2] Uninitialised texture pointers if `weapon` is out of range — Severity: Medium (suspected); Category: uninitialised
- Location: 3603-3614 (`struct texture* zoom; switch(weapon){case 0/1/2…} … zoom->width`), 3738-3750 (`item_mini` likewise). Contrast render3D 916-921 which has a `default:`.
- Evidence: No default arm; dereference follows unconditionally in the zoom path.
- Why suspected: `network.c:1185` clamps received weapon `>=3` to rifle, so reaching this needs another writer (demo playback, aim trainer, local state corruption) — not confirmed reachable.
- How to test: Force `players[local].weapon = 7` in a debugger/test harness, hold RMB; ASan/MSan or valgrind.

### [S3] Territory/team values from gamestate used as model team index with only an upper clamp — Severity: Low (suspected); Category: untrusted input
- Location: 1049 (`min(territory[k].team, 2)` cast to `unsigned char` — a negative team becomes 255), 3222/3346/4208/4370 loops trust `territory_count`.
- Evidence: `network.c:498` appears to bound territory count on parse; team byte validation not verified in this audit's cross-check.
- How to test: Mock/hostile server sending TC state with team=200/-1, count at max; watch `kv6_render` team indexing under ASan.

### [S4] Camera snap after closing chat / menus that free the cursor — Severity: Low (suspected); Category: feel/input
- Location: mouse-location handler ~4693 (`mouse_seed_pending` reseed exists; set at 784/805/2203/2705 for init/colour-picker/store) but chat close path 5783-5801 and `show_exit` toggle 5584-5597 do not set it.
- Evidence: While chat is open the cursor moves freely; on close, the next motion delta is computed from the pre-chat position unless the window layer warps/reseeds on cursor-disable.
- How to test: Open chat, move mouse to a corner, Enter, move mouse slightly — observe view jump. Repeat for Esc menu. (Platform-dependent: SDL relative mode may mask it.)

### [S5] Chat wrap truncates beyond 3 rows and is O(n²) in font measuring — Severity: Low (suspected); Category: logic/performance
- Location: 678-722 (`chat_wrap`), 738-782 (`chat_input_offset_at`), called from render + keyboard + mouse paths.
- Evidence: `chat_wrap` stops at `max_rows=3`; text beyond is simply not represented, while cursor can sit in the unrendered tail (`chat_cursor_to_rowcol` fallback 733). Inner loop re-measures the growing prefix with `font_length` per character; offset-at repeats per byte. Buffer is only 256 bytes so cost is bounded (~65k char-measures worst case per call, several calls/frame while typing).
- How to test: Narrow window + max HUD scale + 255-char message: check tail visibility/cursor; profile frame time while chat open on low-end device.

### [S6] `chat_messages` can go negative / killfeed indexing relies on the 127 clamp — Severity: Low (suspected); Category: edge case
- Location: 3986 (`chat_messages = min(127, floor((height - 100*hs) / (16*hs + chat_spacing*hs)))`), 4098 (`chat_timer[1][k+1]`).
- Evidence: `chat[3][128][256]`/`chat_timer[3][128]` (common.h:169-171) make `k+1 ≤ 127` safe *iff* `chat_messages ≤127`, which holds; but a short window makes the floor negative → negative `chat_messages`, and `127 - chat_messages` scroll math (6127) then exceeds the real history. Negative `chat_spacing` near -16 makes the denominator ~0 (config import at config.c:605 is unclamped `atoi`). Also `chat_messages` is only recomputed inside the `chat_shadow != 0` branch (3967-3990): with shadow off it stays at its closed-chat value (12, or initial 16), so open-chat history/scroll limits use a stale row count.
- How to test: Resize to minimum height, set chat spacing extremes in config, open chat and scroll.

### [S7] Touch/mouse state can stick: joystick keys, drag, grenade fuse — Severity: Low (suspected); Category: stuck state machine
- Location: 6070-6108 (joystick clears keys only on `TOUCH_UP` inside the stick radius test), 4829-4869 (block drag), 4922-4963 (grenade release uses `lmb_start` from whenever), 5921 (`overlay_down_finger` static pointer identity).
- Evidence: The joystick branch keys off the finger's *start* position (6070-6072), so lifting outside the radius still clears; only a touch-cancel/interrupted gesture that never delivers `TOUCH_UP` to this handler may skip the clear branch; grenade release after tool-switch/chat uses a stale `lmb_start` → instant 0-fuse throw; finger-pointer reuse can alias `overlay_down_finger` across gestures.
- How to test: On device: drag stick then slide off-screen/system gesture; hold LMB on gun, switch to grenade, release; rapid multi-touch on team select.

### [S8] Zero/tiny window and out-of-range settings produce div-by-zero / UB conversions in layout math — Severity: Low (suspected); Category: edge case
- Location: 214 (`/ window_height`), 864 (aspect), 8982-8987 (`cols = panel_w / cell_w`, `cell_w` can be 0 if scale product <0.5), accent settings used unclamped (361-363, `mu_accent_color` alpha), 8464 float clamp if `float_min > float_max`.
- Evidence: HUD/UI scales are clamped (155-160, 425-430) but raw window dimensions and accent RGB settings are not; integer division by `cell_w==0` would crash the skins menu.
- How to test: Minimise/zero-size window (or 1×1), extreme `ui_accent_*`/`chat_shadow` in config, open Skins at minimum scale.

### [S9] Bodyview player index used unchecked in render — Severity: Medium (suspected); Category: OOB index
- Location: 3516-3517, 3527, 3532, 3600+ (`players[local_id]`, `players[cameracontroller_bodyview_player]`) — entry guard at 2973-2974 checks only `local_player_id`.
- Evidence: `local_id` is `cameracontroller_bodyview_player` whenever not FPS; that global is initialised/reset to 0 and cycled modulo `PLAYERS_MAX` in cameracontroller.c, but is also assigned from `killer_id` (cameracontroller.c:145) whose validation was not verified.
- Why suspected: Safe on all paths traced in hud.c; reachable only if an upstream writer stores an out-of-range id.
- How to test: Audit `killer_id` provenance (death packet parse); force bodyview id out of range in a harness under ASan.

### [S10] `format_comma` misplaces separators for small negatives (latent) — Severity: Low (suspected); Category: logic
- Location: 299-311. Separator logic keys off total string length including `-`: `-123` → `-,123`; `-123456` → `-,123,456`.
- Why suspected: Every current caller passes a non-negative stat (3892-3944: blocks/kills/headshots/deaths/distance/jumps/particles/vertices/voxels), so no in-game trigger was found; it bites only if a future/negative stat is routed through it.
- How to test: Unit-call with -123; grep callers before adding a signed stat. Fix: format magnitude separately, prepend `-` (careful `INT_MIN`).

### [S11] HUD context lifecycle: failed `hud_init` leaves `hud_active == NULL`; double-`hud_deinit` would double-free — Severity: Low (suspected); Category: memory/lifecycle
- Location: 313-349, 511-522, 6482-6505.
- Evidence: `hud_deinit` frees all `hud_*.ctx` and `request_version` without NULLing them (serverlist pointer *is* nulled, 6492-6493), so a second call would double-free; `hud_init` on allocation failure frees/NULLs ctxs and returns without `hud_change`, leaving global `hud_active` NULL, and `hud_ime_update` dereferences `hud_active->ctx` unguarded (513). Re-calling `hud_init` would also leak the previous contexts.
- Why suspected: Current callers call each exactly once (`hud_init` main.c:1979, `hud_deinit` main.c:2347, `hud_ime_update` main.c:1824); only the OOM-at-startup path (main continuing after failed init) is plausibly reachable, and main's handling of that was not verified.
- How to test: Force malloc failure in `hud_init` under ASan and run a frame; check main.c around 1979 for a failure check.
- Suggested fix: NULL every freed pointer in `hud_deinit`; guard `if(!hud_active || !hud_active->ctx)` in `hud_ime_update`.

## Gameplay / physics / feel risks
- F1 (disconnect on Esc) and F6 (macros eating chat keystrokes) are the two that will actually ruin matches; both are input-routing, not physics.
- F3 misreports TC score; F2 makes TD start the wrong map while claiming otherwise.
- S4/S7 cover camera-snap and stuck-input feel risks; grenade fuse timing (4922-4955) is wall-clock based and correct in the normal press→release path, including the RPG negative-fuse encoding — only the stale-`lmb_start` edge is suspect.
- Health-bar smoothing (1475-1497) and ammo-ring reload fill (1551-1561) are explicitly frame-rate independent — good. Tool overlay/objective icon spin uses absolute `window_time()`, so no dt accumulation drift.
- Block-line drag (4829-4855) predicts block cost locally and checks range/overlap before sending; edit-mode bypass is consistent between start/release. No tunneling/collision code lives in this file.

## Suggestions (not bugs)
1. **Shared menu-Escape helper** (fixes F1 class permanently): one function deciding ingame-vs-serverlist; benefit: every future menu inherits correct behaviour; effort: trivial.
2. **Server-list fetch backoff + visible error state** (F4): also stop writing `serverlist_debug.txt` (7420-7426) on every alternate-source fetch in release builds — it is a surprise file write of remote content in the game folder.
3. **News-strip hardening** (F5/F12): cap downloads, pin source host, clamp tile fields; consider verifying picture magic bytes before `lodepng_decode32` (6460) — decode failure is handled, but a huge-dimension PNG is only bounded by `INT_MAX` checks after decode allocates.
4. **Relational comparators everywhere** (F11): grep for `return .* - .*;` in comparators (autocomplete 5019 is bounded but same pattern).
5. **Chat input**: stash draft (F7), UTF-8-safe paste (F8), and measure wrap incrementally (S5) — or cap input length to what 3 rows can show at current scale.
6. **`server_c` input hygiene**: it trusts `address` non-NULL and treats any existing file path as a map (6782) — typing a path in the address box loads it; that is a feature for local maps, but consider requiring `.vxl` suffix so a stray filename (e.g. `config.ini`) isn't fed to `map_vxl_load`.
7. **Deduplicate the four keybind-capture handlers** (F14) and the two TC panel renderers (F3) — both bugs came from copy-paste divergence.
8. **Perf**: server-list render holds `serverlist_lock` across drawing + file I/O (S1); snapshot rows under lock, draw unlocked. `hud_accent_red/green/blue` each recompute three cosines per call and are called per-row/per-setting — cache per frame.

## Cross-file checks
- `network.c:1575-1584, 480 (network.h)` — `PacketProgressBar` length-checked; `tent`/`team_capturing` copied unvalidated, but hud.c's `tent < territory_count` guard (4107) plus switch defaults make the observed uses safe for unsigned tent values.
- `network.c:498` — TC territory count bounded against the packet array on parse; hud.c loops over `territory_count` (1042, 3222, 3346, 4208, 4370) rely on this.
- `player.h:33-34`, `player.c:277`, `network.c:564,578` — `PLAYERS_MAX = PLAYER_ID_SERVER+1`, `local_player_id` is `unsigned char`; the many unchecked `players[local_player_id]` uses (168 sites) stay in-bounds for any byte value, and `< 0` checks on it are dead but harmless.
- `cameracontroller.c:37,129,145,765-891` — `cameracontroller_bodyview_player` maintained modulo `PLAYERS_MAX` / reset to 0; hud.c's spectate-label indexing (3527, 3532) is safe unless `killer_id` (145) is unvalidated upstream.
- `common.h:169-171`, `main.c:224-319` — `chat[3][128][256]`, `chat_timer[3][128]`; validates S6 bounds reasoning.
- `config.h:42` — `last_address[128]` matches `serverlist_input[128]` memcpy (6579); `config.c:1125` string setting `max = sizeof-1` matches `hud_textbox(..., a->max+1)` (8438). Only one `numeric_input` setting exists (`config.c:1511`), so the 8-slot textbox cache (8349-8361) cannot overflow today.
- `network.c:1185`, `network.h:310` — received weapon clamped to rifle if ≥3; basis for S2 being suspected, not confirmed.
- `main.c:1824,1979,2347` — `hud_ime_update`/`hud_init`/`hud_deinit` each have a single call site; hence S11 is suspected, not confirmed.
- `parson.c:1413,1499,1529,1545` — JSON accessors exist with NULL/index guards in places; hud.c's parse-then-check order (6422-6426, 7427-7430, 7809-7811) was therefore not counted as a confirmed crash.
- `hud.h:64` — `struct serverlist_entry.identifier` is `char[32]`, matching `pinned_identifiers[128][32]`; long identifiers cannot exist, so pin truncation is not a bug (the 64-byte `serverlist_selected` is merely oversized).
- `file.c:191-197` — `file_load_sized` allocates `size + 1`, consistent with NUL termination for `strchr`/`json_parse_string` on its output (6724, 7771, 6315); the terminating store itself was below the verified snippet, so this remains noted rather than fully proven.

## Coverage statement
- Read: lines 1-10080 in full (seven sequential chunks: 1-1600, 1601-3200, 3201-4800, 4801-6400, 6401-8000, 8001-9600, 9601-10080), plus one batched cross-file grep pass listed above.
- Not verified: behaviour inside called functions (`ping_stop` threading, `file_load_sized` termination, `mu_slider` clamping, `kv6_render` team bounds, window-layer cursor warp on mode switch); platform-specific paths (iOS/Android touch, SDL vs GLFW key repeat, Win32/macOS exe-dir) were read but not executed; no runtime/device testing was performed, so S1-S8 remain suspected until exercised.
- Line numbers are from the numbered dump of the file as audited; the 1601-3200 block row is intentionally coarse (several overlay/render sub-blocks) while still tiling coverage with no gaps.

## Verification pass 1
- Source lines re-read: 10080; findings checked: 25 (17 confirmed F1-F17, 8 suspected S1-S8); corrections: 13 — coverage table made contiguous 1..10080 with corrected block names/IDs (incl. removing nonexistent F18 refs); F1 singleplayer claim dropped; F3 expanded to both TC displays/both panels with correct evidence; F4 retry-rate claim softened to failure-rate; F5 `..` claim removed; F6 widened to demo/pie-menu; F8 narrowed to UTF-8 split (stored newline is handled by wrap/send); F14 Escape handling corrected (only Controls binds Esc; all four accept internal==0); S1 updated with ping_stop queue-clear-only evidence; S6 stale `chat_messages` when chat_shadow==0 added; S7 joystick lift-outside claim removed (start-position keyed); header verdict/counts updated; cross-file identifier/file_load_sized notes corrected.
- False positives removed/downgraded: F16 removed (false positive — `identifier` is `char[32]` at hud.h:64, so pin storage fits); F10 downgraded to S10 (all callers non-negative); F13 downgraded to S11 (single call sites main.c:1979/2347; only OOM path plausibly reachable).
- Missed findings added: F18 (config_save per slider-drag frame, recording/replay), F19 (td_page_line drops tail of >159-char words), S9 (unchecked bodyview index in render).
- Coverage fixes: single-line gaps at 161/298/312/350/446/523/588/807/1099/1304/1436 closed; 1601-3200, 3201-3575, 3576-3950, 3951-4450, 4451-4800 block names corrected; finding IDs per row corrected (F6, F17, S5/S6 placement, F16/F18 refs removed).
- Remaining unverified: `file_load_sized` terminating store (allocation is size+1); `channel_clear` in-flight semantics for S1; `killer_id` validation for S9; main.c handling of failed `hud_init` for S11; chat_add history-slot fill (main.c:244) for F7's empty-slot half; platform touch-cancel delivery for S7; no runtime/device testing.
