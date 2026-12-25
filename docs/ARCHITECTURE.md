# KyroSpades architecture guide

This is the entry point for anyone (human or AI) changing the game. It maps
the major subsystems and the contracts between them. Detailed historical
audits live in the other `docs/*-audit.md` files; this document is the current
working map.

## Build and run

- Source: `src/`, CMake target `client`, executable `build/KyroSpades/client`.
- Normal incremental build: `make -C build -j8`
- The game must be run from `build/KyroSpades/` so relative resources resolve.
- Tests are Python scripts in `tests/`. They mostly compile extracted C with
  fake platform stubs so logic can be tested without SDL/OpenGL/ENet.

## Main runtime flow

1. `main.c`
   - parses command line, loads config/resources, creates window/GL context;
   - owns the frame loop;
   - polls input, services network, runs fixed 60 Hz player physics and
     variable-rate effects, then calls `display()`.
2. `display()` / render path
   - updates camera and viewmodel;
   - renders sky, world chunks, water, entities/particles;
   - runs postprocessing and HUD/3D overlays;
   - draws HUD 2D elements last.
3. `hud.c`
   - active screen dispatch (`hud_serverlist`, `hud_ingame`, `hud_settings`,
     `hud_controls`, demos, replay, singleplayer, tower defence, etc.);
   - all MicroUI screens and input routing live here.
4. `network.c`
   - ENet/room transport, connection lifecycle, packet dispatch table;
   - packet handlers mutate game state and call extension modules.
5. `player.c`, `map.c`, `weapon.c`, `camera.c`, `cameracontroller.c`
   - player simulation/rendering, voxel world, shooting/reloading, camera.
6. Rendering support: `glx.c`, `chunk.c`, `lighting.c`, `water.c`, `model.c`,
   `texture.c`, `sky.c`, `shadow.c`, `postprocess.c`, `particle.c`.
   - `sky.c` owns weather-based cloud tinting and the 3D voxel lightning
     (cloud-to-ground and cloud-to-cloud arcs, point-light submission, bolt
     sound playback).
   - `particle.c` owns rain/snow particles and clustered rain puddles
     (billboards normally, voxel cubes under 3D Particles).
   - `font.c` rasterizes glyph atlases; UI text is pixel-aligned and sampled
     with nearest filtering so scaled menus stay sharp.
7. Optional modes/features: `td_server.c`, `td_horde.c`, `smoke_ext*.c`,
   `aimtrainer.c`, `duststorm.c`, `snowstorm.c`, `edit_mode.c`,
   `teamplay*.c`, `pie_menu*.c`, `flashlight_*.c`, `daytime_weather.c`.
   - `duststorm.c` and `snowstorm.c` include their own vortex/dust-devil /
     snow-devil systems and emit weather ambience via `sound.c`.
   - The custom crosshair renderer/editor lives in `hud.c` + `config.c`
     (persisted settings, preview overlay, and dynamic gap behavior).

## Coordinate systems

There are two coordinate frames. Do not swap axes inline in new code; use
`src/coords.h`.

- **Kyro world/render frame**: `x` east/west, `y` up, `z` north/south.
- **AoS protocol wire frame**: `x` east/west, `y` north/south, `z` down from
  the top of the map. Water/ground reference is `z = 63` (read-only in edit
  mode); `z = 62` is the top editable layer (`y = 1` in Kyro frame).

Player state in `players[]` is stored in the Kyro frame between physics ticks.
`player_move()` temporarily converts to wire coordinates
(`player_coordsystem_adjust1`) and converts back
(`player_coordsystem_adjust2`) before returning.

## Networking and extensions

- Base wire protocol: AoS 0.75/0.76, documented in `docs/networking.md`.
- `read_PacketExtInfo()` in `src/network.c` is the single extension
  negotiation point. New extensions must add:
  - an extension header (ID/version/state/API);
  - negotiation in `read_PacketExtInfo()` including reply advertising;
  - packet registration in `network_init()`;
  - connection/map/player lifecycle resets in `network.c`;
  - demo/seek handling if state affects playback;
  - tests under `tests/`.
- Known extension modules: `edit_mode.[ch]` (`0x36`), `teamplay.[ch]`
  (`0x30`), `pie_menu_ext.[ch]` (`0x31`), `flashlight_ext.[ch]` (`0x32`),
  `flashlight_glare.[ch]`, `daytime_weather.[ch]` (`0x33`),
  `player_outfit.[ch]`, `client_key.[ch]`, `vr_presence_ext.[ch]`,
  `smoke_ext.[ch]`.
