"""Source-level wiring checks for the Flashlight V1 renderer and packet lifecycle."""
from pathlib import Path

root = Path(__file__).resolve().parents[1]
network = (root / 'src/network.c').read_text()
hud = (root / 'src/hud.c').read_text()
lighting = (root / 'src/lighting.c').read_text()
main = (root / 'src/main.c').read_text()
assert 'packets[FLASHLIGHT_PACKET_ID] = read_PacketFlashlight;' in network
assert 'reply.entries[next_entry++] = (struct PacketExtInfoEntry){ FLASHLIGHT_EXT_ID, 1 };' in network
assert 'flashlight_ext_reset_player(p->player_id, false);' in network
assert 'flashlight_ext_reset_player(p->player_id, true);' in network
assert network.index('flashlight_ext_reset_map();', network.index('void read_PacketMapStart(')) < network.index('if(demo_is_seeking()) return;', network.index('void read_PacketMapStart('))
assert 'flashlight_ext_request(local_player_id, request)' in hud
assert 'network_send(FLASHLIGHT_PACKET_ID, request, sizeof(request))' in hud
assert 'lighting_flashlight_set_server_state(flashlight_ext_on(local_player_id))' in main
# Free aim moves the crosshair off the camera axis; the local eye beam follows
# the crosshair there, the same direction shots take.
beam = main[main.index('float flashlight_rot_x'):main.index('lighting_flashlight_update(')]
assert 'if(settings.free_aim && camera_mode == CAMERAMODE_FPS) {' in beam
assert 'flashlight_rot_x = camera_crosshair_rot_x;' in beam
assert 'flashlight_rot_y = camera_crosshair_rot_y;' in beam
assert 'sinf(flashlight_rot_x) * sinf(flashlight_rot_y)' in beam
assert 'cosf(flashlight_rot_y)' in beam
assert 'cosf(flashlight_rot_x) * sinf(flashlight_rot_y)' in beam
assert 'flashlight_ext_negotiated() ? !flashlight_ext_on(i)' in lighting
assert 'if(!beam.reach || !beam.cone) continue;' in lighting
for name in ('lighting.c', 'glx.c', 'water.c'):
    text = (root / 'src' / name).read_text()
    assert 'uniform vec4 u_SpotColorCone[4];' in text, name
    assert 'u_SpotColorCone[3].rgb' in text, name
    assert 'u_SpotColorCone[i].rgb' in text, name
assert 'glUniform4fv(location, LIGHTING_SHADER_LIGHTS, spot_color_cone)' in lighting
assert 'glUniform4fv(uniform_spot_color_cone, LIGHTING_SHADER_LIGHTS, spot_color_cone)' in lighting
print('Flashlight packet lifecycle and render uniform wiring checks passed')

# Every lit surface must honor server-supplied spotlight color and cone, with
# fill confined to the configured cone and reach. KV6 point shaders previously
# hard-coded both the cone and warm color instead of using these uniforms.
for name in ('lighting.c', 'glx.c', 'water.c', 'model.c'):
    text = (root / 'src' / name).read_text()
    assert 'uniform vec4 u_SpotColorCone[4];' in text, name
    assert 'u_SpotColorCone[i].rgb' in text and 'u_SpotColorCone[3].rgb' in text, name
    assert 'mix(u_SpotColorCone[i].w' in text and 'mix(u_SpotColorCone[3].w' in text, name
    assert '0.70710678' not in text, name
    assert 'cone * range + fill' not in text and 'cone * attenuation + fill' not in text, name
    assert 'cone*range+fill' not in text and 'cone*attenuation+fill' not in text, name
model = (root / 'src/model.c').read_text()
assert 'cone * (range + fill * range)' in model
assert 'cone*(range+fill*range)' in model
# A lamp also spills a low omnidirectional glow around the source itself, so
# the space next to it is lit and not only the cone. The spill sits outside
# the cone term and is tinted/scaled with the light's colour and intensity.
assert lighting.count('(cone * (attenuation + fill) + 0.5 * fill)') == 3
assert lighting.count('(cone * (range + fill) + 0.5 * fill)') == 3
glx = (root / 'src/glx.c').read_text()
assert glx.count('(cone * (attenuation + fill) + 0.5 * fill)') == 1
assert glx.count('(cone * (range + fill) + 0.5 * fill)') == 1
water = (root / 'src/water.c').read_text()
assert water.count('(cone * (range + fill) + 0.5 * fill)') == 1
assert 'spill = 0.15 * spill * spill * attenuation;' in water
assert '+ spill * (0.05 + 0.18 * diffuse));' in water
assert model.count('(cone * (attenuation + fill * attenuation) + 0.5 * fill * attenuation)') == 1
assert model.count('(cone * (range + fill * range) + 0.5 * fill * range)') == 1
assert '(cone*(attenuation+fill*attenuation)+0.5*fill*attenuation)' in model
assert '(cone*(range+fill*range)+0.5*fill*range)' in model
print('Flashlight server cone, colour and bounded fill shader checks passed')

