"""Dust Storm weather setting and renderer integration checks (no GPU)."""
from pathlib import Path

root = Path(__file__).resolve().parents[1]
config = (root / 'src/config.c').read_text()
config_h = (root / 'src/config.h').read_text()
main = (root / 'src/main.c').read_text()
dust = (root / 'src/duststorm.c').read_text()
cmake = (root / 'src/CMakeLists.txt').read_text()

# Setting persistence + Weather category entry.
assert 'int dust_storm;' in config_h
assert 'config_seti("client", "dust_storm", settings.dust_storm);' in config
assert 'IMPORT_SETTING(settings.dust_storm, dust_storm, atoi(value) ? 1 : 0);' in config
start = config.index('&settings_tmp.dust_storm')
entry = config[start:start + 500]
assert '.name = "Dust storm"' in entry
assert '.category = "Weather"' in entry
assert '.min = 0' in entry and '.max = 1' in entry

# Update/render wiring and module inclusion.
assert 'duststorm.c' in cmake
assert '#include "duststorm.h"' in main
assert 'duststorm_update(step);' in main
assert 'duststorm_render();' in main
assert 'duststorm_deinit();' in main
assert main.index('particle_render();') < main.index('duststorm_render();')

# The effect is off by default, capped, and gated on the setting.
assert 'settings.dust_storm' in dust
assert '#define DUST_MOTE_MAX' in dust
assert '#define DUST_VORTEX_MAX' in dust
assert '#define DUST_VORTEX_MOTE_MAX' in dust
assert 'spawn_vortex(' in dust and 'spawn_vortex_mote(' in dust
assert 'map_height_at(' in dust
assert 'if(q->age >= q->life)' in dust
assert 'duststorm_update(float dt)' in dust
assert 'duststorm_render(void)' in dust
print('Dust Storm weather integration checks passed')
