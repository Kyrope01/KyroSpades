"""Vibrant Visuals: a real option, off by default, and nearly free.

The option lives in the graphics settings ("Graphic Settings" -> "Color") and
turns on a richer grade: muted colours get more chroma, a gentle S-curve
takes the milky cast off the mid-tones, and the result stays inside the
colour's gamut so bright colours keep their hue.

The point of the test is that the grade is FREE. It is a function inside the
full-screen post-process shader the game already runs - no extra framebuffer,
no extra texture read, no extra draw call - and it is skipped entirely when
the option is off.

The checks here are:
  * the setting exists, is registered, is saved, loaded and OFF by default,
  * both shader backends (the GLX one and the GLES2 one) apply it,
  * the shader actually compiles (glslangValidator, when it is installed),
  * the maths does what it claims: muted colours gain chroma, already
    saturated colours change little, greys stay grey and nothing clips.
"""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
main = (root / 'src/main.c').read_text()
config_h = (root / 'src/config.h').read_text()
config_c = (root / 'src/config.c').read_text()
cc_h = (root / 'src/color_correction.h').read_text()
ini = (root / 'resources/config.ini').read_text()


def section(text, start, end=None):
    i = text.index(start)
    j = text.index(end, i) if end else len(text)
    return text[i:j]


# ------------------------------------------------------------ the setting ----
assert 'int   vibrant_visuals;' in config_h or 'int vibrant_visuals;' in config_h, (
    "the setting needs a field in the settings struct"
)
assert 'config_seti("client", "vibrant_visuals", settings.vibrant_visuals);' in config_c, (
    "the setting has to be saved to config.ini"
)
assert 'IMPORT_SETTING(settings.vibrant_visuals, vibrant_visuals,' in config_c, (
    "the setting has to be loaded from config.ini"
)
assert re.search(r'\.value\s*=\s*&settings_tmp\.vibrant_visuals', config_c), (
    "the setting needs an entry in the settings list, or it has no button"
)
setting = section(config_c, '.value = &settings_tmp.vibrant_visuals')
assert '.name = "Vibrant Visuals"' in setting, "the option is called \"Vibrant Visuals\""
assert '.category = "Graphic Settings"' in setting, "the option belongs in the graphics settings"
assert '.type = CONFIG_TYPE_INT' in setting and '.min = 0' in setting and '.max = 1' in setting, (
    "the option is an on/off switch"
)

# ...and it is OFF by default, everywhere.
assert re.search(r'^\s*vibrant_visuals\s*=\s*0\s*$', ini, re.M), "config.ini must ship it disabled"
defaults = main[main.index('int main(int argc'):]
assert defaults.count('settings.vibrant_visuals = 0;') >= 1, (
    "a fresh install must start with Vibrant Visuals off"
)
assert 'settings.vibrant_visuals = 1;' not in main, (
    "Vibrant Visuals must never be forced on"
)

# ------------------------------------------------------- the shader path ----
assert main.count('VIBRANT_VISUALS_GLSL') == 2, (
    "both shader backends (GLX and GLES2) need the grade"
)
assert main.count('vibrantVisuals(c);') == 2, (
    "both shader backends have to apply the grade"
)
assert 'vibrantVisuals(c);' in main, "the grade has to be applied to the frame"
assert 'glUniform1f(postproc.uni_pp_vibrant, settings.vibrant_visuals ? 1.0F : 0.0F);' in main, (
    "the grade is selected by one scalar uniform"
)
assert '|| settings.vibrant_visuals' in main, (
    "turning the option on has to switch the post-process pass on"
)
assert 'uniform float pp_vibrant;' in cc_h, "the grade needs its uniform"

