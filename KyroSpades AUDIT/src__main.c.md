# Audit: src/main.c
- Lines/bytes: 3208 lines, 179164 bytes. Role: program entry point and frame orchestrator — settings defaults, CLI/platform staging, window/GL init, fixed+fast physics loop, `display()` world/HUD rendering including the post-process/lens-flare pipeline, chat storage, input callbacks, screenshot capture, and shutdown ordering. Overall risk verdict: **Medium** — no confirmed memory-corruption in normal paths (chat/postproc/screenshot bounds are mostly carefully handled), but several confirmed frame-rate/GL-state/perf defects and suspected validation gaps around player id, window size, and grenade cooking that need runtime tests. Confirmed: 14 (F1-F14); suspected: 10.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-90 | License, includes | GPL header; ~55 module headers, Android SDL includes | OK |
| 91-107 | Globals, `ms_rand` | fps/dt/physics alpha, weather-sound flags, LCG seeded 1 | Sugg.6 (never seeded here) |
| 108-210 | `postproc` state, `postproc_release_targets/all` | FBO/texture/shader handles; unbind-then-delete, MSAA reset | OK; dead `depth_rb` (Sugg.5) |
| 211-232 | Screenshot/chat globals | Anim state, pending flag, `chat[3][128][256]`, session log arrays | F4 |
| 233-324 | `chat_push_one`, `chat_add`, `chat_clear` | Shift-down ring (slot 0 = input), split on `\n` (≤16 segs), session log append/shift | F4, F11, S9 |
| 325-341 | `chat_showpopup` | Bounded copy into 256B popup, timer/duration | S9 |
| 342-382 | `intel_drop_render_y`, `apply_smoke_core` | Protocol→render Y conversion, floor scan under lock; smoke core moves team-1 base/intel | Core coords unbounded (S3 note) |
| 383-455 | `render_objective_models` | CTF intel/tents, TC tents via kv6 | OK |
| 456-517 | `drawScene` | Terrain+lighting, water, fog, particles/tracers/grenades/objectives | F6 context, S12 |
| 518-604 | FBO comment, `profiler_draw_overlay` | Perf overlay panel + stage lines + GL stats | F10 |
| 605-611 | `hud_emit_surface_strip` | Microui surface strip → quad | OK |
| 612-701 | `display` setup | Window apply, render scale, needs-postproc decision, clear colour | F3 |
| 702-812 | Postproc targets | Scene/depth/flare texture+FBO creation, failure latch, MSAA configure | F2 (flare half) |
| 813-985 | Grade shader compile | GLSL (programmable + legacy), uniform contract check, sampler binding | OK |
| 986-1125 | Flare shader compile, bind decision | Ghost-flare GLSL both backends, uniform lookup, scene FBO bind | F2, F13, S7 |
| 1126-1223 | Scene setup | Viewport, chunk update, projection, flashlight, lighting prepare, world-hold | F3, S3 |
| 1224-1329 | Sky, `drawScene`, weapon/grenade cook | Shadow, sky/gradient fallback, scene, held-block repeat, 3 s grenade cook packet | F6, S1 |
| 1330-1427 | Block-pick outline, item-disable | Drag line cubes[1200] outline, item showup/button delay | F5, S11 |
| 1428-1495 | Viewmodel + player render | Interpolation begin, eye-Y hack, depth-range, `player_render_all`, fog off | S12 |
| 1496-1641 | Postproc composite: flare pass | State save, sun projection, flare into aux target | S7 |
| 1642-1765 | Grade pass + state restore | iOS copy mode, uniforms, quad, restore, held-world rebind | Mostly OK |
| 1766-1895 | HUD 3D/2D | Interpolation end, ortho, microui style scaling, command replay | S8, S12 |
| 1896-1941 | Screenshot anim, overlay, end `display` | Shrink/fade thumbnail, profiler, batch flush, MSAA re-enable | F10, F12 |
| 1942-2002 | `init`, `reshape` | GL state, subsystem init order; viewport/settings sync, vsync | F3 |
| 2003-2088 | `mu_*_translate`, `text_input` | Button/key mapping; chatlog routing, selection replace, bounded insert | F7, S5 |
| 2089-2178 | `keys` | Microui keys/shortcuts, pressed-keys/toggles, fullscreen/screenshot/save/record | S4, S5 |
| 2179-2292 | `screenshot_capture` | Back-buffer readback, flip, PNG encode, anim texture, sound | F12, S10 |
| 2293-2323 | `mouse_click/mouse/mouse_scroll` | HUD + microui forwarding | OK (double-feed by design, cf. S5) |
| 2324-2367 | `deinit`, `on_error` | Ordered worker/GL shutdown; fatal log | OK; `s==NULL` unguarded (S9 note) |
| 2368-2453 | iOS/macOS staging (`ios_copy_*`) | Bundle→prefs recursive copy, version stamp, chdir | F8 |
| 2454-2553 | Perf preset, frame pacing | ButterSpades-parity settings; sleep+spin cap wait | Sugg.4 |
| 2554-2740 | `main` defaults/platform/log | ~180 setting defaults, Android/iOS/mac chdir, subdirs, log file, srand | Sugg.6 |
| 2741-2892 | CLI, config, window, connect | Flag parse, preset/profiler, GLEW, `init`, atexit, room/address connect | S10 |
| 2893-3066 | Main loop: pace/input/physics | dt, poll, network-early, menu key clear, 60 Hz fixed + fast loops, weather | F1 |
| 3067-3208 | Display/present tail | Pending block, `display`, F9/replay keys, recorder/screenshot, loading-end timer, sound/network/present, fps | F9, F14 |

