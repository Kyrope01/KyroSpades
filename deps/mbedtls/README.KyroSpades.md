# mbedTLS (vendored)

Mbed TLS 3.6.8 — https://github.com/Mbed-TLS/mbedtls/releases/tag/mbedtls-3.6.8
License: Apache-2.0 (see `LICENSE`).

## Why it is vendored

The in-game auto-updater has to talk to `api.github.com`, which is HTTPS-only.
The project has no system TLS dependency that would also build for the Android
and iOS targets (OpenSSL does not ship with the NDK, and libcurl needs a C++
compiler), so mbedTLS is built from source for every target instead.

## What was changed compared to the upstream release tarball

Only the test-only parts of the upstream tree were dropped; no upstream source
file was modified.

* `tests/`, `programs/`, `framework/data_files/`, `framework/tests/` and the
  other test fixtures were removed — the build sets `ENABLE_TESTING=OFF` and
  `ENABLE_PROGRAMS=OFF`.
* `framework/scripts/` was reduced to the `mbedtls_framework` Python package,
  which `scripts/config.py` imports at configure time.
* `visualc/`, `doxygen/`, `docs/` and `configs/` were removed.

The generated sources (`library/error.c`, `library/version_features.c`,
`library/ssl_debug_helpers_generated.c` and the PSA driver wrappers) ship
pre-built in the release tarball, so `GEN_FILES` stays off and the perl/python
code generators are not needed.

## Build options used

Set in `src/CMakeLists.txt` before `add_subdirectory()`:

| Option | Value | Why |
| --- | --- | --- |
| `ENABLE_TESTING` | `OFF` | the test suites are not built |
| `ENABLE_PROGRAMS` | `OFF` | the command line programs are not built |
| `MBEDTLS_FATAL_WARNINGS` | `OFF` | `-Werror` on third-party code breaks builds on compilers we do not control |
| `GEN_FILES` | `OFF` | the generated sources are shipped pre-built |
| `DISABLE_PACKAGE_CONFIG_AND_INSTALL` | `ON` | mbedTLS is not installed or exported as a package |
| `USE_SHARED_MBEDTLS_LIBRARY` | `OFF` | the game links mbedTLS statically |

## Updating

Replace the directory contents with a newer release tarball, re-apply the
trimming above and check that `scripts/config.py` still imports
`mbedtls_framework.config_common`.
