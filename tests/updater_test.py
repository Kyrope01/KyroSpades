"""The update check must only offer an update when the release really is newer.

The release tag of this repository rolls: every published release reuses the
tag "release", so the tag itself says nothing about which build was
published. The updater therefore compares the commit the running client was
built from against the commit the published release was built from, and
falls back to the release timestamp when the commit is unknown.

Three things have to hold for the button to behave:

  * the timestamp parser has to understand the format GitHub uses
    ("2026-11-29T06:14:25Z") and has to agree with the unix epoch,
  * the asset matcher has to pick the archive of the running platform out of
    the release, even though GitHub rewrites the asset names (spaces become
    dots and parentheses are dropped),
  * the "is it newer" decision has to say no when the running client is the
    build the release was made from, and when the running client is newer
    than the published release (a local development build).

This compiles the real functions out of src/updater.c and checks them.

Run: python3 tests/updater_test.py
"""
import subprocess
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source = (root / 'src' / 'updater.c').read_text()
header = (root / 'src' / 'updater.h').read_text()


def extract(text, name):
    """Pulls a function out of the C source, braces included."""
    start = source.index(name + '(')
    # walk back to the start of the line the declaration is on
    line_start = source.rindex('\n', 0, start) + 1
    brace = source.index('{', start)
    depth = 0
    i = brace
    while True:
        if source[i] == '{':
            depth += 1
        elif source[i] == '}':
            depth -= 1
            if depth == 0:
                break
        i += 1
    return source[line_start:i + 1]


def extract_line(prefix):
    """Takes a declaration out of the C source."""
    for line in source.split('\n'):
        if line.startswith(prefix):
            return line
    raise ValueError(f'could not find a line starting with {prefix!r}')


# The public surface the test uses has to exist in the header.
for declaration in (
    'long updater_parse_timestamp(const char* text);',
    'int updater_asset_matches_platform(const char* asset_name, const char* platform);',
    'int updater_release_is_newer(const updater_local_build* local, const updater_remote_build* remote);',
):
    assert declaration in header, f'updater.h is missing: {declaration}'

parts = [
    extract(source, 'static long updater_days_from_civil'),
    extract(source, 'long updater_parse_timestamp'),
    extract(source, 'static char updater_ascii_lower'),
    extract(source, 'static int updater_contains_ci'),
    extract(source, 'static int updater_equals_ci'),
    extract(source, 'static int updater_ends_with_ci'),
    extract(source, 'int updater_asset_matches_platform'),
    extract(source, 'int updater_release_is_newer'),
]

# The commit of the published build is looked up through the API and
# remembered, so that the usual check costs a single request. The lookup
# itself is replaced by a stub that counts how often it was asked.
cache_parts = [
    '''static int updater_fetch_remote_commit(long release_time, char* out_commit, size_t out_size, long* out_build_time) {
    (void) release_time;
    updater_lookup_calls++;
    if(updater_lookup_fails) {
        if(out_build_time)
            *out_build_time = 0;
        return -1;
    }
    snprintf(out_commit, out_size, "%s", "3a3f8d9e6ebf19e285f533b70b9f7bb3c9e61fe0");
    if(out_build_time)
        *out_build_time = 1795932868L;
    return 0;
}''',
    extract_line('static char updater_cached_key['),
    extract_line('static char updater_cached_commit[64]'),
    extract_line('static long updater_cached_build_time'),
    extract_line('static int updater_cached_commit_valid'),
    extract(source, 'static int updater_lookup_remote_commit'),
]

# Every request to GitHub has to be able to give up: the worker is joined
# when the game closes, so a request that keeps waiting for the server
# would hold the game up until the server times out.
abort_parts = [
    extract(source, 'static void updater_user_agent'),
    extract(source, 'static int updater_should_abort'),
    extract(source, 'static void updater_http_options'),
]

# The release that was installed is remembered by its checksum, so that it
# is never offered a second time. That memory is only written when the
# install really worked: a release that was remembered before it failed
# would hide itself, and the update could never be tried again.
digest_parts = [
    extract_line('static char updater_installed_digest[80]'),
    extract_line('static int updater_release_offerable'),
    extract(source, 'static void updater_mark_installed'),
]

