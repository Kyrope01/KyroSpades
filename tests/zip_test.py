"""The updater unpacks the release archive with src/zip.c.

Two things have to hold:

  * a normal archive comes out with its contents, its directory structure
    and its file permissions intact, and
  * an archive cannot write outside the directory it is unpacked into.
    The archive comes from the network, so a "..", an absolute path or a
    symlink that points outside must not let a file land somewhere else
    on the disk.

This builds the archives with Python's zipfile and unpacks them with the
real src/zip.c.

Run: python3 tests/zip_test.py
"""
import os
import shutil
import stat
import subprocess
import tempfile
import zipfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
work = Path(tempfile.mkdtemp(prefix='kyro_zip_test_'))

harness = r'''
#include <stdio.h>
#include <string.h>

#include "zip.h"

int main(int argc, char** argv) {
    if(argc < 3) {
        fprintf(stderr, "usage: harness <archive> <destination>\n");
        return 2;
    }
    char err[512] = {0};
    int result = zip_extract(argv[1], argv[2], err, sizeof(err));
    printf("result=%d\n", result);
    if(result != 0)
        printf("error=%s\n", err);
    return result == 0 ? 0 : 1;
}
'''

harness_path = work / 'harness.c'
harness_path.write_text(harness)
exe = work / 'harness.bin'
subprocess.run(
    ['gcc', '-std=gnu99', '-O1', '-Wall', '-o', str(exe),
     str(harness_path), str(root / 'src' / 'zip.c'),
     '-I' + str(root / 'src'), '-I' + str(root / 'deps'), '-ldeflate'],
    check=True,
)

failures = []


def report(name, ok, detail=''):
    print(f'  {name:<58} {"ok" if ok else "FAIL"}')
    if not ok:
        if detail:
            print(f'      {detail}')
        failures.append(name)


def extract(archive, destination):
    destination.mkdir(parents=True, exist_ok=True)
    r = subprocess.run([str(exe), str(archive), str(destination)],
                       text=True, capture_output=True)
    return r.returncode, r.stdout + r.stderr


print('zip: the release archive unpacks, and it cannot escape its directory')

# ── a normal archive ─────────────────────────────────────────────────────
archive = work / 'normal.zip'
with zipfile.ZipFile(archive, 'w') as z:
    z.writestr(zipfile.ZipInfo('hello.txt'), 'hello world\n', zipfile.ZIP_STORED)
    z.writestr(zipfile.ZipInfo('dir/nested.txt'), 'nested\n', zipfile.ZIP_DEFLATED)
    z.writestr(zipfile.ZipInfo('dir/deeper/leaf.bin'), b'\x00\x01\x02\x03', zipfile.ZIP_DEFLATED)

dest = work / 'normal_out'
code, out = extract(archive, dest)
report('a normal archive unpacks', code == 0, out)
report('  the stored file has its contents', (dest / 'hello.txt').is_file() and
       (dest / 'hello.txt').read_text() == 'hello world\n')
report('  the deflated file has its contents', (dest / 'dir' / 'nested.txt').is_file() and
       (dest / 'dir' / 'nested.txt').read_text() == 'nested\n')
report('  the nested directory exists', (dest / 'dir' / 'deeper' / 'leaf.bin').read_bytes() == b'\x00\x01\x02\x03')

# ── permissions ──────────────────────────────────────────────────────────
archive = work / 'modes.zip'
with zipfile.ZipFile(archive, 'w') as z:
    info = zipfile.ZipInfo('client')
    info.external_attr = (0o100755 << 16)
    z.writestr(info, '#!/bin/sh\n', zipfile.ZIP_STORED)
    plain = zipfile.ZipInfo('readme.txt')
    plain.external_attr = (0o100644 << 16)
    z.writestr(plain, 'text\n', zipfile.ZIP_STORED)

