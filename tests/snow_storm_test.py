"""Snow Storm weather setting and renderer integration checks (no GPU)."""
from pathlib import Path

root = Path(__file__).resolve().parents[1]
config = (root / 'src/config.c').read_text()
config_h = (root / 'src/config.h').read_text()
main = (root / 'src/main.c').read_text()
snow = (root / 'src/snowstorm.c').read_text()
cmake = (root / 'src/CMakeLists.txt').read_text()

assert 'int snow_storm;' in config_h
assert 'config_seti("client", "snow_storm", settings.snow_storm);' in config
assert 'IMPORT_SETTING(settings.snow_storm, snow_storm, atoi(value) ? 1 : 0);' in config
start = config.index('&settings_tmp.snow_storm')
entry = config[start:start + 500]
assert '.name = "Snow storm"' in entry and '.category = "Weather"' in entry
assert 'snowstorm.c' in cmake
assert '#include "snowstorm.h"' in main
assert 'snowstorm_update(step);' in main and 'snowstorm_render();' in main
assert main.index('duststorm_render();') < main.index('snowstorm_render();')
assert '#define SNOWSTORM_MAX' in snow
assert 'snow_rand_range(14.0F, 30.0F)' in snow  # fast steep fall
assert 'almost horizontal' in snow or 'snow_rand_range(1.8F, 5.0F)' in snow
assert 'snow_ground_update' in snow
print('Snow Storm weather integration checks passed')