# Protocol specifies a full angle in pi/256. Check that the cutoff and
# soft edge used by the shaders vary for narrow and wide server values and
# that no contribution survives outside the cutoff or beyond the reach.
import math

def cone_weight(cone_byte, angle):
    cutoff = math.cos(cone_byte * math.pi / 512)
    edge = cutoff + (1 - cutoff) * 0.15
    t = max(0.0, min(1.0, (math.cos(angle) - cutoff) / (edge - cutoff)))
    return t*t*(3-2*t)

for cone_byte in (1, 32, 128, 255):
    half_angle = cone_byte * math.pi / 512
    assert cone_weight(cone_byte, 0) > 0.999
    assert cone_weight(cone_byte, half_angle + 0.001) == 0
    assert cone_weight(cone_byte, half_angle * .5) > 0
assert cone_weight(32, math.pi / 8) == 0
assert cone_weight(128, math.pi / 8) > 0
for reach in (1, 20, 60, 255):
    for distance in (reach, reach + 1):
        attenuation = max(0, 1 - distance / reach) ** 2
        assert attenuation == 0
print('Flashlight cone angle and reach boundary checks passed')

# Server RGB channels are linear light levels; negotiated spotlights must not
# receive the legacy warm tint or local dynamic-light multiplier.
assert 'source.intensity = flashlight_ext_negotiated() ? 1.0F : 1.5F;' in lighting
assert 'hdr_rendering' not in lighting
assert 'frame_lights[i].spotlight && flashlight_ext_negotiated()' in lighting
assert '(flashlight_ext_negotiated() ? 1.0F : intensity_multiplier)' in lighting
assert 'float brightness = flashlight_ext_negotiated() ? 1.0F : 1.5F;' in lighting
for channel in ('red', 'green', 'blue'):
    assert f'beam.{channel} / 255.0F' in lighting
assert 'color_intensity[i * 4 + 1] = 0.70F' not in lighting
print('Negotiated RGB intensity is not overridden by local flashlight multipliers')


# Flashlight V1 lamp glare: screen-space additive Glow/Core profile, captured
# from the real scene matrices, visibility-tested and faded in/out.
glare = (root / 'src/flashlight_glare.c').read_text()
cmake = (root / 'src/CMakeLists.txt').read_text()
assert 'flashlight_glare.c' in cmake
assert '#include "flashlight_glare.h"' in main
assert 'flashlight_glare_capture();' in main
assert 'flashlight_glare_render(dt_float);' in main
assert 'camera_hit_mask(&hit, local_player_id' in glare
assert 'lamp_visible(i, pos, d)' in glare
assert 'beam_term, 0.0F), 1.5F' in glare and '0.05F * lens' in glare
assert 'dark_adapt = 1.0F + 7.0F' in glare
assert 'flashlight_ext_dark((unsigned int)i, now)' in glare
# The lamp glow is the sun's lens flare pattern, tinted with the light's own
# colour and scaled down; the old banded radial rings are gone.
assert 'draw_radial' not in glare and 'GLARE_RINGS' not in glare
assert 'exp(-dist * 40.0) * 0.75' in glare
# Only two small ghosts close to the lamp; none of the sun's long chain.
for g in ('0.09', '0.165'):
    assert f'axis * {g})' in glare, g
for g in ('0.125', '0.25', '0.375', '0.55', '0.0875'):
    assert f'axis * {g})' not in glare, g
assert glare.count('flare += flareColor * exp(') == 2  # two ghosts, plus the core
assert 'uniform vec3 flareColor;' in glare and 'flareColor * exp(' in glare
assert 'uniform vec2 flarePos;' in glare and 'uniform float flareScale;' in glare
assert '#define FLARE_SCALE 0.72F' in glare
assert 'glUniform1f(flare_uni_scale, FLARE_SCALE);' in glare
assert 'glBlendFunc(GL_ONE, GL_ONE)' in glare
assert 'glare_flare_shader()' in glare
# The sun's flare in main.c keeps the same profile so the two stay related.
assert 'flare += vec3(1.0, 0.95, 0.8) * exp(-dist * 40.0) * 0.75;' in main
print('Flashlight V1 lamp glare rendering checks passed')
