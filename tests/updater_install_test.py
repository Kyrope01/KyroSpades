"""The install has to replace the running client and start the new one.

The desktop builds are archives: they are unpacked and the files are put
in place of the ones that are already there. The hardest part of that is
the client itself -- the running program cannot simply be overwritten,
because the operating system refuses to write over a program that is
being executed (Windows) or refuses to write over one that is running
(Linux, "text file busy").

The test therefore runs the real install code:

  * the harness is the "running client", so the install really does have
    to replace a program that is being executed,
  * the new client is a small script that writes down how it was started,
    so the test can see that the new client was really started and that
    it was started with "--updated",
  * the files of the archive are checked one by one afterwards.

The functions are taken from the real source: the source is run through
the C preprocessor first (so the branches that belong to another
operating system are gone), and the functions are cut out of the result.

Run: python3 tests/updater_install_test.py
"""
import os
import shutil
import stat
import subprocess
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
work = Path(tempfile.mkdtemp(prefix='kyro_install_test_'))

# The updater is compiled for Linux here, so the branches of the other
# operating systems have to be gone before the functions can be cut out.
# The preprocessor is the one of the compiler, so the result is exactly
# what a Linux build sees.
STUB_COMMON = '/* the platform macros are not needed here */\n'
STUB_WINDOW = """
#ifndef STUB_WINDOW_H
#define STUB_WINDOW_H
#include <stddef.h>
void window_install_apk(const char* path);
void window_open_url(const char* url);
#endif
"""


def preprocess(name):
    """Runs the C preprocessor over a source file of the game."""
    pre = work / 'pre'
    pre.mkdir(exist_ok=True)
    (pre / name).write_text((root / 'src' / name).read_text())
    (pre / 'common.h').write_text(STUB_COMMON)
    (pre / 'window.h').write_text(STUB_WINDOW)
    out = pre / (name + '.i')
    subprocess.run(
        ['gcc', '-E', '-P', '-I' + str(pre), '-I' + str(root / 'src'),
         str(pre / name), '-o', str(out)],
        check=True,
    )
    return out.read_text()


def extract(text, name):
    """Pulls a function out of the preprocessed source, braces included.

    The declaration and the definition of a function have the same name,
    so the one that is followed by a body is the one that is wanted.
    """
    needle = name + '('
    position = 0
    while True:
        start = text.find(needle, position)
        if start < 0:
            raise ValueError(f'could not find {name} in the source')
        position = start + 1

        # the end of the parameter list
        depth = 1
        i = start + len(needle)
        while i < len(text) and depth > 0:
            if text[i] == '(':
                depth += 1
            elif text[i] == ')':
                depth -= 1
            i += 1
        while i < len(text) and text[i] in ' \t\r\n':
            i += 1
        if i >= len(text) or text[i] != '{':
            continue

        line_start = text.rindex('\n', 0, start) + 1
        brace = i
        depth = 0
        while True:
            if text[brace] == '{':
                depth += 1
            elif text[brace] == '}':
                depth -= 1
                if depth == 0:
                    break
            brace += 1
        return text[line_start:brace + 1]


updater_source = preprocess('updater.c')
file_source = preprocess('file.c')

parts = [
    extract(updater_source, 'static int updater_executable_path'),
    extract(updater_source, 'static int updater_install_directory'),
    extract(updater_source, 'static int updater_staged_root'),
    extract(updater_source, 'static int updater_join_path'),
    extract(updater_source, 'static int updater_path_with_suffix'),
    extract(updater_source, 'static int updater_copy_file'),
    extract(updater_source, 'static int updater_replace_file'),
    extract(updater_source, 'static void updater_make_directory'),
    extract(updater_source, 'static int updater_make_directory_tree'),
    extract(updater_source, 'static int updater_remove_tree'),
    extract(updater_source, 'static int updater_copy_tree'),
    extract(updater_source, 'static void updater_walk_staged'),
    extract(updater_source, 'static void updater_backup_discard_visit'),
    extract(updater_source, 'static void updater_backup_restore_visit'),
    extract(updater_source, 'static void updater_backups_discard'),
    extract(updater_source, 'static void updater_backups_restore'),
    extract(updater_source, 'static void updater_prune_unused'),
    extract(updater_source, 'static int updater_install_linux'),
    extract(file_source, 'int file_dir_exists'),
    extract(file_source, 'int file_exists'),
]

