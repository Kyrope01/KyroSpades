# Refactor backlog (safe, incremental)

Goal: make files small enough for agents to load and edit confidently without
breaking the game. Do not do all of this at once; each step should compile and
pass all tests before committing.

## Guiding rules

- Split by responsibility, not by line count.
- Keep public APIs narrow and documented.
- Move one coherent feature per commit; update tests alongside.
- Delete or replace source-substring assertions with behavior tests when the
  moved symbol is no longer in the old file.
- Avoid introducing new global state; move existing state behind accessors.

## Priority 1: documentation and boundaries (safe now)

- `docs/ARCHITECTURE.md`, `docs/AI_WORKFLOW.md`, `docs/TESTING.md`.
- `src/coords.h` canonical coordinate conversions.
- Add tests for pure helpers (`tests/coords_test.py`).

## Priority 2: session lifecycle

Current connection resets are duplicated across `network_disconnect`,
`network_service` disconnect handling, `network_connect`, room connect paths
and demo close.

Plan:
- Introduce a `web/network_session` reset helper listing every extension's
  reset hook.
- Have all connect/disconnect paths call it.
- Keep protocol negotiation state separate from per-map state.

Acceptance: no extension state leaks across connect / disconnect / room join.

## Priority 3: Tower Defence server

Split `src/td_server.c` (~12k lines) into files under `src/modes/td/`:
- `td_types.h` / `td_internal.h`: shared wire/store/player state structs.
- `td_wire.c`: encode/decode helpers only.
- `td_packets.c`: packet dispatch and validation.
- `td_players.c`: seats, spawn, respawn, purse, per-seat upgrades.
- `td_store.c`: store catalog/effects.
- `td_zombies.c`: steering/AI updates.
- `td_boss.c`: boss lifecycle and movement packets.
- `td_run.c`: server event loop and thread lifecycle.

Risk: many static globals and source-scraped tests. Start by extracting pure
wire helpers and store tables before moving stateful functions.

## Priority 4: HUD screens

Split `src/hud.c` (~9.5k lines) by screen with one header for shared HUD state:
- `hud_internal.h`
- `hud_serverlist.c` + news fetch
- `hud_settings.c`
- `hud_chat.c`
- `hud_demos.c`
- `hud_td.c`
- `hud_controls.c`
- `hud_ingame.c`

Risk: huge static state and tests asserting source lines. Move one screen at
a time.

## Priority 5: network handlers

Split `src/network.c` after introducing `network_internal.h`:
- `network_core.c` (host/connect/disconnect/event loop)
- `network_chat.c`
- `network_map.c`
- `network_players.c`
- `network_world.c`
- `network_ext.c` (ExtInfo negotiation + extension dispatch)

Keep packet IDs and structs in `network.h`. Move handlers only when their
tests no longer search text in `network.c`.

## Priority 6: player/rendering

Split `src/player.c` into physics, render, input/build, combat, ESP/edit-mode
helpers. Split `src/main.c` into app setup, render orchestrator and settings
presets.

## Priority 7: test cleanup

Replace source-string assertions with:
- compiled behavioral tests using real functions + stubs;
- packet byte-array tests for protocol;
- explicit lifecycle tests with fake connection state.

Keep a few build-wiring checks, but do not make comments or formatting part
of test contracts.
