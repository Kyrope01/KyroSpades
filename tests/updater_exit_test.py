"""The update worker must not end the game by itself.

When the update was applied, the game has to close: on Windows the new
client is already running, and on macOS a helper is waiting for this
process to go away.

The worker thread must not call exit() for that. exit() runs the cleanup
handlers on the thread that called it, and the worker is not the thread
that draws the picture -- so the game would be taken apart while it is
being drawn, and two threads calling exit() at the same time would run
the cleanup twice.

So the worker only asks, and the main loop closes the game the normal
way.

Run: python3 tests/updater_exit_test.py
"""
import re
import shutil
import subprocess
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
work = Path(tempfile.mkdtemp(prefix='kyro_exit_test_'))

# The updater is compiled for Linux here, so the branches of the other
# operating systems have to be gone before the functions can be cut out.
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
    """Pulls a function out of the preprocessed source, braces included."""
    needle = name + '('
    position = 0
    while True:
        start = text.find(needle, position)
        if start < 0:
            raise ValueError(f'could not find {name} in the source')
        position = start + 1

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

parts = [
    extract(updater_source, 'void updater_request_exit'),
    extract(updater_source, 'int updater_exit_requested'),
]

harness = r'''
#include <stdio.h>
#include <string.h>
#include <pthread.h>

static pthread_mutex_t updater_lock = PTHREAD_MUTEX_INITIALIZER;
static int updater_exit_wanted = 0;

FUNCTIONS_HERE

static int failures;

static void check_int(const char* name, int got, int want) {
    int ok = got == want;
    printf("  %-52s %-8s %s\n", name, ok ? "ok" : "FAIL", ok ? "" : "MISMATCH");
    if(!ok) failures++;
}

/* The flag is read by the main thread while the worker sets it, so it has
   to be safe to read it from another thread. */
static void* reader(void* argument) {
    (void) argument;
    check_int("the request is seen from another thread", updater_exit_requested(), 1);
    return NULL;
}

int main(void) {
    check_int("the game is not asked to close at the start", updater_exit_requested(), 0);

    updater_request_exit();
    check_int("the game is asked to close", updater_exit_requested(), 1);

    pthread_t thread;
    if(pthread_create(&thread, NULL, reader, NULL) != 0) {
        fprintf(stderr, "could not start the reader thread\n");
        return 1;
    }
    pthread_join(thread, NULL);

    return failures ? 1 : 0;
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


print('updater: the worker asks the game to close, it does not close it')

exe = work / 'harness.bin'
subprocess.run(
    ['gcc', '-std=gnu99', '-O1', '-Wall', '-pthread', '-o', str(exe),
     str(harness_path)],
    check=True,
)
r = subprocess.run([str(exe)], text=True, capture_output=True)
print(r.stdout, end='')
if r.stderr:
    print(r.stderr, end='')
report('the request works', r.returncode == 0, r.stdout + r.stderr)

# ── the worker never ends the game by itself ──────────────────────────────
# exit() would run the cleanup handlers on the worker thread while the main
# thread is still drawing the picture. The _exit() of the macOS helper is a
# different thing: it is called between fork() and execv(), where only the
# async-signal-safe calls are allowed.
source_text = (root / 'src' / 'updater.c').read_text()
calls = [line.strip() for line in source_text.split('\n')
         if re.search(r'(?<![A-Za-z0-9_])exit\s*\(', line)]
report('the updater does not call exit()', not calls, str(calls))

shutil.rmtree(work, ignore_errors=True)

if failures:
    raise SystemExit(f'updater exit test failed: {len(failures)} check(s)')
print('updater: every check passed')
