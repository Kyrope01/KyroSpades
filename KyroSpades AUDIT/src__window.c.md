# Audit: src/window.c
- Lines/bytes: 1799 lines, 67186 bytes. Role: platform window/input layer with two mutually exclusive backends (GLFW desktop, SDL desktop/mobile/touch) behind one API: window/GL-context creation, fullscreen/vsync apply, keyboard/mouse/gamepad/touch dispatch, clipboard, key names, Android JNI helpers, URL opening, CPU count. Overall risk verdict: **Medium** — generally defensive, heavily commented code (HiDPI scaling, Wayland fullscreen, iOS FBO capture are carefully handled), but one stack buffer overflow reachable via user keybind config (F1), plus several confirmed input-state latching/jank bugs (gamepad, touch, relative mouse) that can stick movement/buttons or snap the camera. No network/untrusted-packet parsing here; main untrusted inputs are config file values, keybinds, clipboard/URL strings, and OS event streams.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-45 | License, includes, globals | `window_gl_default_framebuffer`, mouse scale, backend headers | OK |
| 46-80 | `window_shift/alt/super_down` | Modifier polling, GLFW/SDL branches, null-guarded | OK |
| 81-103 | Externs, platform includes | `hud_ingame_mouseclick`, camera externs, Win/Linux/Apple/Haiku headers | OK |
| 104-152 | `window_internal_keyname` | Static labels for non-printable internal keys | OK |
| 153-195 | Pending-apply state, windowed size | `window_note_windowed_resize`, `window_windowed_size/set` | OK, see S1 |
| 196-245 | GLFW: joystick cb, no-op text/mouseloc, mouse cbs | Button mapping, scaled cursor pos, scroll | F2, F18, S5 |
| 246-321 | GLFW: Wayland detect, error, reshape, focus | Error downgrading, mouse-scale from fb/window ratio, refocus recapture | F7, S10 |
| 323-412 | GLFW: `window_impl_textinput`, `window_impl_keys` | UTF-8 encode, `/`-alias binding, dedup dispatch to `keys()`/`input_keyboard` | F15, S2, S4, S11 |
| 414-511 | GLFW: keyname/time/clipboard/cursor/mode/loc/title | Win32 + GLFW key names, hand cursor, cursor mode | F1, F10, F11, S7 |
| 513-649 | GLFW `window_init` | Hints, context fallback ladder, centering, callbacks, raw mouse | F12, F17, S5, S8 |
| 651-758 | GLFW `window_fromsettings`/`window_apply` | Vsync, fullscreen enter/leave, framebuffer resync | S1 |
| 760-846 | GLFW deinit, gamepad translate, present/poll/update/closed | D-pad/buttons, stick movement keys, right-stick mouse | F2, F3, F4 |
| 847-888 | SDL textinput, fromsettings, Android status bar JNI | Start/stop text input, pending state | F13 |
| 890-953 | `window_share_file`, `window_install_apk` | Android JNI share/installer handoff, stat check | F13 |
| 955-1017 | SDL `window_apply`, `window_keyname` | Fullscreen-desktop toggle, SDL key names + fallback | F1 |
| 1019-1087 | SDL time/clipboard/keydown/cursor/mode/mouseloc/swapping | Perf-counter clock, clipboard cache, touch mouse loc | F5, F10, F11, S7, S12 |
| 1089-1125 | SDL fingers array, `window_dispatch_key`, GL context global | Dedup key dispatch | S2, S4, S11 |
| 1127-1312 | SDL `window_init` | Hints, GL attrs, context retry ladder, drawable/FBO capture | F12, S8 |
| 1314-1374 | `window_aim_zone`, SDL `window_deinit` | Touch aim exclusions (buttons/joystick/minimap/palette) | S3 |
| 1376-1416 | SDL quit flag, `window_present` | Swap, iOS FBO recapture, drawable-drift reshape | F16 |
| 1418-1510 | SDL `window_poll`: key/mouse/window/wheel/motion | Event pump, relative-motion accumulator | F6, F7, S4, S6, S10 |
| 1511-1616 | SDL finger down/up | 8-slot tracking, aim fingers, tap/long-press synthesis | F8, F9, S14* |
| 1617-1700 | SDL finger motion, long-press scan | Touch camera look, menu drag/scroll, 0.35s long-press | F9, S3, S9 |
| 1702-1723 | SDL update/closed/title, `#endif` | Present+poll, quit flag | F16 |
| 1725-1773 | `window_url_is_safe`, `window_open_url` | Scheme/character whitelist, ShellExecute/`open`/`xdg-open`/SDL_OpenURL | OK, S13 |
| 1775-1799 | `window_cpucores` | Per-OS core count | F14 |