## Confirmed bugs
### [F1] Unbounded `dt` feeds non-physics systems — Severity: Medium; Category: frame-rate/dt; Location: 2918-2921, 1150, 1190, 3063-3077
Evidence: `double dt = fmax(frame_start - last_frame_start, 0.0); dt_float = (float)dt;` — no upper clamp anywhere. Why wrong: physics accumulators are clamped (3046-3049) but `dt_float` consumers are not: `camera_ads_update(dt_float)`, `lighting_flashlight_update(dt_float,...)`, `damagefx_update`, `lightning_update`, weather-sound fades. Trigger: window drag, debugger breakpoint, OS suspend/resume, multi-second map load stall between frames. Effect: ADS/flashlight/damage-vignette/lightning state jumps by the whole stall in one frame (snap/expire) while physics correctly slow-mos — visible pop inconsistent with the world. Fix: `dt = fmin(fmax(...,0.0), 0.25)` for `dt_float` (keep raw dt for fps), or clamp each consumer.

### [F2] Lens-flare shader/FBO failure retries every frame — Severity: Medium; Category: perf/ignored-error; Location: 787-808, 989
Evidence: `if(settings.lens_flare && !postproc.flare_shader)` recompiles with no `*_attempted` latch (contrast grade shader 813 `shader_attempted`); flare FBO incompleteness (801-806) zeroes handles with no `target_failed`-style latch (contrast 658-666). Why wrong: a driver that rejects the flare shader/target pays a full GLSL compile (and likely log spam) plus texture/FBO alloc+completeness check **every frame** forever. Trigger: lens flare on + shader compile failure or incomplete flare FBO. Effect: severe fps collapse exactly on weak drivers. Fix: add `flare_shader_attempted`/`flare_target_failed` latches cleared in `postproc_release_targets`, mirroring the grade path.

### [F3] Window dimensions never validated (0/negative/huge) — Severity: Medium; Category: edge-case/overflow; Location: 628-631, 1153-1155, 1989-1997
Evidence: `int render_width = (settings.window_width * render_scale + 50) / 100;` then only `<1` clamp on the result; `reshape` stores width/height unchecked; aspect `(float)scene_w/(float)scene_h`. Why wrong: height 0 (minimised/0-size resize, config `yres=0` via atoi) → aspect Inf/NaN into `matrix_perspective`; negative dims → negative viewport/ortho; width >~21M → signed overflow UB in `width*render_scale`. Screenshot path guards this (2216) but `display` does not. Trigger: minimise on some WMs, hand-edited config. Effect: NaN matrices (black/garbage frame, possibly sticky camera state), UB. Fix: clamp in `reshape` and at `display` entry: `width=clamp(width,1,16384)` etc., compute render size in 64-bit.

