# Testing guide

## Commands

```sh
# incrementally rebuild
make -C build -j8

# run every test
for t in tests/*.py; do timeout 60 python3 "$t" || echo FAIL "$t"; done
```

Tests are Python drivers that usually write a temporary C harness, compile it
with `cc`, and execute it. They avoid opening a window or connecting to a real
server.

## Test categories

- **Protocol/state tests**: byte-level parsing, extension negotiation, state
  machines (e.g. `teamplay_protocol_test.py`, `flashlight_protocol_test.py`,
  `edit_mode_test.py`, `pie_menu_ext_test.py`).
- **Source-wiring tests**: extract a function or assert an exact string in a
  production file (e.g. `flashlight_integration_test.py`, parts of
  `smoke_ext_test.py`). These are brittle: moving or rewording code can fail
  them without behavioral breakage.
- **Render shader tests**: check shader source strings/uniform wiring.
- **Audit regression tests**: small compiled regression harnesses.

## When a test fails

1. Determine whether behavior regressed or only a source-string assertion
   broke.
2. If code moved, update tests to extract from the new file or test behavior.
3. Do not weaken a test that caught a real bug; add a regression case instead.

## Useful targeted tests

- Build: `make -C build -j8`
- Protocol: `tests/teamplay_protocol_test.py`, `tests/edit_mode_test.py`,
  `tests/pie_menu_ext_test.py`, `tests/flashlight_protocol_test.py`
- Placement/map: `tests/block_placement_test.py`, `tests/map_cube_line_test.py`
- UI/config: `tests/ui_scale_test.py`, `tests/hud_settings_review_test.py`,
  `tests/sky_shader_test.py`
- Weather/audio: `tests/snow_storm_test.py`, `tests/dust_storm_test.py`,
  `tests/textured_blocks_fog_test.py`
- Aiming/damage/camera: `tests/aimtrainer_test.py`,
  `tests/damage_markers_test.py`, `tests/cameracontroller_audit_test.py`
- Asset layout/skins: `tests/default_rifle_hd_test.py`,
  `tests/legacy_mods_test.py`, `tests/weapon_skin_flip_tracer_test.py`,
  `tests/kv6_reload_audit_test.py`
- Coordinates: `tests/coords_test.py`

## Test-writing rules

- Prefer compiling real production functions against stubs over copying
  logic into the test.
- Check malformed/truncated packets and boundary coordinates.
- Keep tests deterministic; avoid network, wall clock, and GPU dependencies.
- Add a test for every bug fix when feasible.