*S14 folded into S10/Suggestions numbering below is S1-S13; touch-coordinate clamping is in Suggestions.

## Confirmed bugs

### [F1] Stack buffer overflow in `window_keyname` fallback — Severity: High; Category: memory/stack overflow; Location: 447-452 (GLFW), 1009-1014 (SDL)
Evidence: `int results[8]; int count = config_key_translate(keycode, 0, results); for(int i = 0; i < count; i++)`. Cross-check config.c:847-864: `config_key_translate` writes `results[count++]` for **every** matching registration with no capacity parameter or cap.
Why wrong: >8 registrations bound to one keycode overflow the 8-int stack array before the loop even runs. Trigger: user config binds 9+ actions to the same key that the backend cannot name (so the fallback is reached — e.g. an unnamed/function key on SDL returning "Unknown Key", or a non-printable on GLFW/Wayland before keymap), then opens the controls/settings screen that calls `window_keyname`. Aliases registered in code count toward the 8. Effect: stack corruption/crash, potentially exploitable via a shared/downloaded config. Fix: query count first (`config_key_translate(keycode,0,NULL)`), cap at 8 by adding a capacity parameter to `config_key_translate`, or heap/VLA-size from the count; best is a `max_results` parameter used by all callers.

### [F2] Connected gamepad disables the real mouse; cursor teleports to (0,0) — Severity: Medium; Category: input/gameplay; Location: 239-242, 801-828
Evidence: `if(!joystick_available) mouse(hud_window, x*scale, y*scale);` and per-poll `mouse(hud_window, joystick_mouse[0], joystick_mouse[1]);` with `joystick_mouse` initialised `{0,0}` and never synced to the real cursor.
Why wrong: mere presence of a joystick (even non-gamepad, since the gate is `joystick_available`, not `glfwJoystickIsGamepad`) suppresses all real mouse motion, while `window_poll` unconditionally reports the stick-mouse position starting at the top-left corner. Trigger: plug in any joystick, use mouse in menus/aim. Effect: mouse look/UI hover dead or fighting to corner; clicks still work at wrong position. Fix: only suppress/report when the right stick is outside deadzone (or a gamepad-mode flag set by actual gamepad input, cleared by real mouse motion), and initialise/sync `joystick_mouse` from `window_mouseloc` on first use.

