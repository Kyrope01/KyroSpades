# AI / contributor workflow

Rules for making safe changes in KyroSpades, especially with AI agents.

## Before editing

1. Read `docs/ARCHITECTURE.md`.
2. Inspect the target file and nearby tests. Search for the function name in
   tests — many tests compile extracted source text or check source strings.
3. Identify whether the change touches:
   - packet parsing / network lifecycle;
   - map/player state;
   - rendering GL state;
   - config persistence / menu UI;
   - demo recording/playback.
4. Run a targeted test or build before starting if the workspace may have
   unrelated uncommitted work.

## Invariants to preserve

- **Do not break packet bounds validation.** Every handler validates payload
  length before reading fields.
- **Coordinates:** use `src/coords.h` conventions; convert wire <-> world at
  boundaries, never by ad-hoc axis swaps.
- **Lifecycle:** new state needs connect/disconnect/map-start/demo/shutdown
  handling. Search for the existing reset helpers.
- **GL state:** restore blend (RGB + alpha), cull, depth, texture/program/active
  unit you changed.
- **Edit Mode:** z 63 never changes; z 62 is editable only in edit mode; no
  falling while any player edits.
- **Protocol extension negotiation** happens only in `read_PacketExtInfo()`.
  Never negotiate per map start.

## Assets and weather/audio invariants

- `resources/wav` and `resources/kv6` are category-based (`player/`,
  `weapons/`, `misc/`, `weather/` for wav; `player/`, `weapons/`, `misc/` for
  kv6). `resources.override` and `bsresources.zip` use the same layout.
- When moving an asset, update: `src/model.c`, `src/sound.c`, `src/skins.c`,
  override/archive layout, `src/CMakeLists.txt` dependency paths, and the
  asset-path assertions in `tests/`.
- Weather ambience/lightning must only run when the world is actually being
  rendered (`network_map_transfer == 0`, not awaiting sky, and/or active
  world). Stop/fade ambience loops when entering loading screens or menus.
- Lightning requires clouds (`sky_clouds` + cloud coverage) and active weather;
  it emits via `lighting_submit_point()` and `lighting_sunlight_scale()`.
- New weather visuals should respect `settings.rain_snow_3d` and the
  near-player/performance caps in the storm modules.

## Working style

- Make the smallest change that fixes the behavior. Do not combine unrelated
  refactors with bug fixes.
- Prefer helper functions over huge inline blocks.
- Do not add new global variables unless they are necessary and documented.
- Keep function signatures stable if tests extract and stub them; otherwise
  update the tests in the same change.
- If moving code out of `network.c`, `player.c`, `hud.c`, `main.c`,
  `config.c`, `smoke_ext.c`, or `td_server.c`, run the full test suite: some
  tests slice production files by string markers and will fail until updated.

## Adding a network extension (checklist)

1. Create `src/<name>.h/.c` with own state + reset functions.
2. Add `#include` in `network.c`; reset it in every relevant connection
   lifecycle path (ENet connect/disconnect, room connect/disconnect, service
   disconnect, demo close if applicable).
3. Negotiate in `read_PacketExtInfo()` (server offered version >= implemented
   version, include in reply only when implemented/available).
4. Register packet ID in `network_init()` and dispatch with full length checks.
5. Add protocol tests under `tests/` using byte arrays and stubs.

## Adding a setting (checklist)

1. Add field to `RENDER_OPTIONS` in `config.h` and default in `config.c`.
2. Save/load in `config_save`/`config_load` + import compatibility if needed.
3. Add menu descriptor in `config.c` and ensure settings UI picks it up.
4. Update `resources/config.ini` if it is a fresh-install default.
5. Add/extend tests that check load/save/default/UI wiring.

## Testing and verification

Minimum before saying a change is done:

```sh
make -C build -j8
for t in tests/*.py; do timeout 60 python3 "$t" || echo FAIL "$t"; done
```

If you touched a source-scraped file, verify the relevant tests still find the
symbols they expect, or update them to test behavior instead.

## Common pitfalls

- Tests without real GL/ENet compile stubs; a C file that compiles in the app
  can still fail a harness because it uses a new symbol. Update harness stubs
  in the same change.
- Do not use `source.index(...)`-based tests as behavioral proof.
- `settings` is read by many modules; defaults applied in one path may not
  apply to presets or fresh config files.
- `network_map_transfer` gates rendering/loading; clear it on every disconnect
  or playback-close path.
- Threads: ping, news fetch, update worker, chunk workers, audio; never free
  state they can still touch; join them at shutdown.
- Do not launch the game binary for playtesting without asking the user; build
  and tests are the normal verification path.

## Completion report

State clearly:
- what changed;
- what commands ran (build + tests);
- what was not run (e.g. manual gameplay);
- any known risk or follow-up.
