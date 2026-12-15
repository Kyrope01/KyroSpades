"""The HTTP client has to speak HTTP correctly, not just HTTPS to GitHub.

The updater reads the release as JSON and streams the archive to a file, so
the client has to get three things right:

  * a body that is framed with Content-Length is read completely,
  * a body that is framed with chunked encoding is decoded, including the
    chunk sizes that carry an extension ("1a;name=value"),
  * a redirect is followed, and a redirect that drops the encryption is
    refused.

The checks run against a local server, so they need no network and cost no
GitHub API requests.

Run: python3 tests/httpclient_test.py
"""
import hashlib
import http.server
import os
import socket
import socketserver
import subprocess
import tempfile
import threading
import time
from pathlib import Path

root = Path(__file__).resolve().parents[1]
work = Path(tempfile.mkdtemp(prefix='kyro_http_test_'))

PLAIN = b'{"tag_name": "release", "assets": []}\n'
CHUNKED_BODY = b'chunked body, split over several chunks\n'

requests_seen = []


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'

    def log_message(self, *args):
        pass

    def _send(self, code, body=b'', headers=None, chunked=False):
        self.send_response(code)
        for key, value in (headers or {}).items():
            self.send_header(key, value)
        if chunked:
            self.send_header('Transfer-Encoding', 'chunked')
            self.end_headers()
            # three chunks, the first two with an extension
            pieces = [CHUNKED_BODY[:10], CHUNKED_BODY[10:25], CHUNKED_BODY[25:]]
            for index, piece in enumerate(pieces):
                size = f'{len(piece):x}'
                if index < 2:
                    size += ';name=value'
                self.wfile.write(f'{size}\r\n'.encode())
                self.wfile.write(piece)
                self.wfile.write(b'\r\n')
            self.wfile.write(b'0\r\n\r\n')
        else:
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            if body:
                self.wfile.write(body)

    def do_GET(self):
        requests_seen.append(self.path)
        if self.path == '/plain':
            self._send(200, PLAIN, {'Content-Type': 'application/json'})
        elif self.path == '/chunked':
            self._send(200, chunked=True)
        elif self.path == '/redirect':
            self.send_response(302)
            self.send_header('Location', '/plain')
            self.send_header('Content-Length', '0')
            self.end_headers()
        elif self.path == '/downgrade':
            self.send_response(302)
            self.send_header('Location', f'http://127.0.0.1:{port}/plain')
            self.send_header('Content-Length', '0')
            self.end_headers()
        elif self.path == '/loop':
            self.send_response(302)
            self.send_header('Location', '/loop')
            self.send_header('Content-Length', '0')
            self.end_headers()
        elif self.path == '/notfound':
            self._send(404, b'nope')
        elif self.path == '/servererror':
            self._send(500, b'nope')
        elif self.path == '/badlength':
            # a length that is not a number
            self.send_response(200)
            self.send_header('Content-Type', 'application/json')
            self.send_header('Content-Length', 'abc')
            self.end_headers()
            self.wfile.write(PLAIN)
        elif self.path == '/partiallength':
            # a length with trailing rubbish: "5abc" would be read as 5
            self.send_response(200)
            self.send_header('Content-Type', 'application/json')
            self.send_header('Content-Length', '5abc')
            self.end_headers()
            self.wfile.write(PLAIN)
        elif self.path == '/twolengths':
            self.send_response(200)
            self.send_header('Content-Type', 'application/json')
            self.send_header('Content-Length', str(len(PLAIN)))
            self.send_header('Content-Length', '2')
            self.end_headers()
            self.wfile.write(PLAIN)
        elif self.path == '/lengthandencoding':
            self.send_response(200)
            self.send_header('Content-Type', 'application/json')
            self.send_header('Content-Length', str(len(PLAIN)))
            self.send_header('Transfer-Encoding', 'chunked')
            self.end_headers()
            self.wfile.write(b'0\r\n\r\n')
        elif self.path == '/slow':
            # the headers arrive, the body never does
            self.send_response(200)
            self.send_header('Content-Type', 'application/octet-stream')
            self.send_header('Content-Length', '1000000')
            self.end_headers()
            self.wfile.flush()
            time.sleep(20)
        elif self.path == '/silent':
            # the connection is accepted, and not even a status line comes
            self.wfile.flush()
            time.sleep(20)
        else:
            self._send(404, b'nope')


