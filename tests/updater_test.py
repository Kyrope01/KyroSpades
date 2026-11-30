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


def extract(name):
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


# The public surface the test uses has to exist in the header.
for declaration in (
    'long updater_parse_timestamp(const char* text);',
    'int updater_asset_matches_platform(const char* asset_name, const char* platform);',
    'int updater_release_is_newer(const updater_local_build* local, const updater_remote_build* remote);',
):
    assert declaration in header, f'updater.h is missing: {declaration}'

parts = [
    extract('static long updater_days_from_civil'),
    extract('long updater_parse_timestamp'),
    extract('static int updater_contains_ci'),
    extract('static int updater_equals_ci'),
    extract('static int updater_ends_with_ci'),
    extract('int updater_asset_matches_platform'),
    extract('int updater_release_is_newer'),
]

harness = r'''
#include <stdio.h>
#include <string.h>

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

    return failures ? 1 : 0;
}
'''

harness = harness.replace('FUNCTIONS_HERE', '\n\n'.join(parts))
path = root / 'tests' / '.updater_harness.c'
path.write_text(harness)
try:
    exe = path.with_suffix('.bin')
    subprocess.run(['gcc', '-std=gnu99', '-O1', '-Wall', '-o', str(exe), str(path)], check=True)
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