### [F4] Session-log/chat shift amplification — Severity: Medium; Category: hot-path performance; Location: 235-237, 263-268, 299-304
Evidence: once `session_log_count >= SESSION_LOG_MAX` (4096), every chat line `memmove`s `(4096-1)*256` ≈ 1 MiB (+16 KiB colours); each `chat_push_one` also shifts ~32.7 KiB total across the three arrays (32,256 B text + 504 B colour + 504 B timer), up to 16 segments/message. Why wrong: O(n) shift per message on a network-driven path; a chatty/hostile server (or killfeed spam) makes the client memcpy ~1 MiB per line on the frame thread. Trigger: long session (>4096 lines) + chat flood. Effect: frame hitches proportional to message rate. Fix: ring buffer with head index for session log (and ideally chat), O(1) append.

### [F5] Block-outline leaks colour and line width — Severity: Low; Category: GL state; Location: 1381-1382, 1416-1417
Evidence: `glColor3f(r,g,b); glx_set_line_width(1.0F + 7.0F * drag_active_f);` … only depth test/mask restored. Why wrong: colour (white/yellow/red) and width up to 8 persist into `player_render_all`, HUD lines, recorder border (which resets width but not colour). Trigger: drag-building a block line, then release. Effect: subsequent line rendering up to 8 px thick / tinted until something else resets it. Fix: save/restore colour + `glx_set_line_width(1.0F)` after the loop (cf. recorder flash 3127).

### [F6] Sky-gradient fallback leaks texture/shade state — Severity: Low; Category: GL state; Location: 1246-1277
Evidence: `glDisable(GL_DEPTH_TEST); glDepthMask(GL_FALSE); glDisable(GL_TEXTURE_2D); glShadeModel(GL_SMOOTH);` … restores only depth mask/test. Why wrong: `GL_TEXTURE_2D` stays disabled and shade model smooth into `drawScene()`; `drawScene` resets shade model (459-463) but nothing here re-enables texturing — correctness depends on chunk code re-enabling it. Trigger: non-core GL, sky shader unavailable, gradient on. Effect: potentially untextured terrain / wrong shading on legacy path. Fix: `glEnable(GL_TEXTURE_2D)` + restore shade model after the quad.

### [F7] Chat text-input deletes selection before validating insertion — Severity: Low; Category: UI/input; Location: 2068-2080
Evidence: selection `memmove` deletion (2072) runs before `if(len + add >= cap - 1) return;` (2080). Why wrong: an over-long paste into a near-full chat line destroys the selected text and inserts nothing. Also cap check is off-by-one conservative: `len+add==255` fits `char[256]`+NUL but is rejected, so max chat length is 254. Trigger: select text in chat, paste long string. Effect: silent data loss in the input box. Fix: compute post-deletion length first; `if(len - (hi-lo) + add > cap-1) return;` before mutating.

### [F8] iOS/macOS staging treats partial copies as success — Severity: Low; Category: ignored errors/file IO; Location: 2376-2390, 2440-2445
Evidence: `fwrite`/`fclose` results ignored in `ios_copy_file`; stamp file written unconditionally after `ios_copy_tree`. Why wrong: disk-full/interrupted copy leaves truncated assets, mtime-skip (2379: dst newer than src) then preserves the corrupt file, and the version stamp prevents re-staging until next version bump. Also `snprintf` path truncation at 2048 is silent, and `stat` follows symlinks so a symlinked dir cycle recurses unboundedly (bundle is trusted, hence Low). Trigger: first launch with low storage / killed mid-copy. Effect: permanently broken assets, cryptic load failures. Fix: check fwrite/fclose, copy to temp+rename, only stamp if tree copy reported success; use `lstat` and skip symlinks.