dest = work / 'modes_out'
code, out = extract(archive, dest)
report('an archive with modes unpacks', code == 0, out)
if sys_platform := os.name:
    mode = stat.S_IMODE((dest / 'client').stat().st_mode) if (dest / 'client').exists() else 0
    report('  the executable bit survives', mode & stat.S_IXUSR != 0, f'mode {mode:o}')

# ── path traversal ───────────────────────────────────────────────────────
escape = work / 'escape.txt'
if escape.exists():
    escape.unlink()

archive = work / 'traversal.zip'
with zipfile.ZipFile(archive, 'w') as z:
    z.writestr(zipfile.ZipInfo('../escape.txt'), 'pwned\n', zipfile.ZIP_STORED)

dest = work / 'traversal_out'
code, out = extract(archive, dest)
report('an archive with ".." is refused', code != 0, out)
report('  nothing was written outside the destination', not escape.exists())

archive = work / 'absolute.zip'
absolute = work / 'absolute_escape.txt'
with zipfile.ZipFile(archive, 'w') as z:
    z.writestr(zipfile.ZipInfo(str(absolute)), 'pwned\n', zipfile.ZIP_STORED)

dest = work / 'absolute_out'
code, out = extract(archive, dest)
report('an archive with an absolute path is refused', code != 0, out)
report('  nothing was written to the absolute path', not absolute.exists())

# ── a symlink that points out of the destination ─────────────────────────
outside = work / 'outside'
outside.mkdir(exist_ok=True)
victim = outside / 'victim.txt'
victim.write_text('original\n')

archive = work / 'symlink.zip'
with zipfile.ZipFile(archive, 'w') as z:
    link = zipfile.ZipInfo('link')
    link.external_attr = (0o120777 << 16)          # a symlink
    z.writestr(link, str(outside), zipfile.ZIP_STORED)
    z.writestr(zipfile.ZipInfo('link/victim.txt'), 'pwned\n', zipfile.ZIP_STORED)

dest = work / 'symlink_out'
code, out = extract(archive, dest)
report('an archive with a symlink out of the tree is refused', code != 0, out)
report('  the file outside the destination is untouched',
       victim.read_text() == 'original\n',
       f'victim now says: {victim.read_text()!r}')

# ── a symlink that stays inside the destination ──────────────────────────
# The macOS bundle is zipped with `zip -9r`, which stores the framework
# symlinks as symlinks. Those have to survive the extraction.
archive = work / 'goodlink.zip'
with zipfile.ZipFile(archive, 'w') as z:
    z.writestr(zipfile.ZipInfo('Versions/A/real.txt'), 'real\n', zipfile.ZIP_STORED)
    link = zipfile.ZipInfo('Versions/Current')
    link.external_attr = (0o120777 << 16)
    z.writestr(link, 'A', zipfile.ZIP_STORED)

dest = work / 'goodlink_out'
code, out = extract(archive, dest)
report('a symlink inside the tree is accepted', code == 0, out)
report('  the link was created', (dest / 'Versions' / 'Current').is_symlink())
report('  the link points at the right place',
       os.readlink(dest / 'Versions' / 'Current') == 'A')

# ── a file name with a backslash ─────────────────────────────────────────
# On Linux a backslash is an ordinary character in a file name, so a file
# whose name ends in one is a file. An extractor that thinks it is a
# separator would make a directory out of it and never write the contents,
# and the extraction would still be called a success -- a file of the build
# would be missing without a word about it.
print('zip: a backslash is a character, not a separator')

archive = work / 'backslash.zip'
with zipfile.ZipFile(archive, 'w') as z:
    z.writestr(zipfile.ZipInfo('endswithbackslash\\'), 'a file, not a folder\n', zipfile.ZIP_STORED)
    z.writestr(zipfile.ZipInfo('plain.txt'), 'plain\n', zipfile.ZIP_STORED)

