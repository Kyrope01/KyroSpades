"""Release workflow invariants.

A broken Linux bundle (the release zip relying on the user's system for
libglfw/libGLEW/libenet/libdeflate/libpulse) is a silent failure: CI is green,
the build is fine, and the published artifact still does not run. The stable
updater also needs every self-updating platform to come from the same run;
publishing a partial release can offer a stale binary as the new one. These
checks pin the guards so a later edit cannot reintroduce either problem.
"""
from pathlib import Path
import yaml

root = Path(__file__).resolve().parents[1]
workflows = sorted((root / '.github/workflows').glob('Build KS*.yml'))
assert workflows, 'no build workflows found'

RELEASE_JOBS = 0
for path in workflows:
    wf = yaml.safe_load(path.read_text())
    jobs = wf['jobs']
    assert 'release' in jobs, f'{path.name}: no release job'

    release = jobs['release']
    RELEASE_JOBS += 1

    # The job must reach validation even after a failed optional platform;
    # the production check below refuses an incomplete auto-update release.
    assert 'if' in release and '!cancelled()' in release['if'], \
        f'{path.name}: release job cannot validate a partially failed run'
    for dep in ('build', 'build-android', 'build-ios'):
        assert dep in release['needs'], f'{path.name}: release needs {dep}'

    steps = release['steps']
    upload = [s for s in steps if str(s.get('uses', '')).startswith('softprops/action-gh-release')][0]
    files = upload['with']['files']
    # globs: a platform that failed to build is omitted, not a hard failure
    assert 'release-artifacts/*.zip' in files, f'{path.name}: release files are not globs'
    assert 'release-artifacts/*.apk' in files
    assert 'release-artifacts/*.ipa' in files
    assert 'release-artifacts/KyroSpades' not in files, \
        f'{path.name}: release still lists per-platform filenames'

    check = [s for s in steps if s.get('name') == 'Check what was built']
    assert check, f'{path.name}: no artifact validation step'
    if path.name == 'Build KS Win Linux Mac Android.yml':
        # A failed iOS build is optional, but all four platforms that can
        # self-install must be present from this run or nothing is published.
        for asset in ('KyroSpades Windows.zip', 'KyroSpades Linux.zip',
                      'KyroSpades MacOS.zip', 'KyroSpades Android arm64-v8a.apk'):
            assert asset in check[0]['run'], f'{path.name}: {asset} is not required'
        assert 'refusing to publish a partial update' in check[0]['run']
        assert 'missing' in check[0]['run'] and 'exit 1' in check[0]['run']
    else:
        assert 'refusing to publish an empty release' in check[0]['run'], \
            f'{path.name}: no empty-release guard'

    build_steps = jobs['build']['steps']
    names = [s.get('name') for s in build_steps]

    linux = [s for s in build_steps if s.get('name') == 'Bundle shared libraries (Linux)'][0]['run']
    # the bundle must seed from the client itself, not only from av* libraries
    assert 'for f in client lib/*.so*' in linux, \
        f'{path.name}: Linux bundler still only walks lib/, missing the client'
    # and it must verify what it bundled instead of trusting the runner
    assert 'unbundled' in linux and 'exit 1' in linux, \
        f'{path.name}: Linux bundle has no completeness check'
    # the baseline list must name the host GL stack exactly; libGL*.so.* also
    # matches libGLEW and would silently drop it from the bundle
    assert '*/libGL.so.*' in linux, f'{path.name}: explicit libGL exclusion missing'
    assert '*/libGL*.so.*' not in linux, \
        f'{path.name}: libGL*.so.* pattern matches libGLEW and drops it from the bundle'
    # case patterns must be inline: a '|' inside a variable is literal
    assert 'baseline=' not in linux, \
        f'{path.name}: baseline patterns in a variable are literal in case statements'

    win = [s for s in build_steps if s.get('name') == 'Bundle DLLs (Windows)'][0]['run']
    assert 'is not bundled' in win and 'exit 1' in win, \
        f'{path.name}: Windows DLL bundle has no completeness check'
    assert 'xargs -r' in win, f'{path.name}: Windows bundler does not skip empty input'

# --- upstream sync: one composite action, no backup/restore dance, no sed ----
action = root / '.github/actions/upstream-sync/action.yml'
assert action.exists(), 'upstream sync composite action missing'
act = yaml.safe_load(action.read_text())
assert act['runs']['using'] == 'composite'
script = act['runs']['steps'][0]['run']
assert 'Already up to date' in script, 'action has no up-to-date fast path'
assert 'git merge upstream/main' in script, 'action does not merge upstream'
assert 'merge --abort' in script, 'action does not handle conflicts'
# the merge result must be kept: the old dance backed up src/, merged, then
# restored the fork's copy, so upstream changes could never reach the build
assert 'ks-backup' not in script and 'rm -rf src' not in script

for path in workflows:
    text = path.read_text()
    assert 'uses: ./.github/actions/upstream-sync' in text, \
        f'{path.name}: inline sync step instead of the composite action'
    assert 'ks-backup-src' not in text and 'rm -rf src' not in text, \
        f'{path.name}: backup/restore dance that discards the merged tree'
    # the source already carries every include these sed steps injected
    assert 'sed -i' not in text, \
        f'{path.name}: CI still patches the source in place with sed'

print(f'release_workflow_test: {RELEASE_JOBS} workflows pinned, sync action pinned')