### [F9] Loading-screen timer state leaks across transfers — Severity: Low; Category: state machine; Location: 3166-3180
Evidence: `static float loading_screen_seen_time` reset only on the completion path (3174). Why wrong: if `network_map_transfer_end` is cleared externally — network.c clears it in at least eight places (193, 216, 858, 2169, 2182, 2219, 2333, 2598) — before 0.5 s elapses, the next transfer inherits the stale timestamp and ends instantly, skipping the minimum loading-screen dwell (and `teamplay_apply_pending` timing). Also `float` vs `window_time()` double loses precision on long uptimes. Trigger: disconnect/reconnect during map transfer. Effect: loading screen flash/skipped apply ordering. Fix: reset when `!network_map_transfer_end`; store `double`.

### [F10] Profiler overlay clobbers blend/font state before batch flush — Severity: Low; Category: GL state; Location: 555-603, 1934-1936
Evidence: overlay enables blend, `font_select(FONT_FIXEDSYS)`, ends `glDisable(GL_BLEND)` unconditionally; `display` then calls `glx_batch2d_flush()` for queued 2D quads. Why wrong: queued translucent quads — including the overlay's own alpha-0.45 background quad when 2D batching is on (`glx_draw_quad_2d` appends to the batch, glx.h:149) — flush with blending off (opaque), unless `font_render` flushes the batch first, and the selected font is not restored for later text. Trigger: `--prof`/`--perf-2d-batch` together, or any post-overlay text assuming previous font. Effect: visual artefacts in diagnostic mode. Fix: save/restore blend enable+func and font; or flush batch before overlay.

### [F11] `chat_add` blank-line and truncation behaviour — Severity: Low; Category: logic; Location: 253-313
Evidence: message ending in `\n` pushes a final empty segment (i==total_len after last newline); empty message pushes one blank line; a >255-char segment is truncated and its remainder dropped (257), and the tail slot (16th push, after 15 loop segments) keeps embedded `\n` for all remaining lines in one slot (290-296) — the overlap the splitter exists to prevent. Why wrong: spurious blank chat/session lines (also consuming the 1 MiB-shift budget, F4) and silent message loss. Trigger: server message with trailing newline or long line. Effect: blank lines in HUD/log, missing text. Fix: skip final empty segment if it follows a newline; continue long segments into next slot.

### [F12] Screenshot completion handling — Severity: Low; Category: logic; Location: 2224, 2265-2291
Evidence: filename is seconds-resolution `screenshots/%ld.png` (rapid screenshots overwrite); on `lodepng_err` the anim thumbnail and `sound_screenshot` still play as if saved; if `glGenTextures` yields 0, `screenshot_anim.active=true` with texture 0 never clears (1897 requires texture). Why wrong: misleading feedback + lost captures. Trigger: two screenshots within 1 s; unwritable dir. Effect: overwritten PNG, success sound on failure. Fix: add counter/ms to name; only animate/sound on success; clear `active` when texture==0.

### [F13] Flare uniform init runs every frame in programmable builds (brace/preprocessor) — Severity: Low; Category: perf/GL state; Location: 989-1112
Evidence: in `GLX_PROGRAMMABLE` builds the structure is `if(settings.lens_flare && !postproc.flare_shader) { if(glx_version) {...} else {legacy...} }` — the `}` at 1094 closes the else and the `}` at 1100 closes the 989 if, so the uniform-init block at 1102-1111 sits **outside** the compile-once guard (in non-programmable builds 1102 is inside and 1112 closes 989, as intended). Why wrong: once a flare shader exists, every `needs_postproc` frame redoes 6 uniform-location lookups (1103-1109), binds the flare program, re-uploads sampler units, and ends `glx_use_program(0)`, clobbering the previously bound program — even after lens flare is turned off, as long as another post-process keeps the pass alive. Trigger: programmable build, lens flare enabled once, any post-process on. Effect: per-frame string lookups/program switches (cost depends on glx caching) and a needless program-state clobber before scene setup rebinds. Fix: remove the extra closing brace so 1102-1111 is inside the 989 guard in both builds; save/restore the previous program instead of binding 0 (cf. 977-982).

