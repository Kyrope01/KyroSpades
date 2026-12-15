# Vendored libvxl — provenance

This directory holds a copy of **libvxl**, the in-memory `.vxl` (Ace of
Spades map) library by xtreme8000, with KyroSpades' local changes applied
on top.

## The upstream pin

| | |
|---|---|
| Upstream | <https://github.com/xtreme8000/libvxl> |
| Pinned commit | `2d482be6e738f0befdbb4f63d740c51eef9970a3` |
| Commit subject | *fixed compiler flags for msvc* |
| Commit date | 2023-01-04 |
| Upstream license | MIT — see `LICENSE` (Copyright (c) 2018-2022 xtreme8000/ByteBit) |

```console
git clone https://github.com/xtreme8000/libvxl.git
cd libvxl && git checkout 2d482be6e738f0befdbb4f63d740c51eef9970a3
```

**The upstream publishes no release tags**, so the commit SHA above is the
pin — it is what this copy was taken from and what the local changes below
are expressed against. Do not follow `master` blindly: the local changes
were written against this exact tree.

The vendored tree is `libvxl.c` + `libvxl.h` only. The upstream repository's
`CMakeLists.txt`, `Makefile`, `README.md` and `docs/` are not carried here:
KyroSpades builds the library directly from `src/CMakeLists.txt`
(`add_library(vxl STATIC .../deps/libvxl/libvxl.c)`).

## The local changes

`local-changes.patch` is the complete difference between this directory and
the pinned upstream commit. It is a plain unified diff against `libvxl.c`
and `libvxl.h`, and it applies cleanly to a fresh checkout of the pin:

```console
git clone https://github.com/xtreme8000/libvxl.git /tmp/libvxl
cd /tmp/libvxl && git checkout 2d482be6e738f0befdbb4f63d740c51eef9970a3
git apply /path/to/KyroSpades/deps/libvxl/local-changes.patch
```

What the patch carries, in short:

- **Correctness.** Empty columns no longer read uninitialised memory on
  the encode path; the encode and write paths are capacity-aware and
  refuse to write past the buffer they were given; allocation failures
  are reported instead of ignored; a partially written file is removed
  rather than left behind as a corrupt map.
- **A usable API.** `libvxl_write` reports success and takes the capacity
  of the output buffer, `libvxl_writefile` reports failure, and the map
  struct carries a `modified` counter so callers can tell whether a map
  changed without comparing every block.
- **One addition.** `libvxl_map_fill_solid_columns()` builds a solid-column
  bitmap for a map, used by the embedded tower-defense server to pick a
  spawn point without scanning the whole map twice per spawn.

The patch is kept as a file rather than being squashed into the vendored
sources so that it can be rebased: to move to a newer upstream commit,
rebase the patch onto the new tree and re-run the test suite
(`tests/`, and `tools/bench` for the map paths).

## Before re-vendoring

`deps/libvxl` is third-party code. The changes above are ours, and they are
kept here deliberately; the rest of `deps/` (mbedTLS, libdeflate, enet,
stb, cglm, …) is untouched upstream and must not be patched in place.