harness = r'''
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <dirent.h>
#include <limits.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

int file_dir_exists(const char* path);
int file_exists(const char* name);

typedef void (*updater_visit_fn)(void* user, const char* destination);

FUNCTIONS_HERE

int main(int argc, char** argv) {
    if(argc < 2) {
        fprintf(stderr, "usage: harness <staged-root> | --root <staging> | --tree <path>\n");
        return 2;
    }

    if(!strcmp(argv[1], "--root")) {
        if(argc < 3) return 2;
        char out[1024];
        if(updater_staged_root(argv[2], out, sizeof(out)) != 0)
            return 1;
        printf("root=%s\n", out);
        return 0;
    }

    if(!strcmp(argv[1], "--tree")) {
        if(argc < 3) return 2;
        int result = updater_make_directory_tree(argv[2]);
        printf("tree=%d\n", result);
        return result ? 1 : 0;
    }

    char err[512] = {0};
    int result = updater_install_linux(argv[1], err, sizeof(err));
    fprintf(stderr, "install=%d err=%s\n", result, err);
    return result ? 1 : 0;
}
'''

harness_path = work / 'harness.c'
harness_path.write_text(harness.replace('FUNCTIONS_HERE', '\n\n'.join(parts)))

failures = []


def report(name, ok, detail=''):
    print(f'  {name:<58} {"ok" if ok else "FAIL"}')
    if not ok:
        if detail:
            print(f'      {detail}')
        failures.append(name)


def compile_harness(destination):
    subprocess.run(
        ['gcc', '-std=gnu99', '-O1', '-Wall', '-o', str(destination),
         str(harness_path),
         '-I' + str(root / 'src')],
        check=True,
    )


# ── the staging area is created when it does not exist ────────────────────
print('updater install: the staging area is created')

tree_dir = work / 'tree_area'
compile_harness(work / 'harness_tree')
r = subprocess.run(
    [str(work / 'harness_tree'), '--tree', str(tree_dir / 'cache' / 'update')],
    text=True, capture_output=True, timeout=60)
report('the tree is created', r.returncode == 0, r.stdout + r.stderr)
report('  the first level exists', (tree_dir / 'cache').is_dir())
report('  the last level exists', (tree_dir / 'cache' / 'update').is_dir())

# ── the real install ──────────────────────────────────────────────────────
print('updater install: the running client is replaced and started again')

install_dir = work / 'install'
install_dir.mkdir()
marker = work / 'marker.txt'

# The new client: a script that writes down how it was started.
new_client = f'''#!/bin/sh
printf '%s\\n' "$1" > "{marker}"
printf 'the new client is running\\n'
exit 0
'''

staged = work / 'staging' / 'KyroSpades'
(staged / 'lib').mkdir(parents=True)
(staged / 'maps').mkdir(parents=True)

client_path = staged / 'client'
client_path.write_text(new_client)
client_path.chmod(0o755)

(staged / 'lib' / 'libexample.so').write_bytes(b'\x7fELF fake library\n')
(staged / 'maps' / 'example.map').write_text('map contents\n')
os.symlink('lib/libexample.so', staged / 'lib' / 'libexample-link.so')

# The client that is "running" during the test is the harness itself.
compile_harness(install_dir / 'client')

r = subprocess.run([str(install_dir / 'client'), str(staged)],
                   text=True, capture_output=True, timeout=60)

report('the install succeeds', r.returncode == 0, r.stdout + r.stderr)
report('  the new client was started', marker.exists(),
       'no marker file was written')
if marker.exists():
    report('  it was started with --updated', marker.read_text().strip() == '--updated',
           repr(marker.read_text()))
    report('  the old client really exited', 'install=0' not in r.stderr,
           r.stderr)

report('the new client is in place', (install_dir / 'client').exists())
if (install_dir / 'client').exists():
    mode = (install_dir / 'client').stat().st_mode
    report('  it can be executed', bool(mode & stat.S_IXUSR), oct(mode))

library = install_dir / 'lib' / 'libexample.so'
report('the library was copied',
       library.read_bytes() == b'\x7fELF fake library\n' if library.exists() else False)
map_file = install_dir / 'maps' / 'example.map'
report('the map was copied',
       map_file.read_text() == 'map contents\n' if map_file.exists() else False)

link = install_dir / 'lib' / 'libexample-link.so'
report('the link was copied as a link', link.is_symlink())
if link.is_symlink():
    report('  it points at the same place', os.readlink(link) == 'lib/libexample.so',
           os.readlink(link))

# ── a missing archive is an error, and nothing is started ─────────────────
print('updater install: a broken archive changes nothing')

broken_dir = work / 'install_broken'
broken_dir.mkdir()
compile_harness(broken_dir / 'client')
before = (broken_dir / 'client').read_bytes()
r = subprocess.run([str(broken_dir / 'client'), str(work / 'does_not_exist')],
                   text=True, capture_output=True, timeout=60)
report('the install fails', r.returncode != 0, r.stdout + r.stderr)
report('  it says why', 'install=-1' in r.stderr, r.stderr)
report('  the running client was left alone',
       (broken_dir / 'client').read_bytes() == before)