### [F14] Recording border never actually blinks — Severity: Low; Category: jank/UI; Location: 3141-3162
Evidence: `float blink = sin(window_time() * 3.0F) * 0.5F + 0.5F; if(blink > 0.0F) { ... glColor4f(1,0,0,0.7F); draw border }` — blink is in [0,1], so the condition is true except at the exact sine trough, and alpha is constant. Why wrong: the intended blink is a solid border. Trigger: recording active (non-ES build). Effect: constant red frame instead of a blinking indicator. Fix: `if(blink > 0.5F)` or scale alpha by blink.

## Suspected issues / needs runtime test
### [S1] Grenade cook sends with zero grenades and repeats while held — Severity: Medium (suspected); Category: gameplay/exploit; Location: 1308-1328
Evidence: no `local_player_grenades > 0` check; `local_player_grenades = max(local_player_grenades - 1, 0);` then packet sent + `read_PacketGrenade` locally, `lmb_start` reset so holding LMB re-fires every 3 s. Why suspected: `held_item` may be switched away elsewhere when count hits 0; cameracontroller.c:268/286 special-cases held-grenade-with-0-count (action not verified), which may already prevent selection/use. Test: set grenades=0 with grenade selected (or cook last grenade and keep holding), watch for repeated local grenades/packets. Fix if confirmed: guard count>0 and require re-press.

### [S3] Unguarded `local_player_id` / `hud_active` dereferences — Severity: Medium (suspected); Category: null/OOB; Location: 687, 1184-1187, 1290-1299, 2030, 2091, 2295
Evidence: `players[local_player_id]` used before/without validation; the 1294 guard validates `local_id` but falls back to unvalidated `local_player_id`. Cross-file: `local_player_id` is `unsigned char` (player.h:58), `PLAYERS_MAX = PLAYER_ID_SERVER+1` (player.h:34), network sets it from packet (network.c:578) or `PLAYERS_MAX-1` (564); `hud_active` is a zero-initialised global (hud.c:108) dereferenced in input callbacks — though in main.c they are only polled from the loop after `init()`/`hud_init`, so the hud-null half is weak; the player-id half is the live concern. Why suspected: network/hud init ordering may guarantee validity. Test: fuzz StateData player_id ≥ PLAYERS_MAX; deliver input event during window creation. Fix: validate/clamp at assignment and at `display` entry; null-check `hud_active` in callbacks. (Same pattern: `apply_smoke_core` int16 coords 372-382 unclamped before tent render.)

### [S4] Synthetic textbox shortcut keys never released — Severity: Low (suspected); Category: UI/input focus; Location: 2104-2116
Evidence: `mu_input_keydown(MU_KEY_SELECT_ALL/COPY/CUT/PASTE)` with no matching keyup, and physical A/C/X/V keyups translate to 0 in `mu_key_translate`, so the synthetic bits may stay set in microui's key-down state. The Shift+A/C/X/V variant is disproved: window.c masks mods to Ctrl/Cmd only before calling `keys()` (window.c:403 `mods & (GLFW_MOD_CONTROL | GLFW_MOD_SUPER)`, SDL window.c:1426 `KMOD_CTRL | KMOD_GUI`), so Shift alone gives `mods==0`. Why suspected: microui's textbox handler keys off `key_pressed` (microui.c:1302), so the action likely fires once; only code reading `key_down` for these bits would misbehave. Test: Ctrl+A in a textbox, inspect `ctx->key_down` afterwards. Fix: emit matching `mu_input_keyup` after handling, or use a one-shot API.