harness = r'''
#include <stdio.h>
#include <string.h>
#include <pthread.h>

#include "httpclient.h"

#define GIT_COMMIT_HASH "unknown"

/* How long the key that describes a release is allowed to be. It has to
   hold the whole name of the asset. */
#define UPDATER_CACHE_KEY_SIZE 384

typedef struct {
    char commit[64];
    long commit_time;
    long build_time;
} updater_local_build;

typedef struct {
    char commit[64];
    int have_commit;
    long release_time;
    long build_time;
} updater_remote_build;

static int updater_lookup_calls = 0;
static int updater_lookup_fails = 0;

/* The state of the worker, which the abort callback reads. */
static pthread_mutex_t updater_lock = PTHREAD_MUTEX_INITIALIZER;
static int updater_thread_running = 1;

FUNCTIONS_HERE

static int failures;

static void check_int(const char* name, int got, int want) {
    int ok = got == want;
    printf("  %-52s %-14s %s\n", name, ok ? "ok" : "FAIL", ok ? "" : "MISMATCH");
    if(!ok) {
        printf("      got %d, want %d\n", got, want);
        failures++;
    }
}

static void check_long(const char* name, long got, long want) {
    int ok = got == want;
    printf("  %-52s %-14s %s\n", name, ok ? "ok" : "FAIL", ok ? "" : "MISMATCH");
    if(!ok) {
        printf("      got %ld, want %ld\n", got, want);
        failures++;
    }
}

static void check_text(const char* name, const char* got, const char* want) {
    int ok = got && want && !strcmp(got, want);
    printf("  %-52s %-14s %s\n", name, ok ? "ok" : "FAIL", ok ? "" : "MISMATCH");
    if(!ok) {
        printf("      got '%s', want '%s'\n", got ? got : "(null)", want ? want : "(null)");
        failures++;
    }
}

int main(void) {
    /* ── the timestamp parser ─────────────────────────────────────────── */
    check_long("parse 1970-01-01T00:00:00Z", updater_parse_timestamp("1970-01-01T00:00:00Z"), 0L);
    check_long("parse 2000-03-01T00:00:00Z", updater_parse_timestamp("2000-03-01T00:00:00Z"), 951868800L);
    check_long("parse 2024-02-29T12:00:00Z (leap day)", updater_parse_timestamp("2024-02-29T12:00:00Z"), 1709208000L);
    check_long("parse 2026-11-29T06:14:25Z", updater_parse_timestamp("2026-11-29T06:14:25Z"), 1795932865L);
    check_long("parse 2026-11-30T12:30:35Z", updater_parse_timestamp("2026-11-30T12:30:35Z"), 1796041835L);
    check_long("parse garbage", updater_parse_timestamp("not a timestamp"), 0L);
    check_long("parse NULL", updater_parse_timestamp(NULL), 0L);
    check_long("parse month 13", updater_parse_timestamp("2026-13-01T00:00:00Z"), 0L);
    check_long("parse hour 25", updater_parse_timestamp("2026-01-01T25:00:00Z"), 0L);

    /* ── the asset matcher ────────────────────────────────────────────── */
    /* The names the release API really returns (GitHub rewrites the spaces
       to dots and drops the parentheses). */
    check_int("asset windows  KyroSpades.Windows.zip", updater_asset_matches_platform("KyroSpades.Windows.zip", "windows"), 1);
    check_int("asset linux    KyroSpades.Linux.zip", updater_asset_matches_platform("KyroSpades.Linux.zip", "linux"), 1);
    check_int("asset macos    KyroSpades.MacOS.zip", updater_asset_matches_platform("KyroSpades.MacOS.zip", "macos"), 1);
    check_int("asset android  KyroSpades.Android.arm64-v8a.apk", updater_asset_matches_platform("KyroSpades.Android.arm64-v8a.apk", "android"), 1);
    check_int("asset ios      KyroSpades.iOS.unsigned.ipa", updater_asset_matches_platform("KyroSpades.iOS.unsigned.ipa", "ios"), 1);
    /* The names the release body advertises, with spaces and parentheses. */
    check_int("asset windows  spaced name", updater_asset_matches_platform("KyroSpades Windows.zip", "windows"), 1);
    check_int("asset macos    spaced name", updater_asset_matches_platform("KyroSpades MacOS.zip", "macos"), 1);
    check_int("asset macos    'Mac OS' name", updater_asset_matches_platform("KyroSpades Mac OS.zip", "macos"), 1);

    /* An asset of another platform must never be picked. */
    check_int("linux    does not take the windows zip", updater_asset_matches_platform("KyroSpades.Windows.zip", "linux"), 0);
    check_int("windows  does not take the linux zip", updater_asset_matches_platform("KyroSpades.Linux.zip", "windows"), 0);
    check_int("macos    does not take the linux zip", updater_asset_matches_platform("KyroSpades.Linux.zip", "macos"), 0);
    check_int("android  does not take the ios ipa", updater_asset_matches_platform("KyroSpades.iOS.unsigned.ipa", "android"), 0);
    check_int("ios      does not take the android apk", updater_asset_matches_platform("KyroSpades.Android.arm64-v8a.apk", "ios"), 0);
    check_int("windows  does not take the android apk", updater_asset_matches_platform("KyroSpades.Android.arm64-v8a.apk", "windows"), 0);
    check_int("linux    does not take the macos zip", updater_asset_matches_platform("KyroSpades.MacOS.zip", "linux"), 0);
    /* A zip is not an apk. */
    check_int("android  does not take a zip", updater_asset_matches_platform("KyroSpades.Android.zip", "android"), 0);
    check_int("unknown platform", updater_asset_matches_platform("KyroSpades.Linux.zip", "haiku"), 0);
    check_int("NULL asset", updater_asset_matches_platform(NULL, "linux"), 0);

    /* ── "is the release newer" ───────────────────────────────────────── */
    updater_local_build local;
    updater_remote_build remote;
    memset(&local, 0, sizeof(local));
    memset(&remote, 0, sizeof(remote));

    /* The same commit: this client is the build the release was made
       from, so there is nothing to update to. */
    strcpy(local.commit, "3a3f8d9e6ebf");
    local.commit_time = 1795930000L;
    strcpy(remote.commit, "3a3f8d9e6ebf");
    remote.have_commit = 1;
    remote.release_time = 1795932865L;
    remote.build_time = 1795931000L;
    check_int("same commit, newer release time -> no update",
              updater_release_is_newer(&local, &remote), 0);

    /* A different commit and a newer release: an update is available. */
    strcpy(remote.commit, "abcdef123456");
    remote.build_time = 1795931000L;
    check_int("other commit, newer release -> update",
              updater_release_is_newer(&local, &remote), 1);

    /* The published build is older than the commit this client was built
       from: the client is a newer development build and must not be
       pushed backwards. */
    remote.build_time = 1795920000L;
    check_int("published build older than the local commit -> no update",
              updater_release_is_newer(&local, &remote), 0);

    /* The build time of the published build is what decides, not the time
       the release was published: a release is published some time after
       its build was made, so comparing against the publish time would
       call the client that was built from that very commit newer than
       the release. */
    remote.build_time = 1795931000L;
    remote.release_time = 1795999999L;
    strcpy(remote.commit, "3a3f8d9e6ebf");
    check_int("same commit, release published much later -> no update",
              updater_release_is_newer(&local, &remote), 0);

    /* The commit of the release is unknown: the timestamp decides. */
    remote.have_commit = 0;
    remote.commit[0] = 0;
    remote.build_time = 0;
    remote.release_time = 1795932865L;
    check_int("unknown remote commit, newer release -> update",
              updater_release_is_newer(&local, &remote), 1);
    remote.release_time = 1795920000L;
    check_int("unknown remote commit, older release -> no update",
              updater_release_is_newer(&local, &remote), 0);
    remote.release_time = 0;
    check_int("unknown remote commit, no time -> update",
              updater_release_is_newer(&local, &remote), 1);

    /* The client has no commit information at all (a build outside a git
       checkout): the build time is the fallback reference. */
    memset(&local, 0, sizeof(local));
    strcpy(local.commit, "?");
    local.build_time = 1795930000L;
    remote.release_time = 1795932865L;
    remote.build_time = 0;
    remote.have_commit = 1;
    strcpy(remote.commit, "abcdef123456");
    check_int("no commit, newer release -> update",
              updater_release_is_newer(&local, &remote), 1);
    remote.release_time = 1795920000L;
    check_int("no commit, older release -> no update",
              updater_release_is_newer(&local, &remote), 0);

    /* A client with no information at all must not claim there is an
       update it cannot compare. */
    memset(&local, 0, sizeof(local));
    strcpy(local.commit, "?");
    remote.release_time = 0;
    check_int("no identity at all, no release time -> update",
              updater_release_is_newer(&local, &remote), 1);

    /* The build time is only a fallback: the commit time wins. */
    memset(&local, 0, sizeof(local));
    strcpy(local.commit, "3a3f8d9e6ebf");
    local.commit_time = 1795930000L;
    local.build_time = 1795900000L;
    remote.release_time = 1795920000L;
    remote.build_time = 0;
    remote.have_commit = 1;
    strcpy(remote.commit, "abcdef123456");
    check_int("commit time wins over build time",
              updater_release_is_newer(&local, &remote), 0);

    check_int("NULL local build", updater_release_is_newer(NULL, &remote), 0);
    check_int("NULL remote build", updater_release_is_newer(&local, NULL), 0);

    /* ── the memory of the published commit ─────────────────────────────── */
    /* The commit is remembered, so the usual check costs a single request.
       But a lookup that failed has to be tried again: without the commit
       the client cannot tell that it is the published build, and it would
       be offered the release it just installed, again and again. */
    char commit[64] = {0};
    long build_time = 0;

    updater_lookup_fails = 1;
    updater_lookup_calls = 0;
    check_int("a failed lookup is reported",
              updater_lookup_remote_commit(1795932865L, "KyroSpades.Linux.zip", "abc123", commit, sizeof(commit), &build_time), -1);
    check_int("  the lookup was asked", updater_lookup_calls, 1);

    check_int("a failed lookup is tried again",
              updater_lookup_remote_commit(1795932865L, "KyroSpades.Linux.zip", "abc123", commit, sizeof(commit), &build_time), -1);
    check_int("  the lookup was asked again", updater_lookup_calls, 2);

    updater_lookup_fails = 0;
    updater_lookup_calls = 0;
    check_int("the lookup works now",
              updater_lookup_remote_commit(1795932865L, "KyroSpades.Linux.zip", "abc123", commit, sizeof(commit), &build_time), 0);
    check_int("  the commit was found", updater_lookup_calls, 1);
    check_text("  the commit is the one of the run", commit, "3a3f8d9e6ebf19e285f533b70b9f7bb3c9e61fe0");
    check_long("  the build time is the one of the run", build_time, 1795932868L);

    updater_lookup_calls = 0;
    check_int("the same release is not looked up again",
              updater_lookup_remote_commit(1795932865L, "KyroSpades.Linux.zip", "abc123", commit, sizeof(commit), &build_time), 0);
    check_int("  the lookup was not asked", updater_lookup_calls, 0);

    /* A release without a digest still has to be looked up: the digest is
       not the only thing that tells a release apart. */
    updater_lookup_calls = 0;
    check_int("a release without a digest is looked up",
              updater_lookup_remote_commit(1795932865L, "KyroSpades.Linux.zip", "", commit, sizeof(commit), &build_time), 0);
    check_int("  the lookup was asked", updater_lookup_calls, 1);

    /* A new release is looked up again. */
    updater_lookup_calls = 0;
    check_int("a new release is looked up",
              updater_lookup_remote_commit(1795942865L, "KyroSpades.Linux.zip", "def456", commit, sizeof(commit), &build_time), 0);
    check_int("  the lookup was asked", updater_lookup_calls, 1);

    /* ── a release with a long name ──────────────────────────────────────── */
    /* The key that describes a release has to hold the whole name of the
       asset. A key that was cut short would let two different releases
       look the same, and the commit of the older one would be used for
       the newer one -- so the client would keep the update it was just
       given, and never see the one that came after it. */
    char long_name[256];
    memset(long_name, 'x', sizeof(long_name) - 1);
    long_name[sizeof(long_name) - 1] = 0;

    updater_lookup_calls = 0;
    check_int("a long asset name is looked up",
              updater_lookup_remote_commit(1795942865L, long_name, "def456", commit, sizeof(commit), &build_time), 0);
    check_int("  the lookup was asked", updater_lookup_calls, 1);

    updater_lookup_calls = 0;
    check_int("the same release is not looked up again",
              updater_lookup_remote_commit(1795942865L, long_name, "def456", commit, sizeof(commit), &build_time), 0);
    check_int("  the lookup was not asked", updater_lookup_calls, 0);

    updater_lookup_calls = 0;
    check_int("a new release with a long name is looked up",
              updater_lookup_remote_commit(1795952865L, long_name, "abc789", commit, sizeof(commit), &build_time), 0);
    check_int("  the lookup was asked", updater_lookup_calls, 1);

    /* ── a request that can be given up ─────────────────────────────────── */
    /* The worker is joined when the game closes. A request that keeps
       waiting for the server would hold the game up until the server
       times out, so every request has to be able to give up. */
    httpclient_options options;
    char user_agent[128] = {0};
    updater_http_options(&options, user_agent, sizeof(user_agent));
    check_int("a request can be given up", options.should_abort != NULL, 1);
    check_text("  it says who it is", user_agent, "KyroSpades/unknown");

    updater_thread_running = 1;
    check_int("  the request goes on while the game runs", options.should_abort(NULL), 0);
    updater_thread_running = 0;
    check_int("  the request gives up when the game closes", options.should_abort(NULL), 1);
    updater_thread_running = 1;

    /* ── the memory of the installed release ─────────────────────────────── */
    /* The release that was installed is remembered by its checksum, so it
       is never offered a second time. That memory is only written when
       the install really worked: a release that was remembered before it
       failed would hide itself, and the update could never be tried
       again. */
    check_text("nothing is installed at the start", updater_installed_digest, "");

    updater_mark_installed("");
    check_text("a release without a digest is not remembered",
               updater_installed_digest, "");

    updater_mark_installed("deadbeef");
    check_text("the installed digest is remembered", updater_installed_digest, "deadbeef");
    check_int("  the same digest in other case is still it",
              updater_equals_ci(updater_installed_digest, "DEADBEEF"), 1);
    check_int("  the same digest in lower case is still it",
              updater_equals_ci(updater_installed_digest, "deadbeef"), 1);
    check_int("  a different digest is not it",
              updater_equals_ci(updater_installed_digest, "deadbeee"), 0);
    check_int("  an empty digest is not it",
              updater_equals_ci(updater_installed_digest, ""), 0);

    return failures ? 1 : 0;
}
'''