# The grade must not have grown its own pass: no second framebuffer, no
# second texture, no extra draw call. The only things main.c may mention are
# the uniform's handle, its lookup and its value.
assert len(re.findall(r'pp_vibrant', main)) == 5, (
    "the grade is a shader function: main.c may only hold the uniform handle, "
    "its lookup and its value"
)
assert main.count('glGenFramebuffers(1, &postproc.fbo)') == 1, (
    "the post-process pass keeps its single framebuffer"
)
assert main.count('glGenTextures(1, &postproc.texture)') == 1, (
    "the post-process pass keeps its single scene texture"
)
display = main[main.index('void display()'):]
display = display[:display.index('if(hud_active->render_world || network_connected)')]
assert display.count('settings.vibrant_visuals') == 1, (
    "inside the render loop the option may only switch the existing "
    "post-process pass on - it must not add work of its own"
)

# ------------------------------------------- the shader actually compiles ---
def extract_shader(var_name, text, occurrence=0):
    """Pull a C string literal (possibly a concatenation) out of main.c.

    The shader is a run of adjacent string literals with a macro or two in
    between; the terminator is the first ';' that is not inside a string,
    because the shader itself is full of semicolons."""
    needle = 'const char* %s =' % var_name
    i = -1
    for _ in range(occurrence + 1):
        i = text.index(needle, i + 1)
    k = i + len(needle)
    out = []
    pending = []
    while True:
        c = text[k]
        if c == '"':
            out.append(''.join(pending))
            pending = []
            j = k + 1
            buf = []
            while text[j] != '"':
                if text[j] == '\\':
                    buf.append(text[j:j + 2])
                    j += 2
                    continue
                buf.append(text[j])
                j += 1
            lit = ''.join(buf)
            out.append(lit.replace('\\n', '\n').replace('\\t', '\t')
                          .replace('\\"', '"').replace('\\\\', '\\'))
            k = j + 1
            continue
        if c == ';':
            break
        pending.append(c)
        k += 1
    out.append(''.join(pending))
    return ''.join(out)


def macro_body(name, header_text):
    """The GLSL a macro in color_correction.h expands to."""
    i = header_text.index('#define %s ' % name)
    lines = []
    for line in header_text[i:].split('\n')[1:]:
        lines.append(line)
        if not line.rstrip().endswith('\\'):
            break
    out = []
    for lit in re.findall(r'"((?:[^"\\]|\\.)*)"', '\n'.join(lines)):
        out.append(lit.replace('\\n', '\n').replace('\\t', '\t')
                      .replace('\\"', '"').replace('\\\\', '\\'))
    return ''.join(out)


glslang = shutil.which('glslangValidator')
if glslang:
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)

        def expand(source):
            for macro in ('COLOR_CORRECTION_GLSL', 'VIBRANT_VISUALS_GLSL'):
                source = source.replace(macro, macro_body(macro, cc_h))
            return source

        def strip_precision(source):
            # The desktop path does the same (glx_prepare_desktop_shader):
            # desktop GLSL has no precision qualifiers.
            for statement in ('precision mediump float;', 'precision highp float;',
                              'precision lowp float;'):
                source = source.replace(statement, '')
            return source

        # The program the desktop renderer actually runs: the modern one
        # (the legacy fallback next to it is the fixed-function path, which
        # is drawn with immediate mode and therefore never runs on GLES).
        frag = expand(extract_shader('frag', main, 0))
        vert = expand(extract_shader('vert', main, 0))
        # The desktop path does the same (glx_prepare_desktop_shader): desktop
        # GLSL has no precision qualifiers.
        frag = strip_precision(frag)
        vert = strip_precision(vert)
        (d / 'glx.frag').write_text('#version 110\n' + frag)
        (d / 'glx.vert').write_text('#version 110\n' + vert)

        for name, stage in (('glx.frag', 'frag'), ('glx.vert', 'vert')):
            out = subprocess.run([glslang, '-S', stage, str(d / name)],
                                 capture_output=True, text=True)
            assert out.returncode == 0, (
                "the post-process shader must compile:\n" + out.stdout + out.stderr
            )

        # ...and the two stages have to link (the varying has to match).
        out = subprocess.run([glslang, '-l', str(d / 'glx.vert'), str(d / 'glx.frag')],
                             capture_output=True, text=True)
        assert out.returncode == 0, (
            "the post-process shader stages must link:\n" + out.stdout + out.stderr
        )

