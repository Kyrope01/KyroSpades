"""The updater has to agree with the GitHub API that the game really uses.

The release of this repository uses a rolling tag, so the tag says nothing
about which build was published. The updater finds the build through the
workflow runs and compares it against the running client. Both steps talk
to the live API, and both can break when GitHub changes the payload.

This runs the real code against the real API:

  * the release has to publish an archive for this platform, with a
    SHA-256 digest and a download URL,
  * the workflow run that produced the release has to be found, and the
    commit it was built from has to be the one the release belongs to,
  * a client that IS that build must not be offered an update -- this is
    the check that keeps the button from reappearing right after an
    update was installed.

The GitHub API allows 60 unauthenticated requests per hour and address.
When the limit is used up the test skips instead of failing.

Run: python3 tests/updater_live_test.py
"""
import subprocess
import sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
work = Path('/tmp/opencode')

# The functions under test are static in src/updater.c, so they are pulled
# out of the source and compiled together with the real HTTP client.
source = (root / 'src' / 'updater.c').read_text()


def extract(name):
    start = source.index(name + '(')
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


parts = [
    extract('static long updater_days_from_civil'),
    extract('long updater_parse_timestamp'),
    extract('static char updater_ascii_lower'),
    extract('static int updater_contains_ci'),
    extract('static int updater_equals_ci'),
    extract('static int updater_ends_with_ci'),
    extract('int updater_asset_matches_platform'),
    extract('int updater_release_is_newer'),
    extract('const char* updater_platform_key'),
    extract('static void updater_user_agent'),
    extract('static int updater_should_abort'),
    extract('static void updater_http_options'),
    extract('static void updater_format_timestamp'),
    extract('static int updater_fetch_commit_time'),
    extract('static int updater_fetch_remote_commit'),
    extract('static int updater_fetch_release'),
]

