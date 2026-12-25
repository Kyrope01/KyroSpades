"""The GLES2 (iOS/Android) build must keep compiling.

Ninja stops at the first failing object, so a GLES-only break in main.c hid
every file after it: that is exactly how 'GL_READ_FRAMEBUFFER undeclared'
reached CI while the desktop build stayed green. This syntax-checks every
source file with the mobile defines against the real GLES2 headers, so a
desktop-only GL token (GL_READ_FRAMEBUFFER, GL_DRAW_FRAMEBUFFER, ...) fails
here instead of on the runners.

Skips with a notice when the GLES2 headers are not installed locally.
Run: python3 tests/mobile_gles_compile_test.py
"""
import shutil
import subprocess
from pathlib import Path

root = Path(__file__).resolve().parents[1]

if not Path('/usr/include/GLES2/gl2.h').exists():
    print('GLES2 headers absent; mobile compile check skipped')
    raise SystemExit(0)

sdl = ''
if shutil.which('pkg-config'):
    sdl = subprocess.run(['pkg-config', '--cflags', 'sdl2'],
                         capture_output=True, text=True).stdout.strip()

# the defines the Android and iOS jobs compile with (minus the NDK/SDK paths)
flags = ['-DDR_WAV_IMPLEMENTATION', '-DNO_FFMPEG', '-DOPENGL_ES', '-DUSE_SDL',
         '-DUSE_SOUND', '-DUSE_TOUCH', '-DUSE_ANDROID_FILE', '-DANDROID',
         '-DNDEBUG', '-DLOG_USE_COLOR', '-DKYROSPADES_MAJOR=0',
         '-DKYROSPADES_MINOR=1', '-DKYROSPADES_PATCH=5',
         '-DKYROSPADES_VERSION="v0.1.5"', '-DGIT_COMMIT_HASH="test"',
         # the build identity the updater compares the release against
         '-DKYROSPADES_COMMIT_SHA="test"', '-DKYROSPADES_COMMIT_TIME=0',
         '-DKYROSPADES_BUILD_TIME=0',
         '-I' + str(root / 'build/_deps/cglm-src/include'),
         '-I' + str(root / 'deps/libvxl'),
         '-I' + str(root / 'deps/ngmap'),
         # the TLS library the HTTP client and the updater use
         '-I' + str(root / 'deps/mbedtls/include'),
         '-std=gnu99', '-fsyntax-only']
if sdl:
    flags += sdl.split()

sources = sorted(root.glob('src/*.c')) + sorted(root.glob('src/lodepng/*.c'))
checked = skipped = 0
failures = []

for f in sources:
    r = subprocess.run(['gcc', *flags, str(f)], capture_output=True, text=True)
    err = [l for l in r.stderr.splitlines() if 'error:' in l]
    # jni.h comes from the Android NDK, absent on a dev machine: those files
    # compile fine on the runners
    real = [l for l in err if 'jni.h' not in l]
    if err and not real:
        skipped += 1
        continue
    checked += 1
    failures += [f'{f.name}: {l.strip()}' for l in real]

print(f'{checked} sources syntax-checked for GLES2 ({skipped} skipped: need NDK jni.h)')
for f in failures:
    print('  ' + f)
if failures:
    raise SystemExit('GLES2 compile check failed')

# the regression that started this: no GLES3-only framebuffer token may survive
# preprocessing with OPENGL_ES defined — that is exactly what the runners do.
# (A token inside a guarded-out branch disappears here; an unguarded use does not.)
for name in ('main.c', 'postprocess.c', 'shadow.c', 'glx.c', 'recorder.c'):
    p = root / 'src' / name
    pp = subprocess.run(['gcc', '-E', *flags, str(p)], capture_output=True, text=True).stdout
    for token in ('GL_READ_FRAMEBUFFER', 'GL_DRAW_FRAMEBUFFER',
                  'GL_READ_FRAMEBUFFER_BINDING', 'GL_DRAW_FRAMEBUFFER_BINDING'):
        assert token not in pp, f'{name} uses {token} in the GLES build'

print('mobile_gles_compile_test: GLES2 tree compiles, framebuffer tokens guarded')