# ── a failed copy is rolled back ──────────────────────────────────────────
print('updater install: a failing copy restores what it replaced')

rollback_dir = work / 'install_rollback'
(rollback_dir / 'resources').mkdir(parents=True)
compile_harness(rollback_dir / 'client')
(rollback_dir / 'resources' / 'asset_a.bin').write_bytes(b'old a')
(rollback_dir / 'resources' / 'asset_b.bin').write_bytes(b'old b')
(rollback_dir / 'resources' / 'asset_c.bin').write_bytes(b'old c')

rollback_staged = work / 'staging_rollback' / 'KyroSpades'
(rollback_staged / 'resources').mkdir(parents=True)
(rollback_staged / 'client').write_text(new_client)
(rollback_staged / 'client').chmod(0o755)
for name in ('asset_a.bin', 'asset_b.bin', 'asset_c.bin'):
    (rollback_staged / 'resources' / name).write_bytes(b'new ' + name.encode())
# A directory sitting where the temporary file of asset_b goes makes the
# replacement of that one file fail after others were already copied.
(rollback_dir / 'resources' / 'asset_b.bin.new').mkdir()

r = subprocess.run([str(rollback_dir / 'client'), str(rollback_staged)],
                   text=True, capture_output=True, timeout=60)
report('the install fails', r.returncode != 0, r.stdout + r.stderr)
for name in ('asset_a.bin', 'asset_b.bin', 'asset_c.bin'):
    path = rollback_dir / 'resources' / name
    report(f'  {name} is still the old file',
           path.exists() and path.read_bytes().startswith(b'old '),
           path.read_bytes() if path.exists() else 'missing')
leftovers = [p.name for p in (rollback_dir / 'resources').iterdir() if p.name.endswith('.prev')]
report('  no rollback copies are left behind', not leftovers, str(leftovers))

# ── the new build drops assets it no longer ships ─────────────────────────
print('updater install: files the new build no longer ships are removed')

prune_dir = work / 'install_prune'
(prune_dir / 'resources').mkdir(parents=True)
(prune_dir / 'maps').mkdir(parents=True)
compile_harness(prune_dir / 'client')
(prune_dir / 'resources' / 'renamed_old.png').write_bytes(b'stale asset')
(prune_dir / 'resources' / 'kept.png').write_bytes(b'old kept')
(prune_dir / 'config.ini').write_text('player settings')
(prune_dir / 'logs').mkdir()
(prune_dir / 'logs' / 'game.log').write_text('log')

prune_staged = work / 'staging_prune' / 'KyroSpades'
(prune_staged / 'resources').mkdir(parents=True)
(prune_staged / 'client').write_text(new_client)
(prune_staged / 'client').chmod(0o755)
(prune_staged / 'resources' / 'kept.png').write_bytes(b'new kept')

r = subprocess.run([str(prune_dir / 'client'), str(prune_staged)],
                   text=True, capture_output=True, timeout=60)
report('the install succeeds', r.returncode == 0, r.stdout + r.stderr)
report('  the stale resource is gone',
       not (prune_dir / 'resources' / 'renamed_old.png').exists())
report('  the shipped resource is updated',
       (prune_dir / 'resources' / 'kept.png').read_bytes() == b'new kept')
report('  the player config is untouched',
       (prune_dir / 'config.ini').read_text() == 'player settings')
report('  the logs are untouched',
       (prune_dir / 'logs' / 'game.log').read_text() == 'log')
report('  nothing outside resources/lib is pruned',
       (prune_dir / 'config.ini').exists() and (prune_dir / 'logs').is_dir())

# ── the staged root is found ──────────────────────────────────────────────
print('updater install: the unpacked archive is found')

staged_root = work / 'staging_root'
(staged_root / 'KyroSpades').mkdir(parents=True)
app_root = work / 'staging_app'
(app_root / 'KyroSpades.app').mkdir(parents=True)

check_root = work / 'harness_root'
compile_harness(check_root)
r = subprocess.run([str(check_root), '--root', str(staged_root)], text=True,
                   capture_output=True, timeout=60)
report('the KyroSpades directory is found', 'root=' in r.stdout, r.stdout + r.stderr)
if 'root=' in r.stdout:
    report('  it is the right one', r.stdout.strip().endswith('KyroSpades'), r.stdout)

r = subprocess.run([str(check_root), '--root', str(app_root)], text=True,
                   capture_output=True, timeout=60)
if 'root=' in r.stdout:
    report('the app bundle is found', r.stdout.strip().endswith('KyroSpades.app'), r.stdout)
else:
    report('the app bundle is found', False, r.stdout + r.stderr)

shutil.rmtree(work, ignore_errors=True)

if failures:
    raise SystemExit(f'updater install test failed: {len(failures)} check(s)')
print('updater install: every check passed')