dest = work / 'backslash_out'
code, out = extract(archive, dest)
report('the archive unpacks', code == 0, out)
if code == 0:
    entry = dest / 'endswithbackslash\\'
    report('  the entry is a file', entry.is_file() and not entry.is_dir(),
           f'is_file={entry.exists()} is_dir={entry.is_dir()}')
    report('  the file has its contents', entry.is_file() and
           entry.read_text() == 'a file, not a folder\n')
else:
    report('  the entry is a file', False, out)
    report('  the file has its contents', False, out)

# ── broken input ─────────────────────────────────────────────────────────
broken = work / 'broken.zip'
broken.write_bytes(b'this is not a zip archive at all')
dest = work / 'broken_out'
code, out = extract(broken, dest)
report('a file that is not a zip is refused', code != 0, out)

empty = work / 'empty.zip'
with zipfile.ZipFile(empty, 'w'):
    pass
dest = work / 'empty_out'
code, out = extract(empty, dest)
report('an empty archive is refused', code != 0, out)

missing = work / 'does_not_exist.zip'
dest = work / 'missing_out'
code, out = extract(missing, dest)
report('a missing archive is refused', code != 0, out)

# ── a directory that does not add up ──────────────────────────────────────
# The number of entries is written at the end of the archive. When it does
# not match what the directory holds, the archive is damaged, and putting
# half of a build in place would give a game without some of its files and
# no hint that anything is missing.
print('zip: a damaged archive directory is refused')


def patch_end_record(path, offset, value):
    """Changes a number in the end of central directory record."""
    data = bytearray(path.read_bytes())
    size = len(data)
    # the record sits at the end, minus the comment
    data[size - 22 + offset:size - 22 + offset + 2] = value.to_bytes(2, 'little')
    path.write_bytes(bytes(data))


archive = work / 'count.zip'
with zipfile.ZipFile(archive, 'w') as z:
    z.writestr(zipfile.ZipInfo('a.txt'), 'a\n', zipfile.ZIP_STORED)
    z.writestr(zipfile.ZipInfo('b.txt'), 'b\n', zipfile.ZIP_STORED)
    z.writestr(zipfile.ZipInfo('c.txt'), 'c\n', zipfile.ZIP_STORED)

# the record says there is only one entry
patch_end_record(archive, 10, 1)
dest = work / 'count_out'
code, out = extract(archive, dest)
report('too few entries are refused', code != 0, out)
report('  it says why', 'damaged' in out, out)

archive = work / 'count2.zip'
with zipfile.ZipFile(archive, 'w') as z:
    z.writestr(zipfile.ZipInfo('a.txt'), 'a\n', zipfile.ZIP_STORED)
    z.writestr(zipfile.ZipInfo('b.txt'), 'b\n', zipfile.ZIP_STORED)
patch_end_record(archive, 10, 99)
dest = work / 'count2_out'
code, out = extract(archive, dest)
report('too many entries are refused', code != 0, out)

# ── a signature in the comment of the archive ─────────────────────────────
# The comment of an archive may hold any bytes, including the signature of
# the end of central directory record. The record that is really the end
# of the archive has to be found anyway.
print('zip: the end of the archive is found in spite of the comment')

archive = work / 'comment.zip'
fake = b'PK\x05\x06' + b'\x00' * 18 + b'\x00\x00'
with zipfile.ZipFile(archive, 'w') as z:
    z.writestr(zipfile.ZipInfo('a.txt'), 'a\n', zipfile.ZIP_STORED)
    z.writestr(zipfile.ZipInfo('b.txt'), 'b\n', zipfile.ZIP_STORED)
    z.comment = fake + b'the rest of the comment'

dest = work / 'comment_out'
code, out = extract(archive, dest)
report('an archive with a signature in its comment unpacks', code == 0, out)
report('  the files are there', (dest / 'a.txt').is_file() and (dest / 'b.txt').is_file(),
       str(sorted(p.name for p in dest.iterdir())) if dest.exists() else 'no destination')

shutil.rmtree(work, ignore_errors=True)

if failures:
    raise SystemExit(f'zip test failed: {len(failures)} check(s)')
print('zip: every check passed')