### [F3] Right-stick look is frame-rate dependent, no deadzone — Severity: Medium; Category: gameplay/feel; Location: 826-828
Evidence: `joystick_mouse[0] += axes[RIGHT_X] * 15.0F;` once per `window_poll`, no dt, no deadzone (contrast left stick's 0.25 threshold at 821-824).
Why wrong: turn speed scales with poll rate (2.4x faster at 144Hz than 60Hz); stick drift/noise below any reasonable threshold continuously moves the cursor/camera; accumulation is unbounded. Trigger: any gamepad use, worse with worn sticks or uncapped FPS. Effect: inconsistent aim feel, slow camera drift. Fix: scale by frame dt (pass in or use `window_time` delta), apply radial deadzone ~0.15 with rescaling, clamp accumulated position to window bounds.

### [F4] Gamepad disconnect latches movement/buttons; second pad ignored — Severity: Medium; Category: stuck state; Location: 204-215, 801-834
Evidence: disconnect only does `joystick_available = false;` — `window_pressed_keys[UP/DOWN/LEFT/RIGHT]`, translated key/button states (SPACE/SPRINT/CROUCH/LMB/RMB via `keys()`/`mouse_click`), and `joystick_state` are never released/reset. A second `GLFW_CONNECTED` overwrites `joystick_id`; if the active pad then disconnects, the still-connected first pad is never re-selected.
Trigger: hold stick/button, unplug pad (or battery dies). Effect: player keeps running/jumping/firing until the corresponding keyboard/mouse input happens to overwrite it. Fix: on disconnect of the active pad, synthesize releases for all translated keys/buttons, clear the four movement entries, zero `joystick_state`; track/re-scan remaining joysticks (`glfwJoystickPresent`) for a replacement.

### [F5] SDL `window_mouseloc` returns stale touch position, unscaled on HiDPI — Severity: Medium; Category: input/UI; Location: 1066-1083, 1492-1507
Evidence: `mx,my` set only by `window_setmouseloc` (touch paths) and never cleared or updated by real `SDL_MOUSEMOTION`; the `mx<0&&my<0` fallback returns `SDL_GetMouseState` **unscaled**, while motion events multiply by `mouse_scale_x/y` (1506) and GLFW `window_mouseloc` scales (494-496).
Trigger: touch a menu once, then use a real mouse/trackpad (Android tablet, iPad, SDL desktop with touchscreen); or query location on a HighDPI drawable. Effect: callers (hud.c:2351, main.c:2297/2303) hit-test/draw at the old touch point or at half coordinates. Fix: update `mx,my` in the motion handler (scaled), or clear them on non-touch motion; scale the `SDL_GetMouseState` branch.

### [F6] SDL relative-motion accumulator never reset — camera snap — Severity: Medium; Category: gameplay/feel; Location: 1494-1507
Evidence: `static double x, y; x += xrel*scale; mouse(hud_window, x, y);` — accumulator lives forever, in a different coordinate space from the absolute positions sent to the same `mouse()` when relative mode is off (1506) or from touch (1557).
Trigger: play (accumulator grows to large values), open menu/chat (absolute mouse), re-enter game and move mouse slightly. Effect: first relative event reports the old accumulated position, so any delta-from-last-position logic in `mouse()` sees a huge jump — view snaps/spins. Also grows without bound over a session. Fix: reset accumulator on relative-mode transitions (in `window_mousemode`) and seed from last absolute position; or send deltas through a dedicated path.

### [F7] Zero/negative reshape and mouse-scale on minimize — Severity: Medium; Category: edge case/state corruption; Location: 283-293 (GLFW), 1461-1480 (SDL)
Evidence: GLFW framebuffer callback computes `mouse_scale_x = width/win_w` and calls `reshape(hud_window,width,height)` with no `>0` guard (GLFW reports 0x0 framebuffer on minimize); SDL resize falls back to event data and calls `reshape` unguarded. Cross-check main.c:1989-1993: `reshape` stores width/height straight into `settings.window_width/height` and `glViewport`.
Trigger: minimize/restore, or a 0-size configure. Effect: settings size 0 (persisted/reused by aim-zone fractions, palette/minimap rects, divisions by height), mouse scale 0 so all clicks map to origin until a later resize fixes it; `font_reset` at 0 size. Fix: ignore non-positive sizes in both callbacks (keep last good size/scale), and guard in `reshape` itself.

### [F8] Untracked/duplicate fingers can release another finger's widget; slot confusion — Severity: Medium; Category: touch state; Location: 1511-1530, 1561-1614, 1617-1684
Evidence: FINGERDOWN allocates a slot without checking the `fingerId` isn't already tracked (duplicate ID = two slots, UP frees only first match); FINGERUP with no matching slot (`f==NULL`, e.g. 9th finger beyond the 8 slots) still falls into the menu branch where `holding_widget` sends `WINDOW_MOUSE_LMB, WINDOW_RELEASE` (1605-1610); FINGERMOTION with `f==NULL` still moves the menu mouse (1672-1676).
Trigger: >8 simultaneous touches, or OS re-issuing an ID. Effect: a stray finger lifts a slider/button another finger is dragging; leaked slot permanently reduces touch capacity. Fix: ignore UP/MOTION entirely when `f==NULL` in menu paths; on DOWN, reuse/replace an existing slot with the same ID.

### [F9] Touch long-press/aim state stranded across HUD switches — Severity: Medium; Category: stuck state; Location: 1595-1614, 1632-1684, 1690-1699
Evidence: long-press sends RMB PRESS only in menus (1696-1697) and its RELEASE only in the non-ingame FINGERUP branch (1606-1608); if `hud_active` becomes `&hud_ingame` before finger-up, the ingame branch (1595-1600) consumes the UP with no RMB release. Symmetrically an aim finger's motion becomes menu drag/scroll if the HUD switches mid-drag (1656-1684), and aim fingers are never cleared on HUD/screen change or deinit.
Trigger: long-press in a menu that transitions to game (join/respawn), or open chat/menu while aim-dragging. Effect: latched RMB in menu context (stuck context action/drag), camera finger scrolling menus. Fix: on HUD switch (or in poll when `hud_active` changes) release long-press RMB, clear aim fingers with matching RMB release.

### [F10] `window_key_down` indexes without bounds check — Severity: Low; Category: memory; Location: 472-474, 1050-1052
Evidence: `return window_pressed_keys[key];` both backends. All current callers pass `WINDOW_KEY_*` constants (cameracontroller.c etc.), so latent only. Fix: `if(key<0||key>=WINDOW_KEY_COUNT) return 0;`

### [F11] Null-deref surface inconsistent with guarded neighbours — Severity: Low; Category: crash; Location: 463-511, 793-845 (GLFW); 1039-1087, 1365-1374, 1382-1414 (SDL)
Evidence: `window_shift_down`/`window_cursor_hand` guard `hud_window/impl`, but clipboard, mousemode, mouseloc (also derefs `x`,`y` unchecked), title, present, closed, SDL deinit (`SDL_DestroyWindow(hud_window->impl)`) do not. Trigger: any call before `window_init`/after `window_deinit` (error paths, shutdown ordering). Effect: segfault instead of no-op. Fix: uniform guard macro at API entry.

### [F12] SDL window creation unchecked; size/multisamples unvalidated both backends — Severity: Low; Category: error handling; Location: 555-557, 582-616 (GLFW); 1200-1251 (SDL)
Evidence: `hud_window->impl = SDL_CreateWindow(...); ctx = SDL_GL_CreateContext(hud_window->impl);` with no NULL check on the window; retry ladder `SDL_DestroyWindow` leaves `impl` dangling until reassignment; `settings.window_width/height/multisamples` from config are passed through unchecked (0/negative/huge). Trigger: corrupt/hand-edited config resolution. Effect: misleading "context failed" fatal + exit instead of clamping to a sane default; possible driver rejection loops through the ladder with the same bad size. Fix: clamp size to e.g. 320x240..16384 and multisamples to 0..16 at init; check window NULL separately with its own message.

### [F13] Android JNI null-handling gaps — Severity: Low; Category: crash/false success; Location: 874-887, 890-953
Evidence: `window_share_file` doesn't null-check `path` before `NewStringUTF`; none of the three helpers check `GetObjectClass` result before `GetStaticMethodID(env, cls, ...)`; `window_install_apk` sets `handed_over=1` even if `NewStringUTF` returned NULL (OOM/invalid UTF-8 filename) and Java silently accepts null. `DeleteLocalRef(NULL)` is safe, but the class/method calls are not. Trigger: OOM, non-UTF8 demo filename, missing Java method. Effect: JNI abort/crash or updater claiming install handoff that never happened. Fix: check `cls`/`jpath`, treat null `jpath` as failure, clear exception after each step.

### [F14] `window_cpucores` uninitialized/edge returns — Severity: Low; Category: portability; Location: 1775-1799
Evidence: Haiku ignores `get_system_info` return and returns `info.cpu_count` from uninitialized `info` on failure; Apple lacks the `INT_MAX` check the Linux-touch branch has; `get_nprocs()` result unchecked. Mitigated: sole caller chunk.c:178 clamps `min(max(cores-1,1),MAX)`. Fix: initialise/check and clamp to >=1 in the function itself.

### [F15] Text/keyname encoding edges — Severity: Low; Category: input; Location: 323-342, 418-420
Evidence: GLFW char callback encodes UTF-16 surrogates (0xD800-0xDFFF) as invalid CESU-8, passes control codepoints and NUL (empty string) to `text_input`; Windows keyname does `glfwGetKeyScancode(keycode) << 16` (overflow for large scancodes) and passes `size_t length` to `GetKeyNameTextA`'s `int` parameter, with no keycode range check (non-Windows branch has one). Effect: invalid UTF-8 into chat fields, garbage key labels. Fix: reject surrogates/controls (<0x20 except tab), clamp length, mask scancode to 0xFF.

### [F16] Deinit/reinit state not reset — Severity: Low; Category: lifecycle; Location: 760-762, 1365-1374, 1376, 1314-1315
Evidence: SDL `quit` stays 1, `aim_finger/aim_finger2` keep pointing into the memset `fingers` array, `mx,my` and hand cursor persist (cursor never freed either backend); GLFW deinit is bare `glfwTerminate` with joystick/hand-cursor state retained. Trigger: any in-process restart/re-init path. Effect: instantly "closed" window, phantom aim finger. Fix: reset all file statics in init/deinit.

### [F17] GLFW window centering can place window off-screen — Severity: Low; Category: UI; Location: 624-627, 711-712
Evidence: `(mode->width - settings.window_width)/2` negative when saved window is larger than the monitor (resolution downgrade, monitor unplugged). Effect: title bar off-screen, window hard to grab. Fix: clamp position to >=0 (and size to mode size).

### [F18] GLFW `window_textinput`/`window_setmouseloc` are silent no-ops — Severity: Low; Category: feature silently not working; Location: 217-219
Evidence: empty bodies vs SDL versions that start/stop text input and set mouse loc. If any shared code relies on `window_textinput(0)` to stop IME composition or on setmouseloc for menu warping, it silently does nothing on GLFW. Fix: document as intentional in header or implement via GLFW char-callback gating / `glfwSetCursorPos`.

## Suspected issues / needs runtime test

### [S1] Wayland fullscreen success check races async configure — Severity: Medium (suspected); Location: 674-699, 707-733
`fullscreen_failed` is decided immediately after `glfwSetWindowMonitor` by `glfwGetWindowMonitor(...) != monitor`, and `window_applying` only covers the synchronous call; the file itself notes Wayland configure arrives on next poll (738-743). If GLFW reports the monitor only after configure, every Wayland fullscreen request self-cancels as "failed" and async resize callbacks note the fullscreen size as windowed. Test: native Wayland session, toggle fullscreen, watch log + `settings.fullscreen`; also leave-fullscreen path (714).

### [S2] `hud_active` dereferenced without null check in event paths — Severity: Medium (suspected); Location: 405-410, 768-774, 1114-1119, 1486, 1493, 1605, 1673-1683
Other spots guard it (1554, 1690), implying NULL is possible (startup/shutdown). A key/wheel/finger event before the first HUD is set, or during teardown, would crash. Test: inject keypress during loading; check hud.c:546-551 whether `new` can be NULL.

### [S3] `players[local_player_id]` unchecked in touch paths — Severity: Medium (suspected); Location: 1355, 1645-1646
camera.c:88/126 explicitly guard `local_id < 0 || >= PLAYERS_MAX`, implying -1 is a real state; `window_aim_zone`/finger-motion index directly. Gated on `hud_ingame`/FPS, so likely valid in practice. Test: spectator/death-cam transitions with touch down; ASan build.

### [S4] Modifier/action encodings differ per backend — Severity: Medium (suspected); Location: 403-410 (GLFW mods + raw GLFW action), 1112-1119 + 1424-1430 (SDL `KMOD_CTRL|KMOD_GUI`), 1445/1458 (SDL click mods always 0 vs GLFW 237)
GLFW passes `GLFW_MOD_CONTROL/SUPER` bits and raw `GLFW_PRESS/RELEASE/REPEAT`; SDL passes `KMOD_*` bits and `WINDOW_*` actions; SDL mouse clicks pass mods=0. Unless main.c/hud.c normalise per-backend with `#ifdef`, Ctrl+C/Ctrl+click work on one backend only. Test: Ctrl+C copy and Ctrl+click on SDL build vs GLFW build; grep downstream `mods` checks (none matched `GLFW_MOD|KMOD` patterns in the cross-check).

### [S5] Gamepad already connected at launch may never be detected — Severity: Medium (suspected); Location: 204-215, 645
`joystick_available` is set only from the connect callback; there is no `glfwJoystickPresent` scan after `glfwSetJoystickCallback`. If GLFW doesn't replay existing devices (documented behaviour is callback-on-change), a pad plugged in before launch is dead until replugged. Test: launch with pad connected, check "Joystick detected" log.

### [S6] Focus loss may latch pressed keys — Severity: Medium (suspected); Location: 306-321 (GLFW focus cb only recaptures cursor), 1461-1482 (SDL window events: resize only)
No release-all on focus loss either backend. If the OS/GLFW/SDL doesn't synthesize key-ups for held WASD on alt-tab, movement sticks on return (same class as F4). Test: hold W, alt-tab, release W, alt-tab back.

### [S7] Clipboard lifetime/NULL contract — Severity: Low (suspected); Location: 463-465, 1038-1043
SDL cache is freed on the next `window_clipboard()` call (UAF for any caller storing the pointer); both backends can return NULL (no clipboard text / GLFW error). Callers chatlog.c:1430, hud.c:5634 not verified for NULL handling. Test: paste with empty clipboard; grep callers for stored pointer.

### [S8] Context-ladder/hint ordering quirks — Severity: Low (suspected); Location: 1132-1159, 1177-1242, 632-648
SDL hints set before `SDL_Init` (orientation/iOS home indicator may need re-apply); GLES 1.1 retry keeps `SDL_GL_CONTEXT_PROFILE_ES` attribute from the 2.0 attempt; GLFW shows window before callbacks are installed and never calls initial `reshape`, relying on first `window_apply` to sync a WM-imposed size. Test: GLES-only device forcing fallback; tiling WM (sway) launch size vs viewport.

### [S9] Touch aim sensitivity trusts config float — Severity: Low (suspected); Location: 1643-1650
`settings.mouse_sensitivity` from `atof` (config.c:583) is only corrected for `0<sens<0.01` (config.c:587-588); negative/NaN/Inf in config gives inverted/dead/NaN camera deltas (desktop path hud.c:4729 shares this). Test: config `mouse_sensitivity=nan`, touch-drag.

### [S10] Mouse-scale staleness in rapid resize / monitor move — Severity: Low (suspected); Location: 283-294, 1466-1479
Scale = current drawable / event window size; during rapid resizes the queued event size and current drawable disagree, and moving between differently-scaled monitors without a framebuffer-size change never updates scale (window-size callback 295-297 doesn't). Symptom: transient/permanent click offset on HiDPI. Test: drag-resize fast on Retina/200% scaling; move window across mixed-DPI monitors.

### [S11] VLA sized by config registration count — Severity: Low (suspected); Location: 386-387, 1095-1096
`int results[count]` with count from config; bounded in practice by registered actions (~hundreds), but a crafted config with thousands of aliases for one key risks stack exhaustion, and the fill call's return is unchecked against the allocated count. Fix with F1's capacity parameter. Test: generated config with 100k bindings, ASan.

### [S12] `window_time` float precision / origin sentinel — Severity: Low (suspected); Location: 457-459, 1019-1034
Float seconds: ~1ms quantization by ~4.5h, ~8ms by ~36h — animation staircase returns on long sessions (the thing the perf-counter change fixed). SDL `origin==0` sentinel re-inits if the first counter read is legitimately 0. Test: fake long uptime / unit-check quantization; consider double internally.

### [S13] `window_open_url` portability/ignored failures — Severity: Low (suspected); Location: 1748-1772
Android/iOS branch assumes SDL macros exist (a GLFW mobile build would hit `#if SDL_VERSION_ATLEAST(...)` with an undefined function-like macro); `ShellExecuteA` result ignored; validator allows spaces/`;`/`&` (safe inside the double quotes given `"`/`\`/`$`/backtick/control are rejected — no shell breakout found), but `https://` with no host passes. Test: click malformed link from chat on Windows/macOS.

## Gameplay / physics / feel risks
No physics here; input-feel risks are F2/F3 (gamepad mouse suppression, frame-rate-dependent stick look, drift), F6 (camera snap after menus), F4/F9 (latched movement/RMB), F5 (touch/mouse coordinate mismatch), S6 (alt-tab stuck keys), S9/S12 (sensitivity/clock). Touch aim-zone geometry (1317-1363) mirrors hud.c rects via `hud_minimap_rect`/`hud_palette_rect` for map/palette but hardcodes button/joystick fractions — drift between the two files would silently eat or leak aim touches; worth a shared-constants pass.

## Suggestions (not bugs)
1. Add capacity parameter to `config_key_translate` and use it everywhere (fixes F1/S11 at the root); low effort, touches config.c/h + 4 call sites.
2. Clamp touch coordinates to [0,1] and window size/multisamples/sensitivity at load; cheap defence against malformed OS/config input.
3. Replace `system("xdg-open …")` with SDL_OpenURL on desktop SDL builds too, dropping the shell entirely; keep validator as belt-and-braces.
4. Cache `window_on_wayland()` result — currently `glfwGetVersionString`+`strstr` per keyname/apply call; trivial win in settings-menu key listing.
5. Extract shared dedup-dispatch (343-412 vs 1091-1121 are near-identical) so backend fixes (S4) land once.
6. Log once when gamepad input first activates/deactivates mouse suppression (after F2 fix) to make "mouse dead" reports diagnosable.

## Cross-file checks
- config.c:847-864 `config_key_translate` body — unbounded writes, confirms F1/S11; config.h:272 declaration (no capacity).
- main.c:1989-2001 `reshape` body — stores size unchecked, confirms F7 impact.
- window_key_down callers (cameracontroller.c:307-650 etc., 25 hits) — all enum constants, F10 latent.
- window_clipboard callers chatlog.c:1430, hud.c:5634; window_mouseloc callers hud.c:2351, main.c:2297/2303 — existence only, NULL/lifetime handling not verified (S7, F5).
- hud.c:546-551 `hud_active = new` — nullability unverified (S2); camera.c:88/126 local-id guards imply -1 possible (S3).
- hud.c:8202-8266 settings commit calls `window_set_windowed_size` before `window_fromsettings` — pending-size flow is coherent, no bug filed.
- chunk.c:178 clamps `window_cpucores()` — mitigates F14. config.c:583-588 sensitivity parsing (S9); main.c:2513-2542 vsync>1 = software cap, so `window_swapping(0)` for vsync>1 is intended, not a bug.
- common.h:91/97/120 provides sys/stat.h + sys/sysinfo.h — `stat`/`get_nprocs` declarations OK.
- No downstream `mods & GLFW_MOD/KMOD` matches found — S4 left suspected.

## Coverage statement
Read all lines 1-1799 (two chunks: 1-1600, 1601-1799) of the 1799-line file; block table tiles 1-EOF contiguously. One batched cross-file grep pass as listed above; no other files read in full. Could NOT verify: downstream `keys()`/`mouse()`/`mouse_click()` handling of mods/actions/deltas (S4/F6 effect size), `hud_active` nullability, clipboard caller handling, actual GLFW/SDL/Wayland runtime behaviour (S1/S5/S6), Java side of JNI helpers, and build-variant compilation (only one backend compiles per build; the other was audited by reading). Line numbers verified from numbered output.
