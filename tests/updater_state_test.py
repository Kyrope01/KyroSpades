"""Exercise the real update-check state machine, including failed rechecks.

A parsed release is not automatically an update. In particular, an up-to-date
client must not become outdated merely because the next network request fails.
"""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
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


remote_identity = extract('static int updater_fetch_remote_commit')
run_update = extract('static void updater_run_update')

# A partially successful release run must be considered, but an unrelated
# workflow must never supply the build identity.
assert 'status=completed' in remote_identity
assert 'status=success' not in remote_identity
assert 'Build KS Win Linux Mac Android' in remote_identity and 'release_workflow' in remote_identity
assert 'fallback_commit' not in remote_identity
# Installation must recheck offerability, not merely that a URL was cached.
assert 'int offerable = updater_release_offerable;' in run_update
assert 'if(!known || !offerable || !release.download_url[0])' in run_update

parts = [
    extract('static char updater_ascii_lower'),
    extract('static int updater_contains_ci'),
    extract('static int updater_equals_ci'),
    extract('static void updater_set_state'),
    extract('static void updater_mark_installed'),
    extract('int updater_release_is_newer'),
    extract('static void updater_run_check'),
]

harness = r'''
#include <stdio.h>
#include <string.h>
#include <pthread.h>
#include "updater.h"

struct updater_release {
        char asset_name[256];
        char download_url[1024];
        char sha256[65];
        long long size;
        long release_time;
};

static pthread_mutex_t updater_lock = PTHREAD_MUTEX_INITIALIZER;
static updater_status updater_current;
static struct updater_release updater_release_info;
static int updater_release_known;
static int updater_release_offerable;
static char updater_installed_digest[80];
static updater_local_build updater_local;

static int fetch_fails, lookup_fails;
static long mock_release_time, mock_remote_build_time;
static char mock_remote_commit[64];

static void log_info(const char* fmt, ...) { (void)fmt; }

static int updater_fetch_release(struct updater_release* release, char* err, size_t err_size)
{
        memset(release, 0, sizeof(*release));
        if(fetch_fails) {
                snprintf(err, err_size, "mock network failure");
                return -1;
        }
        snprintf(release->asset_name, sizeof(release->asset_name), "KyroSpades.Linux.zip");
        snprintf(release->download_url, sizeof(release->download_url), "https://example.invalid/update.zip");
        snprintf(release->sha256, sizeof(release->sha256), "digest");
        release->size = 123;
        release->release_time = mock_release_time;
        return 0;
}

static int updater_lookup_remote_commit(long release_time, const char* asset, const char* digest,
                                        char* out_commit, size_t out_size, long* out_build_time)
{
        (void)release_time; (void)asset; (void)digest;
        if(lookup_fails)
                return -1;
        snprintf(out_commit, out_size, "%s", mock_remote_commit);
        if(out_build_time)
                *out_build_time = mock_remote_build_time;
        return 0;
}

FUNCTIONS_HERE

static int failures;

static void check_int(const char* name, int got, int want)
{
        int ok = got == want;
        printf("  %-62s %s\n", name, ok ? "ok" : "FAIL");
        if(!ok) {
                printf("      got %d, want %d\n", got, want);
                failures++;
        }
}

static void reset_scenario(void)
{
        memset(&updater_current, 0, sizeof(updater_current));
        memset(&updater_release_info, 0, sizeof(updater_release_info));
        memset(&updater_local, 0, sizeof(updater_local));
        updater_release_known = 0;
        updater_release_offerable = 0;
        updater_installed_digest[0] = 0;
        fetch_fails = lookup_fails = 0;
        mock_release_time = 300;
        mock_remote_build_time = 200;
        snprintf(mock_remote_commit, sizeof(mock_remote_commit), "remote");
        snprintf(updater_local.commit, sizeof(updater_local.commit), "local");
        updater_local.commit_time = 100;
        updater_local.build_time = 100;
}

int main(void)
{
        /* The current release was produced by a failed overall run with a
           successful release job. The lookup itself is covered by the source
           checks above and updater_live_test; this is the resulting state. */
        reset_scenario();
        snprintf(updater_local.commit, sizeof(updater_local.commit), "same");
        snprintf(mock_remote_commit, sizeof(mock_remote_commit), "same");
        mock_remote_build_time = 100;
        updater_run_check();
        check_int("same commit starts up to date", updater_current.state, UPDATER_UP_TO_DATE);
        check_int("same commit is not offered", updater_current.has_update, 0);
        check_int("same commit is not offerable", updater_release_offerable, 0);

        fetch_fails = 1;
        updater_run_check();
        check_int("failed recheck does not invent an update", updater_current.state, UPDATER_FAILED);
        check_int("failed recheck keeps update hidden", updater_current.has_update, 0);
        check_int("failed recheck keeps release unofferable", updater_release_offerable, 0);

        /* A previously verified update remains usable through a later network
           failure, because that decision was already established. */
        reset_scenario();
        updater_run_check();
        check_int("newer remote commit is available", updater_current.state, UPDATER_AVAILABLE);
        check_int("newer remote commit is offerable", updater_release_offerable, 1);
        fetch_fails = 1;
        updater_run_check();
        check_int("verified update survives failed recheck", updater_current.state, UPDATER_AVAILABLE);
        check_int("verified update stays offerable", updater_release_offerable, 1);

        /* A local development build newer than the release must not be
           downgraded after a transient failure either. */
        reset_scenario();
        updater_local.commit_time = 300;
        mock_remote_build_time = 200;
        mock_release_time = 250;
        updater_run_check();
        check_int("newer local build starts up to date", updater_current.state, UPDATER_UP_TO_DATE);
        fetch_fails = 1;
        updater_run_check();
        check_int("newer local build is not downgraded", updater_current.has_update, 0);

        /* Without the remote commit, a publication timestamp cannot tell an
           identified client apart from the build it is already running. */
        reset_scenario();
        lookup_fails = 1;
        updater_run_check();
        check_int("unknown remote identity fails safely", updater_current.state, UPDATER_FAILED);
        check_int("unknown remote identity is not offered", updater_current.has_update, 0);
        check_int("unknown remote identity is not offerable", updater_release_offerable, 0);

        /* Builds without any git identity retain the documented timestamp
           fallback; there is no same-commit comparison available for them. */
        reset_scenario();
        lookup_fails = 1;
        snprintf(updater_local.commit, sizeof(updater_local.commit), "?");
        updater_local.commit_time = 0;
        updater_run_check();
        check_int("unidentified local build can use timestamp", updater_current.state, UPDATER_AVAILABLE);

        /* The in-memory installed digest is sufficient to suppress the same
           release even while its remote commit cannot be looked up. */
        reset_scenario();
        lookup_fails = 1;
        updater_mark_installed("digest");
        updater_run_check();
        check_int("installed digest needs no remote identity", updater_current.state, UPDATER_UP_TO_DATE);
        check_int("installed digest is not offered", updater_current.has_update, 0);

        return failures ? 1 : 0;
}
'''

harness = harness.replace('FUNCTIONS_HERE', '\n\n'.join(parts))
with tempfile.TemporaryDirectory() as d:
    p = Path(d)
    c = p / 'updater_state.c'
    exe = p / 'updater_state'
    c.write_text(harness)
    subprocess.run(['gcc', '-std=gnu99', '-O1', '-Wall', '-Wextra', '-pthread',
                    '-I' + str(root / 'src'), str(c), '-o', str(exe)], check=True)
    r = subprocess.run([str(exe)], text=True, capture_output=True)
    print(r.stdout, end='')
    if r.stderr:
        print(r.stderr, end='')
    if r.returncode != 0:
        raise SystemExit('updater state test failed')

print('updater_state_test: state transitions and source constraints passed')