- Packet handlers receive the payload **after** the top-level packet ID.
  They must validate length and bounds before casting/reading.
- Connection cleanup is manually repeated in several places in `network.c`
  today. When adding state, search every `*_reset_connection()` call site and
  both ENet and room connect/disconnect paths.

## World/map contracts

- Map dimensions are globals `map_size_x/y/z` (currently 512 x 64 x 512).
- `map_set/get/isair` are thread-safe probes; bulk readers use `_nolock` while
  holding `map_read_lock()`.
- Block changes update meshes/chunks and physics (`map_update_physics`).
- Falling blocks are worker-driven. Edit Mode suppresses falling while any
  player is editing.
- `map_cube_line()` is capped at 64 points for base callers;
  `map_cube_line_full()` is the Edit Mode path.

## Settings and UI

- `ui_scale` scales MicroUI menus/dialogs (100-200%, default 125%).
- `hud_scale` scales the in-game HUD and in-game chat independently (50-200%,
  default 100%). Loading-screen splash/progress use their own base scale so
  they never drift off-screen with HUD scale.
- Settings categories include `Weather` (weather modes plus the `Clouds`
  subcategory for sky cloud toggle/coverage) and `Custom Crosshair` (toggle
  off by default, live preview, editor controls, Reset/Randomize).

## Asset layout

- `resources/wav/` is grouped by purpose:
  - `player/`, `weapons/`, `misc/`, `weather/`
- `resources/kv6/` is grouped as:
  - `player/` (including `player/zombie/`), `weapons/`, `misc/`
- `resources.override/` mirrors the same structure; override weapons live in
  `resources.override/kv6/weapons/` and `resources.override/wav/weapons/`.
- `bsresources.zip` is extracted after `resources/` during the build and uses
  the same categorized layout. Add/update all three (`resources/`,
  `resources.override/`, `bsresources.zip`) together.
- Never place new root-level files directly in `wav/` or `kv6/`; add them to
  the matching category folder and update code paths plus `src/CMakeLists.txt`
  dependency lists.

## Rendering contracts

- `common.h` redirects `glColor*` through `glx_set_color4f()` for backend
  consistency. Use `glx.h` helpers rather than raw fixed-function calls in new
  code.
- Every module that changes GL state must restore it. Existing hotspots:
  blend factors (save RGB **and** alpha), cull, depth test/write, bound
  textures/programs, active texture unit.
- Core/GLES/programmable paths share shaders through strings in `glx.c`,
  `lighting.c`, `water.c`, `model.c`, `sky.c`; keep `#ifdef GLX_PROGRAMMABLE`,
  `OPENGL_CORE`, `OPENGL_ES` branches compiling.
- GPU resources created lazily need a matching deinit path if they are not
  owned by the GL context teardown.

## Lifecycle checklist for new state

Every cross-connection or per-map object needs a defined answer to:

1. On connect: is it initialized?
2. On disconnect/kick: is it freed, reset, and any thread joined?
3. On Map Start: what survives (e.g. negotiated extensions, config) and what
   resets?
4. On demo seek/playback close: is it rebuilt from packets or reset?
5. On shutdown: are GL threads/buffers/textures freed before context loss?

## High-risk / large files today

These are currently the main refactor targets; be conservative when editing:

- `src/td_server.c` — Tower Defence server, ~12k lines, many static globals.
- `src/hud.c` — all UI screens, ~9.5k lines, static screen state.
- `src/network.c` — lifecycle + packet dispatch, ~2.9k lines.
- `src/player.c` — physics + render + combat + ESP, ~3k lines.
- `src/config.c` — config schema, file I/O, migrations, UI descriptors.
- `src/main.c` — app loop, render orchestration, settings presets.

Several tests assert exact source substrings in these files, so moving code
out of them can break tests until the tests are updated. See
`docs/TESTING.md` and `docs/REFACTOR_BACKLOG.md`.

## Current style caveats

- Comments are long and narrative; code style is C99/gnu11 mixed with older
  ButterSpades conventions. Match surrounding style in a file.
- Much state is global. New modules should avoid adding new cross-module
  globals where a small getter/action API can be used instead.
- There are known stale comments in a few places; trust the code and tests
  over a comment when they disagree.
