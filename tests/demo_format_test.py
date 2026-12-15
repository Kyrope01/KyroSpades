"""Recording-format fixes: header version byte, initial-state hook,
truncated-tail tolerance, stop-on-disconnect.

Static assertions cover the wiring (these compile nothing); the compiled
harness exercise demo_set_protocol_version() against the real source.
"""
from pathlib import Path
import re
import subprocess
import tempfile
import sys

root = Path(__file__).resolve().parents[1]
demo = (root / 'src/demo.c').read_text()
demo_h = (root / 'src/demo.h').read_text()
net = (root / 'src/network.c').read_text()
net_h = (root / 'src/network.h').read_text()

# ── header version byte ─────────────────────────────────────────────────────
assert 'demo_set_protocol_version' in demo_h, 'demo_set_protocol_version must be declared in demo.h'
assert 'demo_set_protocol_version' in net, 'connect paths must stamp the negotiated version'
assert 'network_protocol_version' in net_h, 'network_protocol_version must be exported'
assert 'network_protocol_version = version;' in net, 'connect success must record the version'
assert 'network_protocol_version = VERSION_075;' in net, 'default version before any connect is 0.75'
# The demo records are committed before the negotiated version is known for
# the file header, so both connect paths must patch it after success.
assert net.count('demo_set_protocol_version(version);') == 2

# ── initial state hook ──────────────────────────────────────────────────────
assert 'demo_record_initial_state' in net, 'StateData hook must call demo_record_initial_state'
assert 'if (id == PACKET_STATEDATA_ID)' in net
assert 'daytime_weather_record_initial(demo_record_teamplay_packet);' in demo
assert 'teamplay_record_initial(demo_record_teamplay_packet);' in demo
# The old unconditional calls at recording start were unreachable (recording
# starts before extensions negotiate); they must not come back.
setup = demo[demo.index('void demo_start_record'):demo.index('void demo_stop_record')]
assert 'record_initial' not in setup

# ── dead omit list removed ──────────────────────────────────────────────────
for path in (root / 'src').rglob('*'):
    if path.suffix in ('.c', '.h'):
        assert 'demo_is_server_omited_packet' not in path.read_text(), path

# ── WorldUpdate decodes by negotiated version, not length sniffing ──────────
world_update = net[net.index('void read_PacketWorldUpdate'):net.index('void read_PacketPositionData')]
assert 'network_protocol_version' in world_update
assert 'DemoPlaybackState.protocol_version' in world_update
assert 'is_075' not in world_update, 'length-sniffed is_075 variable must be gone'
# ...but an old demo with a wrong/missing version byte still has a fallback
assert 'does not match' in world_update

# ── recording stops when the connection goes away ───────────────────────────
disc = net[net.index('void network_disconnect()'):]
disc = disc[:disc.index('int network_connect_sub')]
assert 'demo_stop_record();' in disc, 'network_disconnect must stop the recording'
# the server-initiated kick path clears network_connected inside network_service()
kick = net[net.index('case ENET_EVENT_TYPE_DISCONNECT:'):]
kick = kick[:kick.index('int network_update()')]
assert 'network_map_transfer_end = 0;' in kick, \
    'the kicked/server-initiated disconnect path must clear the transfer state'
assert 'demo_stop_record();' in kick, \
    'the kicked/server-initiated disconnect path must stop the recording'
assert kick.index('network_map_transfer_end = 0;') < kick.index('demo_stop_record();'), \
    'the kicked/server-initiated disconnect path must stop the recording'

# ── truncated tail is tolerated ─────────────────────────────────────────────
assert 'bool truncated = false;' in demo
assert 'truncated = true;' in demo
assert 'ends with an incomplete record' in demo
# the old behavior rejected the whole file on a partial trailing record
assert 'invalid = true; break;\n        }\n\n        unsigned char* data' not in demo

# ── initial-state recording is wired to recording start ────────────────────
start = demo[demo.index('void demo_start_record'):demo.index('void demo_stop_record')]
assert 'g_initial_state_pending = (CurrentDemo.fp != NULL);' in start
stop = demo[demo.index('void demo_stop_record'):]
assert 'g_initial_state_pending = false;' in stop

# ── .gitignore covers demos and the reference clone ────────────────────────
gitignore = (root / '.gitignore').read_text()
assert 'demos/' in gitignore and '*.demo' in gitignore and 'tmp/' in gitignore

# ── compiled check of demo_set_protocol_version ─────────────────────────────
m = re.search(r'void demo_set_protocol_version\(int version\) \{.*?\n\}\n', demo, re.S)
assert m, 'could not extract demo_set_protocol_version from demo.c'
func = m.group(0)

harness = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>

struct Demo { FILE* fp; float start_time; };
struct Demo CurrentDemo;

#define log_warn(...) do { fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } while (0)
#define log_error(...) do { fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } while (0)

static void demo_stop_record(void) {
    if (CurrentDemo.fp) { fclose(CurrentDemo.fp); CurrentDemo.fp = NULL; }
}

''' + func + r'''

int main(void) {
    /* 1) the header byte is patched and the rest of the file is untouched */
    CurrentDemo.fp = tmpfile();
    assert(CurrentDemo.fp != NULL);
    unsigned char header[2] = {1, 3};
    unsigned char payload[5] = {9, 8, 7, 6, 5};
    assert(fwrite(header, 1, 2, CurrentDemo.fp) == 2);
    assert(fwrite(payload, 1, 5, CurrentDemo.fp) == 5);
    demo_set_protocol_version(4);
    assert(CurrentDemo.fp != NULL);
    assert(ftell(CurrentDemo.fp) == 7); /* position restored after the patch */
    assert(fseek(CurrentDemo.fp, 1, SEEK_SET) == 0);
    assert(fgetc(CurrentDemo.fp) == 4);
    unsigned char rest[5];
    assert(fseek(CurrentDemo.fp, 2, SEEK_SET) == 0);
    assert(fread(rest, 1, 5, CurrentDemo.fp) == 5);
    assert(memcmp(rest, payload, 5) == 0);
    fclose(CurrentDemo.fp);
    CurrentDemo.fp = NULL;

    /* 2) an out-of-range version is rejected without touching the file */
    CurrentDemo.fp = tmpfile();
    assert(fwrite(header, 1, 2, CurrentDemo.fp) == 2);
    demo_set_protocol_version(7);
    rewind(CurrentDemo.fp);
    assert(fgetc(CurrentDemo.fp) == 1);
    assert(fgetc(CurrentDemo.fp) == 3);
    fclose(CurrentDemo.fp);
    CurrentDemo.fp = NULL;

    /* 3) no active recording: a no-op, not a crash */
    demo_set_protocol_version(4);
    return 0;
}
'''
harness = harness.replace('int main(void) {',
                          '#include <assert.h>\nint main(void) {')

with tempfile.TemporaryDirectory() as d:
    src = Path(d) / 'harness.c'
    exe = Path(d) / 'harness'
    src.write_text(harness)
    subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-o', str(exe), str(src)], check=True)
    subprocess.run([str(exe)], check=True)

print('Demo format checks passed')
