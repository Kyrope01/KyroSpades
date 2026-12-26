# KyroSpades bug report (commits from 2026-12-24 and 2026-12-25)

Scope: `402b323..606d101` (last two days of commits). Focus on runtime bugs
that break features or cause in-game inconvenience.

Baseline before any fixes: `make -C build -j8` built clean and all 130 scripts
under `tests/` passed, so these are logic/runtime bugs the static tests do not
cover. Nothing below was reproduced in a live GPU/audio/network session.

Status note: high and medium findings (#1–#18) have since been patched in the
working tree and the client rebuilds clean. The full test suite was not re-run
after the patches (run was interrupted), so treat those fixes as "built,
needs runtime verification".

---

## High severity

### 1. Gamepad movement keys latch permanently
- **File:** `src/window.c` (GLFW gamepad axis block, around lines 793–801)
- **Cause:** axis polling was changed from assignment to setting only one side:
  ```c
  if(gy < -0.25F) window_pressed_keys[WINDOW_KEY_UP] = 1;
  else if(gy > 0.25F) window_pressed_keys[WINDOW_KEY_DOWN] = 1;
  if(gx < -0.25F) window_pressed_keys[WINDOW_KEY_LEFT] = 1;
  else if(gx > 0.25F) window_pressed_keys[WINDOW_KEY_RIGHT] = 1;
  ```
- **Impact:** an analog stick has no release event. After the first tilt, the
  corresponding movement key stays held forever, so the player keeps running in
  that direction (or cannot stop strafing/backing up).
- **Fix:** assign both directions on every poll:
  ```c
  window_pressed_keys[WINDOW_KEY_UP] = gy < -0.25F;
  window_pressed_keys[WINDOW_KEY_DOWN] = gy > 0.25F;
  window_pressed_keys[WINDOW_KEY_LEFT] = gx < -0.25F;
  window_pressed_keys[WINDOW_KEY_RIGHT] = gx > 0.25F;
  ```

### 2. macOS automatic update never installs
- **File:** `src/updater.c` (`updater_install_macos`, around lines 1283–1335)
- **Cause:** the helper shell script waits for the client PID with
  `while kill -0 "$3" 2>/dev/null; do sleep 1; done`, but the child builds the
  PID argument using its own `getpid()`:
  ```c
  char pid_text[32];
  snprintf(pid_text, sizeof(pid_text), "%ld", (long)getpid());
  ```
  Since `$3` is the helper's own PID and the helper is alive, the loop never
  exits.
- **Impact:** macOS updates download and stage but the bundle is never swapped
  or relaunched.
- **Fix:** capture the parent PID before `fork()` and format that in the child.

### 3. Edit Mode cannot hold the block tool when the player has 0 blocks
- **File:** `src/cameracontroller.c` (`cameracontroller_fps`, around lines 240–255)
- **Cause:** the tool fallback still runs:
  ```c
  if(players[local_player_id].held_item == TOOL_BLOCK && local_player_blocks == 0) {
      players[local_player_id].held_item = local_player_lasttool;
      cooldown = 1;
  }
  ```
  with the same check again in the `cooldown` fallback. Edit Mode has unlimited
  building, and `hud_ingame_scroll` was already changed to allow selecting Block
  with 0 blocks in edit mode, but the next FPS tick switches back to the spade.
- **Impact:** editing/building in Edit Mode is unusable after running out of
  blocks.
- **Fix:** guard both fallback checks with `!edit_mode_local()`.

### 4. Offline local-map join can no longer move the player
- **File:** `src/cameracontroller.c` (`cameracontroller_fps`, removal in `f24c3e8`)
  and `src/hud.c` (`server_c` local file branch, around line 6624)
- **Cause:** `cameracontroller_fps` used to force
  `players[local_player_id].connected = 1; alive = 1;` every frame. Those lines
  were removed (correctly, because they revived dead networked players), but the
  offline local-map branch in `server_c()` never sets `connected`/`alive`.
  `player_update()` only simulates connected players, so `player_move()` never
  runs in that mode.
- **Impact:** joining a local `.vxl` map file leaves the player frozen at spawn
  with no physics/movement.
- **Fix:** in `server_c()`'s `file_exists(address)` branch, initialize the local
  player explicitly: `local_player_id = 0`, `connected = alive = 1`,
  `team = TEAM_1`, position + `physics.eye`, orientation, health/blocks/grenades,
  `weapon_set(false)`, then `player_prev_snap()`.

### 5. TLS receive discards partially read bytes on wait timeout
- **File:** `src/httpclient.c` (`httpclient_tls_recv`, lines 754–773)
- **Cause:** the new wait check returns `MBEDTLS_ERR_SSL_WANT_READ` even when
  bytes have already been read into the destination buffer:
  ```c
  if(httpclient_wait_readable(fd, HTTPCLIENT_ABORT_SLICE_MS) == 0)
      return MBEDTLS_ERR_SSL_WANT_READ;
  ```
- **Impact:** if a TLS record arrives in fragments spaced more than 250 ms apart,
  the bytes already consumed in `buf` are dropped from mbedTLS's stream,
  corrupting the record/handshake and failing HTTP requests (updater, news,
  server list) with decryption/bad-record errors.
- **Fix:** if `received > 0`, return `received`; only return `WANT_READ` when
  nothing was read. Same rule for the `EWOULDBLOCK` path.

---

## Medium severity

### 6. Free-aim custom crosshair is vertically mirrored
- **Files:** `src/hud.c` call site around line 3515, `hud_target_fill()` around
  line 1755
- **Cause:** `hud_project_aim()` returns `sy` in GL bottom-up coordinates
  (`(ndc_y*0.5+0.5)*window_height`), while `hud_custom_crosshair_draw()` treats
  its Y argument as top-down and flips it again inside `hud_target_fill`
  (`window_height - y0`). The centered branch hides it because `H/2` is
  symmetric; only free-aim aim projection is affected.
- **Impact:** with `free_aim` + custom crosshair, aiming above the screen center
  draws the crosshair (and T-style orientation) below the true aim point.
- **Fix:** pass `window_height - sy` in the free-aim custom-crosshair call.

### 7. Chat history wrapping ignores HUD scale
- **File:** `src/hud.c` (history prev/next handlers, lines ~5536 and ~5556)
- **Cause:** rendering and click hit-testing use
  `window_width - (11 + 16) * hud_game_scale()`, but history navigation still
  wraps with the unscaled width:
  ```c
  float avail_w = (float)settings.window_width - 11.0F - 16.0F;
  ```
- **Impact:** at any `hud_scale != 100`, Up/Down history and row cursor movement
  jump to wrong offsets/wrap at the wrong column.
- **Fix:** use one shared `hud_chat_avail_w()` helper everywhere.

### 8. Block-palette touch exclusion does not apply HUD scale
- **Files:** `src/window.c` (`window_aim_zone`, lines 1324–1332) vs
  `src/hud.c` (`palette_cell` / `palette_size`, lines 163–166)
- **Cause:** `hud.c` scales `palette_cell()` by `g_hud_game_scale`; `window.c`
  computes the exclusion rectangle with the unscaled
  `window_height * 0.024F * 8.0F`.
- **Impact:** on touch devices at non-100% HUD scale, part of the drawn palette
  aims the camera instead of selecting colours, or a dead zone outside the
  palette blocks aiming.
- **Fix:** mirror the same clamped HUD scale in `window_aim_zone` (or share a
  geometry helper).

### 9. Scoreboard is pushed off-screen at high HUD scale
- **File:** `src/hud.c` (scoreboard anchors, lines ~3160–3163)
- **Cause:** `scalef` passed into `hud_ingame_render` now already includes
  `g_hud_game_scale`, so `scoreboard_top = 450 * scalef`. In a 600 px window at
  200% scale that is 900 px > window height; panel widths and row heights stay
  fixed pixel sizes.
- **Impact:** scoreboard is partially or completely off-screen at large HUD
  scales.
- **Fix:** anchor the scoreboard with `window_height / 600.0F` (fixed size UI),
  ignoring HUD scale.

### 10. Demo scrub bar drawing and touch hit-testing disagree at HUD scale
- **File:** `src/hud.c` line ~4442 vs `hud_ingame_touch` line ~5678
- **Cause:** `demo_playback_render_overlay(scalef)` receives the HUD-scaled
  `scalef`, while touch handling rebuilds
  `scalef = settings.window_height / 600.0f`.
- **Impact:** at non-100% HUD scale, the drawn timeline and play/pause/scrub hit
  regions are offset or unreachable on mobile replay.
- **Fix:** draw the demo overlay with the unscaled `window_height / 600.0F`
  scale (matching the touch handler).

### 11. Dust storm leaves face culling disabled for the rest of the frame
- **File:** `src/duststorm.c` (`duststorm_render` haze pass, line ~753)
- **Cause:** the haze pass calls `glDisable(GL_CULL_FACE)` and never saves or
  restores it (`snowstorm_render` does save/restore `cull_was`).
- **Impact:** every later pass in the frame (tracers, grenades, bloodmarks,
  objective models) and subsequent frames run with culling off, causing extra
  overdraw and visible reversed/back-face artifacts.
- **Fix:** save `cull_was` before the haze pass and restore it at the end.

### 12. Lightning bolt writes depth and clobbers blend state
- **File:** `src/sky.c` (`lightning_render_3d`, lines 233–260)
- **Cause:** the additive pass disables `GL_DEPTH_TEST` but not depth writes,
  and unconditionally resets blend to
  `glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA)` instead of restoring the
  previous factors.
- **Impact:** bolt cubes write depth into the depth buffer and can depth-reject
  later transparent effects; subsequent alpha passes inherit the wrong blend
  state.
- **Fix:** save/restore `GL_DEPTH_WRITEMASK`, caller blend factors (RGB and
  alpha), and set `glDepthMask(GL_FALSE)` during the bolt draw.

### 13. Aim trainer loses saved ammunition/reload state
- **File:** `src/aimtrainer.c` (`saved_view`, `aimtrainer_start`,
  `aimtrainer_stop`, lines 25–33, 147, 168–182)
- **Cause:** `weapon_set(false)` overwrites `local_player_ammo`,
  `local_player_ammo_reserved` and `weapon_reload_inprogress`, and
  `saved_view` never captures or restores those (nor `weapon_reload_start` /
  `weapon_last_shot`).
- **Impact:** leaving the aim trainer leaves the saved player with the trainer
  rifle's magazine/reload state instead of their previous state.
- **Fix:** save/restore ammo, reserved ammo, reload flag and reload/shot timers.

### 14. Weather storm particles survive leaving a world or replacing the map
- **Files:** `src/duststorm.c`, `src/snowstorm.c`, `src/network.c`
  (`read_PacketMapStart` ~line 828, `network_disconnect` ~line 2171)
- **Cause:** the static motes/vortices/flakes/timers are only cleared in
  `*_deinit()` at process exit; map start and disconnect do not reset them.
- **Impact:** old dust devils/motes/snow survive into the next map or after
  leaving to the menu and resume on the next world; active vortices re-sample
  terrain height on the new map and visibly migrate.
- **Fix:** add `duststorm_reset()` / `snowstorm_reset()` and call them from
  `read_PacketMapStart()`, `network_disconnect()`, and connection resets.

### 15. Storm simulation runs while disabled and during map loading
- **File:** `src/main.c` lines ~2990–2991; `src/duststorm.c`
  (`duststorm_update`); `src/snowstorm.c` (`snowstorm_update`)
- **Cause:** both update functions are called unconditionally whenever the world
  renders, including during `network_map_transfer` / awaiting-sky, and even when
  the storm settings are off. Gust timers also keep logging "Dust storm: a
  strong gust rises" while the dust storm is disabled.
- **Impact:** needless full-array scans (5000 / 10000 motes + vortex arrays) and
  `map_height_at()` rlock queries every physics step; particles can spawn
  against the old map during loading.
- **Fix:** gate the updates on `weather_world_ready`, and early-out when the
  storm setting is off (clearing leftover particles once via `*_reset()`).

### 16. Storm ambience sources leak on sound shutdown
- **File:** `src/sound.c` (`sound_deinit`, lines 806–827 and source vars ~313/~387)
- **Cause:** shutdown deletes `rain_source` but never `snow_source` /
  `dust_source`, and never resets `snow_playing`/`dust_playing`/fade/gain state.
- **Impact:** OpenAL source leak on shutdown, and stale "playing" flags would
  block new ambience sources if audio is reinitialized.
- **Fix:** stop/delete both sources and zero playing/fade/gain state alongside
  the rain cleanup.

### 17. `localserver_stop()` can skip SIGKILL and reaping on EINTR
- **File:** `src/localserver.c` (`localserver_stop`, lines ~335–344)
- **Cause:** the poll loop breaks on any `r != 0`, including `waitpid()`
  returning `-1` with `errno == EINTR`. Then `if(r == 0)` is false, so no
  SIGKILL/reap happens, and `ls_pid` is cleared.
- **Impact:** the embedded local server can be left running or zombie, and a
  later start may collide with its port.
- **Fix:** break only on `r == ls_pid` or non-EINTR error; escalate unless
  reaped.

### 18. Turret shell-drop sounds reference missing assets
- **File:** `src/smoke_ext_turrets.c` lines 201–202
- **Paths:** `wav/misc/ShellDrop1.wav`, `wav/misc/ShellDrop2.wav`
- **Cause:** the asset reorganisation changed the paths to `wav/misc/`, but
  neither file exists in `resources/`, `resources.override/` or
  `bsresources.zip`. Build logs already showed:
  `WARN sound.c: ... Could not load sound wav/misc/ShellDrop*.wav`.
- **Impact:** turret shells drop silently (and log warnings at load).
- **Fix:** add `ShellDrop1.wav` / `ShellDrop2.wav` under `resources/wav/misc/`
  (or point at a packaged sound).

---

## Low severity / watch items

### 19. Weather sound `active` flags are set even when start fails
- **Files:** `src/main.c` lines ~3002–3016, `src/sound.c` lines 320, 394
- **Cause:** `sound_snow_start()` / `sound_dust_start()` return early when sound
  is disabled, the buffer is missing, or OpenAL allocation/play fails, yet
  `main.c` still sets `weather_*_sound_active = 1`.
- **Impact:** if sound is later enabled or a transient allocation succeeds, the
  loop never retries until the weather setting or world changes.
- **Fix:** return a bool from the start functions and only set the active flag on
  success.

### 20. Off-screen remote spade actions are skipped
- **File:** `src/player.c` lines ~1159–1163
- **Cause:** the new early `continue` for remote players outside the frustum or
  render distance skips the whole per-player block, including remote spade
  hitscan/prediction/effects.
- **Impact:** remote players digging off-screen no longer produce local
  prediction/effects; confirm this is acceptable and not a desync source.
- **Fix (if undesired):** keep the cheap visibility gate for rendering only, not
  for the spade action block.

---

## Files touched by the fixes currently in the working tree

- `src/window.c` — gamepad axis assignments, HUD-scaled palette exclusion
- `src/cameracontroller.c` — edit-mode block tool exemption, include
- `src/updater.c` — macOS helper parent PID
- `src/httpclient.c` — partial TLS read preservation
- `src/localserver.c` — EINTR-safe child reap
- `src/hud.c` — chat width helper, crosshair Y flip, scoreboard anchor, demo
  overlay scale, offline local map player init
- `src/aimtrainer.c` — ammo/reload save & restore
- `src/duststorm.c/.h` — reset function, disabled early-out, cull restore
- `src/snowstorm.c/.h` — reset function, disabled early-out
- `src/main.c` — gate storm updates on `weather_world_ready`
- `src/network.c` — storm resets on map start / disconnect / connect
- `src/sound.c` — snow/dust source cleanup in `sound_deinit`
- `src/sky.c` — lightning depth-mask and blend restoration
- `resources/wav/misc/ShellDrop1.wav`, `ShellDrop2.wav` — added missing assets