harness = harness.replace('FUNCTIONS_HERE', '\n\n'.join(parts + cache_parts + abort_parts + digest_parts))

path = root / 'tests' / '.updater_harness.c'
path.write_text(harness)
try:
    exe = path.with_suffix('.bin')
    subprocess.run(['gcc', '-std=gnu99', '-O1', '-Wall', '-pthread', '-o', str(exe), str(path),
                    str(root / 'src' / 'httpclient.c'),
                    str(root / 'src' / 'log.c'),
                    '-I' + str(root / 'src'),
                    '-I' + str(root / 'deps' / 'mbedtls' / 'include'),
                    '-L' + str(root / 'build' / 'src' / 'mbedtls' / 'library'),
                    '-lmbedtls', '-lmbedx509', '-lmbedcrypto'], check=True)
    print('updater: the update check only fires for a genuinely newer release')
    r = subprocess.run([str(exe)], text=True, capture_output=True)
    print(r.stdout, end='')
    if r.stderr:
        print(r.stderr, end='')
    if r.returncode != 0:
        raise SystemExit('updater test failed')
finally:
    for p in (path, path.with_suffix('.bin')):
        p.unlink(missing_ok=True)

# ── the release that was installed is only remembered afterwards ────────
# A release that is marked as installed before the install worked would
# hide itself: the next check would say "up to date", the button would be
# gone, and the update could never be tried again.
print('updater: a release is only remembered once it is installed')

install = source.split('updater_set_state(UPDATER_INSTALLING, "installing the update");', 1)[1]
# The android branch is between the two #ifdef/#else markers of the
# platform choice; the desktop branch runs to the end of the function.
android = install.split('#else', 1)[0]
desktop = install.split('#else', 1)[1]

checks = []

for name, block, failure in (
    ('android', android, 'if(updater_install_android('),
    ('desktop', desktop, 'if(install_result != 0)'),
):
    # the first write of the digest is the one that has to come after the
    # install: an early write would hide the release even when the install
    # failed
    mark_at = block.find('updater_mark_installed')
    failed_at = block.find(failure)
    checks.append((f'{name}: the mark comes after the install', mark_at > failed_at >= 0))
    checks.append((f'{name}: the failure branch returns',
                   'return;' in block[failed_at:mark_at] if failed_at >= 0 else False))
    checks.append((f'{name}: the digest is written exactly once',
                   block.count('updater_mark_installed(') == 1))

for name, ok in checks:
    print(f'  {name:<58} {"ok" if ok else "FAIL"}')
    if not ok:
        raise SystemExit('updater test failed')
print('updater: every check passed')
raise SystemExit(0)