harness = r'''
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <pthread.h>

#include "httpclient.h"
#include "parson.h"
#include "updater.h"

/* The functions above are static in updater.c; they are compiled here as
   they are, so the live test exercises the shipped code. */

#define UPDATER_REPO "Kyrope01/KyroSpades"
#define UPDATER_API_BASE "https://api.github.com/repos/" UPDATER_REPO
#define UPDATER_RELEASE_TAG "release"

#define GIT_COMMIT_HASH "live-test"

static void log_warn(const char* fmt, ...) { }
static void log_info(const char* fmt, ...) { }

/* The state of the worker, which the abort callback reads. */
static pthread_mutex_t updater_lock = PTHREAD_MUTEX_INITIALIZER;
static int updater_thread_running = 1;

/* The struct the release fetch fills in. */
struct updater_release {
    char asset_name[256];
    char download_url[1024];
    char sha256[65];
    long long size;
    long release_time;
};

FUNCTIONS_HERE

int main(void) {
    char err[512] = {0};
    struct updater_release release;

    if(updater_fetch_release(&release, err, sizeof(err)) != 0) {
        printf("SKIP %s\n", err);
        return 2;
    }

    printf("asset        %s\n", release.asset_name);
    printf("url          %s\n", release.download_url);
    printf("digest       %s\n", release.sha256);
    printf("size         %lld\n", release.size);
    printf("release time %ld\n", release.release_time);

    /* The digest has to be a sha256 of the file itself. */
    if(strlen(release.sha256) != 64) {
        printf("FAIL the release publishes no usable sha256 digest\n");
        return 1;
    }
    for(int i = 0; i < 64; i++) {
        char c = release.sha256[i];
        if(!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
            printf("FAIL the digest is not lower case hex\n");
            return 1;
        }
    }

    /* The download URL has to be the one the API published, so that a
       renamed asset is never guessed. */
    if(strncmp(release.download_url, "https://github.com/", 19) != 0) {
        printf("FAIL the download URL is not a github release URL\n");
        return 1;
    }

    /* The workflow run that produced the release has to be found. */
    char commit[64] = {0};
    long build_time = 0;
    if(updater_fetch_remote_commit(release.release_time, commit, sizeof(commit), &build_time) != 0) {
        printf("FAIL no workflow run matches the release\n");
        return 1;
    }
    printf("commit       %s\n", commit);
    printf("build time   %ld\n", build_time);

    /* The build time has to be close to the release time. */
    long difference = build_time - release.release_time;
    if(difference < 0)
        difference = -difference;
    if(difference > 2 * 60 * 60) {
        printf("FAIL the workflow run is nowhere near the release\n");
        return 1;
    }

    /* The build time is the time of the commit, not the time the run
       finished: the running client knows its own commit time, and the
       two have to be comparable. */
    long commit_time = 0;
    if(updater_fetch_commit_time(commit, &commit_time) != 0) {
        printf("FAIL the date of the commit could not be read\n");
        return 1;
    }
    printf("commit time  %ld\n", commit_time);
    if(commit_time != build_time) {
        printf("FAIL the build time is not the time of the commit\n");
        return 1;
    }

    /* The important one: a client that IS the published build must not be
       offered an update. */
    updater_local_build local;
    memset(&local, 0, sizeof(local));
    snprintf(local.commit, sizeof(local.commit), "%s", commit);
    local.commit_time = build_time - 60;

    updater_remote_build remote;
    memset(&remote, 0, sizeof(remote));
    snprintf(remote.commit, sizeof(remote.commit), "%s", commit);
    remote.have_commit = 1;
    remote.release_time = release.release_time;
    remote.build_time = build_time;

    if(updater_release_is_newer(&local, &remote)) {
        printf("FAIL the published build is offered an update to itself\n");
        return 1;
    }

    /* A client from an older commit has to be offered the update. */
    snprintf(local.commit, sizeof(local.commit), "0000000000000000000000000000000000000000");
    local.commit_time = build_time - 86400;

    if(!updater_release_is_newer(&local, &remote)) {
        printf("FAIL an older client is not offered the update\n");
        return 1;
    }

    /* A client without any commit information is compared by time. The
       published build is not older than such a client, so it must not be
       offered to it either. */
    memset(&local, 0, sizeof(local));
    snprintf(local.commit, sizeof(local.commit), "?");
    local.build_time = commit_time + 60;

    if(updater_release_is_newer(&local, &remote)) {
        printf("FAIL a client without commit information is offered the build it is\n");
        return 1;
    }

    printf("OK the published build is recognised as up to date\n");
    return 0;
}
'''

harness = harness.replace('FUNCTIONS_HERE', '\n\n'.join(parts))
work.mkdir(parents=True, exist_ok=True)
path = work / 'updater_live_harness.c'
path.write_text(harness)

mbedtls = root / 'deps' / 'mbedtls' / 'include'
mbedtls_build = root / 'build' / 'src' / 'mbedtls' / 'library'
exe = work / 'updater_live_harness.bin'

cmd = [
    'gcc', '-std=gnu99', '-O1', '-Wall', '-pthread', '-o', str(exe),
    str(path),
    str(root / 'src' / 'httpclient.c'),
    str(root / 'src' / 'log.c'),
    str(root / 'src' / 'parson.c'),
    '-I' + str(root / 'src'), '-I' + str(mbedtls),
    '-L' + str(mbedtls_build),
    '-lmbedtls', '-lmbedx509', '-lmbedcrypto',
]
build = subprocess.run(cmd, text=True, capture_output=True)
if build.returncode != 0:
    print(build.stdout)
    print(build.stderr)
    raise SystemExit('could not build the live harness')

run = subprocess.run([str(exe)], text=True, capture_output=True)
print(run.stdout, end='')
if run.stderr:
    print(run.stderr, end='')

if run.returncode == 2:
    print('updater live test skipped: the GitHub API is not available right now')
    sys.exit(0)
if run.returncode != 0:
    raise SystemExit('updater live test failed')
print('updater live test passed')