### [S5] Text/keys double-feed and movement keys while chatting — Severity: Low (suspected); Category: UI/input; Location: 2030-2048, 2124-2137
Evidence: `text_input` always feeds microui, then also chat input (chatlog branch returns, chat branch doesn't); non-toggle `window_pressed_keys[key]=1` set even when `chat_input_mode != CHAT_NO_INPUT` (only toggles are gated, 2126). Why suspected: ingame HUD may have no active textbox and movement may be gated downstream. Test: open chat, type WASD — check player movement and any textbox receiving chars. Fix: route exclusively by focus; gate pressed-keys while chatting (preserving release-clear).

### [S7] Lens-flare occlusion may silently never/always trigger; program clobber — Severity: Low (suspected); Category: rendering; Location: 1018-1019, 1107-1110, 1588-1595
Evidence: `occlusion = onScreen * step(1.0, sunDepth)` requires depth exactly ≥1.0 at sun pixel — sky geometry at far plane may store 0.9999x, killing the flare; cloud mask multiplies by scene alpha, but comment at 1547 says geometry alpha is 0 — if sky also writes alpha 0, clouds-on kills flare. (Program clobber from flare uniform init is confirmed and expanded as F13.) Test: flare on, look at sun with/without clouds, compare. Fix: `step(0.999, sunDepth)`/smoothstep; verify sky alpha contract.

### [S8] Flag icon id START-1 draws default flag sector — Severity: Low (suspected); Category: logic; Location: 1852-1854
Evidence: `if(cmd->icon.id >= HUD_FLAG_INDEX_START - 1) texture_flag_offset(cmd->icon.id - HUD_FLAG_INDEX_START, ...)` — id == START-1 yields offset index -1. Cross-file: `texture_flag_offset` guards `index >= 0` (texture.c:131-132), so this is not OOB; it defaults the UVs and still draws a flag sector, bypassing the `ui_images` fallback. Why suspected: an unknown-country flag index may be -1 (hud.c:7256 emits index+START), making id 63 reachable, or no caller ever emits START-1. Test: unknown country in server list, check flag icon. Fix: `>= HUD_FLAG_INDEX_START` if ids are START-based, and handle -1 as no flag.

### [S9] Public chat/popup APIs trust channel and non-null msg — Severity: Low (suspected); Category: untrusted input; Location: 234-251, 316-319, 331-337, 2365-2367
Evidence: `chat[channel]` with no `0<=channel<3` check in push/add/clear; `strlen(msg)`/`strncpy(...,msg)` with no NULL check; `on_error` `%s` on possibly-NULL `s`. Cross-file: all chat_add callers found pass literal 0/1/2, chat_clear 0/1/2 — so currently latent, but these are network-adjacent APIs (popup body comes from packets, network.c:255-259). Test: unit-call `chat_add(3,...)`, `chat_showpopup(NULL,...)` under ASan. Fix: early-return guards at API entry.

### [S10] Non-core GLEW failure continues into possibly-null entry points — Severity: Low (suspected); Category: ignored errors; Location: 2832-2842
Evidence: non-core `glewInit()` failure logs and continues; later extension entry points may be null. (The screenshot-allocation half is disproved: `CHECK_ALLOCATION_ERROR` logs fatal and `exit(1)`s, common.h:204-207, so `pic_data` is never used null.) Test: run with broken GL / forced glewInit failure on the legacy path. Fix: exit or disable extension features on failure, as the Core path does.

### [S11] `item_disabled` future-timestamp locks buttons — Severity: Low (suspected); Category: state machine; Location: 1420-1427
Evidence: `if(window_time() - players[local_player_id].item_disabled < 0.3F)` is true for any future `item_disabled`, and the body pushes `lmb_start/rmb_start` to `now+0.5` and clears RMB every frame without updating `item_disabled`. Cross-file setters found store `window_time()`, `window_time()-1`, or 0 (cameracontroller.c:401, hud.c:5600, weapon.c:108/366, aimtrainer.c:163) — no future deadline — except player.c:621 stores `game_time()`, whose epoch vs `window_time()` was not verified; if that clock runs ahead, buttons stay suppressed until it is caught. Test: compare `game_time()`/`window_time()` on the player.c:621 path, observe RMB. Fix: `float since = now - item_disabled; if(since >= 0 && since < 0.3F)`.

### [S12] Interpolation begins after scene render — Severity: Low (suspected); Category: feel/judder; Location: 1283, 1436, 1775
Evidence: comment (1429-1435) claims interpolation covers "the ENTIRE scene pass", but `drawScene()` (1283: grenades, objectives, particles) and `camera_apply()` run before `player_render_interpolate_begin()` (1436). Cross-file: begin and end are both internally guarded (player.c:843-850, 868-870), so the unconditional end at 1775 is safe. Test: high-refresh + slow movement, compare grenade/player judder. Fix: move begin before camera/scene or correct comment.

## Gameplay / physics / feel risks
- F1 (dt snap vs physics slow-mo), S1 (grenade cook repeat), S12 (interpolation coverage mismatch) are the feel-relevant items. Fixed-step loop itself is sound: 60 Hz accumulator, max 4 catch-up, excess discarded symmetrically (2963-3049) — no spiral of death; partial-tick alpha clamped 0..1 (3053-3055). Frame pacing (2505-2553) correctly waits before polling input; spin window ≤1 ms is a deliberate CPU/latency trade. Menu-over-game key clearing (2945-2950) preserves crouch bit — good. Demo-frozen still updates camera/tracers/particles/weather in fast loop (2991-3039) while fixed loop freezes — suspected inconsistent freeze, worth a look with S12 testing.

## Suggestions (not bugs)
1. Cache `useCloudMask` uniform location at flare-shader init instead of `glx_uniform_location` every frame (1606); same for rendered/depthmap (1108-1109). Benefit: less per-frame string lookup (unless glx caches). Risk: trivial.
2. Validate/clamp all numeric settings once after `config_reload` (window size, vsync, recording fps/bitrate negatives at 2809-2814, NaN exposure/saturation which bypass needs-postproc comparisons 648-651). Benefit: kills F3-class edges centrally. Risk: low.
3. Sync `settings_tmp` in perf preset (2461-2503) or mark preset active so a settings save doesn't silently revert it. Benefit: preset measurements stay valid. Risk: low.
4. `snprintf` instead of `sprintf` for save-map name (2166-2173, currently safe but fragile); add ms/counter to screenshot/map names (with F12).
5. Remove dead code: `postproc.depth_rb` (never allocated), always-false `flare_applied` additive branch (1609-1615, reset at 1561), `if(1)` wrapper (1428). Benefit: fewer false leads in audits. Risk: none if truly dead.
6. Seed `ms_seed` from time/pid in `main` (currently deterministic LCG from 1, 103-107; `srand(t)` at 2734 doesn't affect it) if varied particle/dirt randomness is desired; also check `localtime`/`strftime` results (2725). Benefit: run-to-run variety, robustness. Risk: reproducibility of visual tests.
7. Move gameplay mutation (`weapon_update`, block place, grenade cook) out of `display()` into the physics/input phase. Benefit: render function becomes pure; repeat rates tied to tick not fps. Risk: medium refactor, behaviour timing changes.

8. Exact-match CLI flags: `--prof-logXYZ` (2769, prefix match) and `--perf-preset=defaultXYZ` (2778) are silently accepted, and an empty argv string is treated as a connect address (2782 `argv[i][0] != '-'`) leading to connection-failure exit instead of the server browser. Benefit: predictable launcher behaviour. Risk: trivial.
9. Replace hardcoded `63`/`63.0F` with `map_size_y - 1` for clarity; currently safe because `map_size_y` is never reassigned (only the 64 default, map.c:51) — former S2 removed for that reason. Risk: none if done mechanically.

## Cross-file checks
- chat_add/chat_clear/chat_showpopup callers (aimtrainer.c, hud.c:5167/5792, network.c:255-259/1235-1250, demo.c:659-661, recorder.c): channels are literals 0/1/2 — S9 is latent, not live.
- map.c:1018-1020 `map_cube_line_full` caps at 1200 — `cubes[1200]` (1355) is correctly sized; no finding.
- network.c:497-522 territory_count validated against array size — TC loop (444) safe; team only upper-clamped via `min(team,2)` (451), negative-team behaviour unverified.
- player.h:34/58, network.c:564/578, hud.c:108 — basis for S3.
- window.c:461/1036 `window_pressed_keys[WINDOW_KEY_COUNT]`, config.c:867 `config_key` — key index safety depends on backend enum range, not verified; no finding raised.
- color_correction.h:9-24 declares `pp_cc_enabled`/`pp_enhanced_visuals` — grade-shader uniform contract (962-970) is satisfiable.
- common.h:185 `SESSION_LOG_MAX 4096` — basis for F4 arithmetic (4095×256 ≈ 1 MiB).
- map.c:51 `map_size_y = 64` is the only assignment to `map_size_y` in src/ — hardcoded 63 is currently correct; former S2 removed (Suggestion 9).
- config.c:576-577 window size from `atoi` unchecked — basis for F3; config.h:217 `ui_language[16]`, name field — `strcpy` defaults (2671-2672) fit.
- player.c:843-866 interpolation begin guard — basis for S12; network.c:2463-2477 room parse writes ≤10-char code into `room_code[16]` (2881) — safe.
- window.c:403/1426 mods masked to Ctrl/Cmd before `keys()` — S4 Shift variant disproved.
- particle.c:828-831/995-998 rain/snow creation internally dt-rate-limited via `window_time()` — former S6 removed.
- texture.c:131-132 `texture_flag_offset` guards negative index — S8 is logic, not OOB.
- common.h:204-207 `CHECK_ALLOCATION_ERROR` exits — S10 allocation half removed.
- player.c:868-870 interpolate-end guarded — S12 end half removed; network.c transfer-end clears (F9) and item_disabled setters (S11) as cited there.

## Coverage statement
Read all 3208 lines in three sequential chunks (1-1600, 1601-3200, 3201-3208) plus one batched cross-file grep (callers/contracts listed above; no other file read in full). Not verified: bodies of called functions (microui key_down clearing semantics, window backend key ranges, kv6_render team indexing, sky alpha/depth writes, game_time epoch, cameracontroller grenade-zero action, texture_flag_index -1 case) — findings depending on those are labelled Suspected with tests. Platform branches (iOS/Android/macOS/ES/Core) reviewed statically only, not compiled or run.

## Verification pass 1
- Source lines re-read: 3208; findings checked: 24 (F1-F12, S1-S12); corrections: 14 — (1) header counts/verdict updated (14 confirmed, 10 suspected; textbox-shortcut cluster removed), (2) coverage rows updated for S2/S6 removal and F13/F14 (table already tiled 1-3208 contiguously, no range fixes needed), (3) F4 chat-shift arithmetic corrected to ~32.7 KiB total, (4) F9 external-clear evidence added (network.c), (5) F10 batch-quad clarification, (6) F11 segment-count wording corrected (15 loop segments + tail), (7) S1/S3 narrowed with cross-file guards, (8) S4 rewritten, (9) S7 program-clobber moved to F13, (10) S8 OOB claim corrected to default-flag logic, (11) S10 allocation half removed, (12) S11 setters narrowed to game_time epoch, (13) S12 unconditional-end half removed, (14) gameplay/cross-file/coverage-statement updated and Suggestions 8-9 added; false positives removed/downgraded: S2 removed (map_size_y never reassigned, only default 64 at map.c:51, so hardcoded 63 is correct), S6 removed (particle_create_rain/snow internally dt-rate-limited, particle.c:828/995), S4 downgraded Medium->Low (Shift variant disproved by mods masking window.c:403/1426); missed findings added: F13 (flare uniform init every frame in programmable builds, brace at 1100), F14 (recording border blink condition almost always true); coverage fixes: none to ranges (already contiguous 1-3208), row finding-ID tags updated as in (2); remaining unverified: S1 cameracontroller grenade-zero action, S3 packet player_id validation before network.c:578, S5 focus routing, S7 sky alpha/depth contract, S8 texture_flag_index -1 case, S11 game_time epoch, platform branches not compiled/run.