class Server(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True


server = Server(('127.0.0.1', 0), Handler)
port = server.server_address[1]
thread = threading.Thread(target=server.serve_forever, daemon=True)
thread.start()

harness = r'''
#include <stdio.h>
#include <string.h>
#include <time.h>

/* The client is included as it is, so the internal rules can be checked
   as well as the behaviour. */
#include "httpclient.c"

static int failures;

/* The caller does not want the transfer any more. */
static int httpclient_always_abort(void* user) {
    (void) user;
    return 1;
}

static void check_int(const char* name, int got, int want) {
    int ok = got == want;
    printf("  %-52s %-8s %s\n", name, ok ? "ok" : "FAIL", ok ? "" : "MISMATCH");
    if(!ok) failures++;
}

static void check_text(const char* name, const char* got, const char* want) {
    int ok = got && want && !strcmp(got, want);
    printf("  %-52s %-8s %s\n", name, ok ? "ok" : "FAIL", ok ? "" : "MISMATCH");
    if(!ok) {
        printf("      got '%s', want '%s'\n", got ? got : "(null)", want ? want : "(null)");
        failures++;
    }
}

int main(int argc, char** argv) {
    if(argc > 1 && !strcmp(argv[1], "--rules")) {
        /* The rule about dropping the encryption is checked on its own,
           because a local test server cannot speak https with a
           certificate the client trusts. */
        check_int("https may redirect to https",
                  httpclient_redirect_is_allowed("https://a.example/x", "https://b.example/y"), 1);
        check_int("https may not redirect to http",
                  httpclient_redirect_is_allowed("https://a.example/x", "http://b.example/y"), 0);
        check_int("https may not redirect to a bare host",
                  httpclient_redirect_is_allowed("https://a.example/x", "b.example/y"), 0);
        check_int("http may redirect to http",
                  httpclient_redirect_is_allowed("http://a.example/x", "http://b.example/y"), 1);
        check_int("http may redirect to https",
                  httpclient_redirect_is_allowed("http://a.example/x", "https://b.example/y"), 1);

        /* A relative target is put behind the path of the base. When the
           base has no path at all, the target still needs its separator,
           otherwise it would become part of the host name. */
        check_text("a relative target keeps its separator",
                   httpclient_resolve_url("https://a.example", "b.test/x"),
                   "https://a.example/b.test/x");
        check_text("a relative target behind a path",
                   httpclient_resolve_url("https://a.example/dir/file", "other"),
                   "https://a.example/dir/other");
        check_text("an absolute path replaces the path",
                   httpclient_resolve_url("https://a.example/dir/file", "/x"),
                   "https://a.example/x");
        check_text("a query only target replaces the query",
                   httpclient_resolve_url("https://a.example/dir/file?q=1", "?z=2"),
                   "https://a.example/dir/file?z=2");
        check_text("a protocol relative target changes the host",
                   httpclient_resolve_url("https://a.example/dir/file", "//b.test/x"),
                   "https://b.test/x");
        check_text("an absolute target is kept",
                   httpclient_resolve_url("https://a.example/dir/file", "http://b.test/x"),
                   "http://b.test/x");
        return failures ? 1 : 0;
    }

    if(argc < 2) {
        fprintf(stderr, "usage: harness <url> [download-path]\n");
        return 2;
    }

    httpclient_options opts;
    httpclient_options_init(&opts);
    opts.user_agent = "KyroSpades/test";
    opts.want_sha256 = 1;

    char err[512] = {0};

    /* The mode that checks that a transfer can be given up: the caller
       says the transfer is not wanted any more, and the client has to
       stop instead of waiting for the server. */
    /* The mode that checks that a slow transfer is not cut off by the
       read timeout: the timeout is shortened, so a transfer that is
       slower than it has to be given up by the idle deadline instead. */
    if(argc > 1 && !strcmp(argv[1], "--slow-io")) {
        if(argc < 3) {
            fprintf(stderr, "usage: harness --slow-io <url>\n");
            return 2;
        }
        opts.io_timeout_ms = 5000;
        httpclient_response slow_res;
        clock_t started = clock();
        int ret = httpclient_get(argv[2], &opts, &slow_res, err, sizeof(err));
        double seconds = (double) (clock() - started) / CLOCKS_PER_SEC;
        printf("get=%d length=%lld sha256=%s seconds=%.2f error=%s\n",
               ret, slow_res.content_length, slow_res.sha256, seconds, ret ? err : "");
        httpclient_response_free(&slow_res);
        return ret == 0 ? 0 : 1;
    }

    if(argc > 1 && !strcmp(argv[1], "--abort")) {
        if(argc < 3) {
            fprintf(stderr, "usage: harness --abort <url>\n");
            return 2;
        }
        opts.should_abort = httpclient_always_abort;
        httpclient_response aborted;
        clock_t started = clock();
        int ret = httpclient_get(argv[2], &opts, &aborted, err, sizeof(err));
        double seconds = (double) (clock() - started) / CLOCKS_PER_SEC;
        printf("abort=%d error=%s seconds=%.2f\n", ret, ret ? err : "", seconds);
        httpclient_response_free(&aborted);
        return ret == 0 ? 1 : 0;
    }

    if(argc > 2) {
        httpclient_response res;
        int ret = httpclient_download(argv[1], argv[2], &opts, &res, err, sizeof(err));
        printf("download=%d status=%d length=%lld sha256=%s error=%s\n",
               ret, res.status_code, res.content_length, res.sha256, ret ? err : "");
        httpclient_response_free(&res);
        return ret == 0 ? 0 : 1;
    }

    httpclient_response res;
    int ret = httpclient_get(argv[1], &opts, &res, err, sizeof(err));
    printf("get=%d status=%d length=%lld sha256=%s body=%s error=%s\n",
           ret, res.status_code, res.content_length, res.sha256,
           res.body ? (const char*) res.body : "(null)", ret ? err : "");
    httpclient_response_free(&res);
    return ret == 0 ? 0 : 1;
}

/* The rule about dropping the encryption is checked on its own, because a
   local test server cannot speak https with a certificate the client
   trusts. The main() runs it with the "--rules" argument. */
'''

harness_path = work / 'harness.c'
harness_path.write_text(harness)
exe = work / 'harness.bin'
subprocess.run(
    ['gcc', '-std=gnu99', '-O1', '-Wall', '-o', str(exe),
     str(harness_path),
     str(root / 'src' / 'log.c'),
     '-I' + str(root / 'src'),
     '-I' + str(root / 'deps' / 'mbedtls' / 'include'),
     '-L' + str(root / 'build' / 'src' / 'mbedtls' / 'library'),
     '-lmbedtls', '-lmbedx509', '-lmbedcrypto'],
    check=True,
)

failures = []


def report(name, ok, detail=''):
    print(f'  {name:<58} {"ok" if ok else "FAIL"}')
    if not ok:
        if detail:
            print(f'      {detail}')
        failures.append(name)


def get(path):
    r = subprocess.run([str(exe), f'http://127.0.0.1:{port}{path}'],
                       text=True, capture_output=True)
    return r.returncode, r.stdout + r.stderr


print('httpclient: the client reads what a server sends')

# ── a body with Content-Length ───────────────────────────────────────────
code, out = get('/plain')
report('a body with Content-Length is read', code == 0, out)
report('  the body is complete', PLAIN.decode() in out, out)
report('  the checksum matches', hashlib.sha256(PLAIN).hexdigest() in out, out)
report('  the length is reported', 'length=38' in out, out)

# ── a chunked body ───────────────────────────────────────────────────────
code, out = get('/chunked')
report('a chunked body is decoded', code == 0, out)
report('  the body is complete', CHUNKED_BODY.decode() in out, out)
report('  the checksum matches', hashlib.sha256(CHUNKED_BODY).hexdigest() in out, out)

# ── a redirect ───────────────────────────────────────────────────────────
code, out = get('/redirect')
report('a redirect is followed', code == 0, out)
report('  the target was read', PLAIN.decode() in out, out)
report('  the checksum is of the target', hashlib.sha256(PLAIN).hexdigest() in out, out)

# ── a redirect to another address ────────────────────────────────────────
code, out = get('/downgrade')
report('a redirect to another address is followed', code == 0, out)
report('  the target was read', PLAIN.decode() in out, out)
rules = subprocess.run([str(exe), '--rules'], text=True, capture_output=True)
print(rules.stdout, end='')
for line in rules.stdout.splitlines():
    if 'FAIL' in line:
        failures.append(line.strip())
if rules.returncode != 0 and not any('FAIL' in l for l in rules.stdout.splitlines()):
    failures.append('the redirect rule checks did not run')
    print('  the redirect rule checks did not run')

# ── a redirect loop ──────────────────────────────────────────────────────
code, out = get('/loop')
report('a redirect loop ends', code != 0, out)
report('  it does not hang', True)

# ── an error status ──────────────────────────────────────────────────────
code, out = get('/notfound')
report('an error status is an error', code != 0, out)
report('  it says which status', '404' in out, out)

# ── a failing request is not repeated ─────────────────────────────────────
# The GitHub API allows 60 requests per hour and address. A request that
# fails must not be sent again and again, or one broken check would use
# up the limit of everybody behind the same address.
print('httpclient: a failing request is not repeated')


def count_requests(path):
    requests_seen.clear()
    code, out = get(path)
    return len(requests_seen), code, out


seen, code, out = count_requests('/notfound')
report('a missing page is asked for once', seen == 1, f'{seen} requests: {out}')
seen, code, out = count_requests('/servererror')
report('a failing page is asked for once', seen == 1, f'{seen} requests: {out}')
seen, code, out = count_requests('/loop')
report('a redirect loop is bounded', 1 <= seen <= 7, f'{seen} requests: {out}')

# ── a length that cannot be trusted ───────────────────────────────────────
# A body whose length is not stated exactly cannot be read with certainty.
# Reading it anyway would give a truncated file that looks complete.
print('httpclient: a length that cannot be trusted is refused')

code, out = get('/badlength')
report('a length that is not a number is refused', code != 0, out)
code, out = get('/partiallength')
report('a length with rubbish in it is refused', code != 0, out)
code, out = get('/twolengths')
report('two lengths are refused', code != 0, out)
code, out = get('/lengthandencoding')
report('a length and a transfer encoding are refused', code != 0, out)

# ── a download to a file ──────────────────────────────────────────────────
destination = work / 'downloaded.bin'
r = subprocess.run([str(exe), f'http://127.0.0.1:{port}/plain', str(destination)],
                   text=True, capture_output=True)
out = r.stdout + r.stderr
report('a download writes the file', r.returncode == 0, out)
if destination.exists():
    written = destination.read_bytes()
    report('  the file has the right contents', written == PLAIN, repr(written[:80]))
    report('  the checksum is of the file', hashlib.sha256(PLAIN).hexdigest() in out, out)
    # the temporary file must not be left behind
    leftovers = [p.name for p in work.iterdir() if p.name.endswith('.part')]
    report('  no partial file is left behind', not leftovers, str(leftovers))
else:
    report('  the file has the right contents', False, 'no file')

# ── a transfer that is given up ───────────────────────────────────────────
# The game closes while the updater is talking to the API. The worker is
# joined when the game closes, so a request that keeps waiting for the
# server would hold the game up until the server times out.
print('httpclient: a transfer that is not wanted any more is given up')

started = time.time()
r = subprocess.run([str(exe), '--abort', f'http://127.0.0.1:{port}/slow'],
                   text=True, capture_output=True, timeout=60)
out = r.stdout + r.stderr
elapsed = time.time() - started
report('the transfer is given up', r.returncode == 0, out)
report('  it says why', 'cancel' in out, out)
report('  it does not wait for the server', elapsed < 10, f'{elapsed:.1f} s')

# ── a stalled read still has its own deadline ────────────────────────────
# The wait is done in slices, so that a transfer that is not wanted any
# more is given up quickly. A slice must not become a wait without an
# end: a server that says nothing at all would hold the worker forever.
# The read timeout of the connection is the end of that wait.
print('httpclient: a stalled read still ends')

started = time.time()
r = subprocess.run([str(exe), f'http://127.0.0.1:{port}/slow'],
                   text=True, capture_output=True, timeout=60)
elapsed = time.time() - started
out = r.stdout + r.stderr
report('the stalled read ends', r.returncode != 0, out)
report('  it ends within the read timeout', elapsed < 40, f'{elapsed:.1f} s')
report('  it does not take the long way around', elapsed > 20, f'{elapsed:.1f} s')

# ── a server that says nothing at all ────────────────────────────────────
# The wait for the connection and for the response line has to be given up
# as well: a portal or a dead proxy that accepts the connection and then
# stays silent would otherwise hold the game open.
print('httpclient: a silent connection is given up too')

started = time.time()
r = subprocess.run([str(exe), '--abort', f'http://127.0.0.1:{port}/silent'],
                   text=True, capture_output=True, timeout=60)
out = r.stdout + r.stderr
elapsed = time.time() - started
report('the silent connection is given up', r.returncode == 0, out)
report('  it says why', 'cancel' in out, out)
report('  it does not wait for the server', elapsed < 10, f'{elapsed:.1f} s')

# ── a slow but steady transfer is not cut off ────────────────────────────
# The wait is done in slices so that a stalled read can be given up, and
# the deadline for that is pushed forward every time a piece of the
# answer arrives. Otherwise a transfer that is only slow -- a phone on a
# bad connection -- would be cut off at its first pause.
print('httpclient: a slow transfer is not cut off')

slow_socket = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
slow_socket.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
slow_socket.bind(('127.0.0.1', 0))
slow_port = slow_socket.getsockname()[1]
slow_socket.listen(1)

SLOW_BODY = b'B' * (30 * 1024 * 1024)
SLOW_PIECE = 512 * 1024
SLOW_DELAY = 0.15


def slow_serve():
    """Answers a real request, one piece every 0.15 s."""
    try:
        conn, _ = slow_socket.accept()
        try:
            conn.recv(65536)
            conn.sendall(b'HTTP/1.1 200 OK\r\nContent-Length: ' +
                         str(len(SLOW_BODY)).encode() +
                         b'\r\nConnection: close\r\n\r\n')
            for i in range(0, len(SLOW_BODY), SLOW_PIECE):
                conn.sendall(SLOW_BODY[i:i + SLOW_PIECE])
                time.sleep(SLOW_DELAY)
            conn.close()
        except OSError:
            pass
    finally:
        try:
            conn.close()
        except Exception:
            pass


slow_thread = threading.Thread(target=slow_serve, daemon=True)
slow_thread.start()
time.sleep(0.3)

try:
    started = time.time()
    r = subprocess.run([str(exe), '--slow-io', f'http://127.0.0.1:{slow_port}/slowbody'],
                       text=True, capture_output=True, timeout=120)
    elapsed = time.time() - started
    out = r.stdout + r.stderr
    report('the slow transfer completes', f'length={len(SLOW_BODY)}' in out, out)
    report('  it says how it went', 'get=0' in out, out)
    report('  the whole body was read', hashlib.sha256(SLOW_BODY).hexdigest() in out, out)
    report('  it took longer than the read timeout would allow',
           elapsed > 5, f'{elapsed:.1f} s')
finally:
    slow_thread.join(timeout=5)
    slow_socket.close()

server.shutdown()

if failures:
    raise SystemExit(f'httpclient test failed: {len(failures)} check(s)')
print('httpclient: every check passed')