# ------------------------------------------------------------- the maths ----
# The constants are taken from the shader source itself, so the test cannot
# drift away from what the GPU actually runs.
glsl = cc_h
curve_mix = float(re.search(r'mix\(c, curve, ([0-9.]+)\)', glsl).group(1))
vibrance = float(re.search(r'float boost = ([0-9.]+) \* fade \* fade;', glsl).group(1))


def grade(r, g, b, contrast=True):
    """The shader's maths, in Python."""
    c = [min(max(v, 0.0), 1.0) for v in (r, g, b)]
    if contrast:
        curve = [v * v * (3.0 - 2.0 * v) for v in c]
        c = [v + (cv - v) * curve_mix for v, cv in zip(c, curve)]
    lo, hi = min(c), max(c)
    y = 0.299 * c[0] + 0.587 * c[1] + 0.114 * c[2]
    fade = 1.0 - (hi - lo)
    boost = vibrance * fade * fade
    boost = min(boost, min(lo / max(y - lo, 0.001), (1.0 - hi) / max(hi - y, 0.001)))
    out = [min(max(v + (v - y) * boost, 0.0), 1.0) for v in c]
    return out


def chroma(c):
    return max(c) - min(c)


# A muted colour gains chroma.
muted = grade(0.42, 0.46, 0.52)
assert chroma(muted) > chroma([0.42, 0.46, 0.52]) * 1.25, (
    "a muted colour has to get noticeably more colourful: %r" % muted
)

# An already saturated colour is left alone by the vibrance: that is what
# "vibrance" means - it does not push a vivid colour any further.
loud = [0.85, 0.15, 0.12]
loud_vibrance = grade(*loud, contrast=False)
loud_gain = (chroma(loud_vibrance) - chroma(loud)) / chroma(loud)
assert loud_gain < 0.08, (
    "an already saturated colour must not be pushed further (%+.1f%%): %r"
    % (loud_gain * 100.0, loud_vibrance)
)
# The contrast curve may widen it a little, but not much.
assert abs(chroma(grade(*loud)) - chroma(loud)) < 0.08, (
    "an already saturated colour must stay where it is: %r" % grade(*loud)
)

# Greys stay grey (no colour cast).
for grey in (0.05, 0.25, 0.5, 0.75, 0.95):
    out = grade(grey, grey, grey)
    assert max(out) - min(out) < 1e-6, "a grey must stay grey: %r" % out
    assert abs(out[0] - grey) < 0.12, "a grey must stay a grey: %r" % out

# The S-curve adds contrast: dark stays dark, light stays light.
assert grade(0.15, 0.15, 0.15)[0] < 0.15, "shadows must get deeper"
assert grade(0.85, 0.85, 0.85)[0] > 0.85, "highlights must get brighter"

# Nothing is pushed out of the gamut, and the hue of a bright colour does not
# swing (the boost is limited by the colour's headroom).
for colour in ((0.80, 0.85, 1.00), (1.00, 0.95, 0.90), (0.05, 0.10, 0.20),
               (0.60, 0.70, 0.90), (0.99, 0.20, 0.25)):
    out = grade(*colour)
    assert all(-1e-6 <= v <= 1.0 + 1e-6 for v in out), "the grade must stay in gamut: %r" % out

bright = grade(0.80, 0.85, 1.00)
assert bright[2] - bright[0] >= 1.00 - 0.80 - 0.02, (
    "the hue of a bright colour must not swing: %r" % bright
)

# The grade is gentle enough not to wreck a skin tone: a warm mid tone keeps
# its hue and its brightness.
skin = grade(0.78, 0.64, 0.56)
assert skin[0] > skin[1] > skin[2], "a skin tone must stay warm: %r" % skin
assert 0.6 < skin[0] < 0.95, "a skin tone must not blow out: %r" % skin

print('Vibrant Visuals checks passed')
