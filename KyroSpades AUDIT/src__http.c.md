# Audit: src/http.c

- Lines/bytes: 29 lines, 811 bytes.
- Role: Build glue / instantiation translation unit for the vendored single-header HTTP library in `http.h`. It defines `HTTP_IMPLEMENTATION`, pins a Windows API level, includes `<stdint.h>`, then includes `http.h`, which is what actually emits the HTTP client implementation (per cross-check, `http.h:185` `#ifdef HTTP_IMPLEMENTATION` … `http.h:838` `#endif`). This file contains no functions, data, control flow, or runtime logic of its own.
- Overall risk verdict: **Low for this file itself.** No confirmed defects were found in this file (0 confirmed, 4 suspected/build-dependent); the only hazards visible here are preprocessor-configuration ones (unguarded macro definitions, an old Windows target pin), all dependent on unverified build flags. All network parsing, socket, memory, and untrusted-input risk lives in the `http.h` implementation body, which is outside this file's scope and was not audited here beyond structural markers.

## Block-by-block coverage

| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1 | Blank line | Leading empty line before license comment. | OK |
| 2–19 | License header | GPLv3 KyroSpades copyright block comment (2017–2020 ByteBit). No code. Note the implementation it instantiates is a vendored single-header library in `http.h`; licensing of that body is determined by `http.h`, not this header. | OK |
| 20–21 | Implementation opt-in | Blank line, then `#define HTTP_IMPLEMENTATION` (line 21), instructing `http.h` to emit function bodies in this TU. Cross-check confirms this is the only real definition in `src/` (other hits are usage examples inside `http.h` comments), so no duplicate-symbol risk from a second implementation TU. | S4 (unguarded, build-dependent) |
| 22–25 | Windows API-level pin | Blank line, `#ifdef _WIN32` / `#define _WIN32_WINNT 0x0501` / `#endif`. Correctly placed before any system/Windows header in this TU, so within this file it is early enough to affect `<winsock2.h>`/`<ws2tcpip.h>` pulled in by `http.h:209-210`. `_WIN32` is also defined on Win64, so the guard covers 64-bit Windows. `0x0501` = Windows XP API level. | S4, S1 |
| 26–29 | Includes | Blank line, `#include <stdint.h>` (line 27), blank line, `#include "http.h"` (line 29). `<stdint.h>` is redundant (`http.h:20` already includes it for `uintptr_t`) but harmless and include-guarded. Nothing is included before `http.h`, so `<winsock2.h>` inside `http.h` is not preceded by `<windows.h>`/`<winsock.h>` in this TU — the correct order, avoiding the classic winsock1/winsock2 conflict. No code follows the include, so macro pollution (e.g. `min`/`max` from Windows headers) has no effect here. | OK; S2, S3 (build-dependent) |

## Confirmed bugs

None. The sole former confirmed finding (unguarded macro definitions) depends on unverified build-system definitions and was downgraded to S4 under Suspected issues in verification pass 1.

## Suspected issues / needs runtime test

### [S1] Windows target pinned to XP (`0x0501`) and pin is defeated by forced includes — Severity: Low; Category: portability / inconsistent TU configuration
- Location: lines 23–25.
- Evidence: `#define _WIN32_WINNT 0x0501` (lines 23–25); no other `WINVER`/`_WIN32_WINNT` anywhere in `src/` (grep-verified). Absence of `WINVER` alone is not an inconsistency: the Windows SDK/MinGW headers default `WINVER` from `_WIN32_WINNT` when it is unset.
- Why suspected: (a) If XP support is no longer intentional, this TU alone is restricted to the XP Winsock/Win32 surface; any future `http.h` update using a Vista+ API would fail to compile here while compiling elsewhere, and declarations seen here can differ from other TUs (e.g. `httpclient.c` includes `<winsock2.h>` with no pin found in `src/`). Current `http.h` needs (Winsock2, `getaddrinfo`-era `ws2tcpip.h`, `WSAStartup` at `http.h:463/522`) are XP-available, so no current breakage is claimed. (b) Only if the build separately defines `WINVER` to a different value could the two diverge in this TU. (c) If the build uses a PCH/forced include that pulls in `<windows.h>` before line 1, the pin arrives too late and only produces the S4 redefinition diagnostic.
- How to test: Build on MSVC and MinGW with the project's real flags; check for C4005/redefinition warnings; grep the build files (outside `src/`, not inspected) for `_WIN32_WINNT`/`WINVER`/PCH settings; confirm whether XP is still a supported target. If not, raise the pin (e.g. `0x0601`; `WINVER` defaults from it unless the build sets it separately) or remove the pin.

### [S2] No POSIX feature-test macro before `http.h` on non-Windows — Severity: Low; Category: portability
- Location: lines 21–29 (absence).
- Evidence: The file defines nothing (e.g. `_POSIX_C_SOURCE`, `_DEFAULT_SOURCE`) before `#include "http.h"`, whose non-Windows branch includes `<sys/socket.h>`, `<netdb.h>`, `<netinet/in.h>` etc. (`http.h:223-229`).
- Why suspected: Under a strict ISO mode (`-std=c99`/`-std=c11` without `gnu` extensions) and no feature-test macro from the build, glibc headers may hide POSIX declarations such as `getaddrinfo`, causing implicit-declaration errors/warnings in this TU. Under default `gnu17`-style compilation this is a non-issue, and the build flags were not inspected, so this is not confirmed.
- How to test: Compile this file on Linux with the project's flags and with `-std=c11 -pedantic-errors`; if the latter fails and strict mode is ever intended, add `#define _POSIX_C_SOURCE 200112L` (or `_DEFAULT_SOURCE`) at the very top, before all includes.

### [S3] Winsock link dependency relies on an MSVC-only pragma in `http.h` — Severity: Low; Category: build/linkage
- Location: line 29 (instantiation point); dependency declared at `http.h:212` `#pragma comment (lib, "Ws2_32.lib")` (cross-check marker).
- Why suspected: `#pragma comment(lib, …)` is honored by MSVC but ignored by GCC/MinGW/Clang-on-Windows, which need an explicit `-lws2_32` on the link line. Since this TU is where `WSAStartup`/socket symbols are emitted, a MinGW build missing that flag fails at link time with undefined references originating here. Build files were outside the permitted cross-check scope, so whether the flag is present is unverified.
- How to test: Link the game with the MinGW toolchain and confirm `ws2_32` is on the link line; no source change needed in this file either way (fix belongs in the build system).

### [S4] Unguarded macro definitions collide with build-system / command-line definitions — Severity: Low; Category: portability / build robustness
- Location: lines 21 and 24.
- Evidence:
  ```c
  #define HTTP_IMPLEMENTATION
  ...
  #define _WIN32_WINNT 0x0501
  ```
- Why suspected (not confirmed): No colliding definition exists in `src/` (grep-verified: `_WIN32_WINNT` only at line 24; the only real `HTTP_IMPLEMENTATION` definition is line 21) and build files/flags were not inspected, so a collision is build-dependent, not established. Neither definition is wrapped in `#ifndef`. If the build defines either macro on the command line or via a forced include / precompiled header — both common for `_WIN32_WINNT` (e.g. a project-wide `-D_WIN32_WINNT=0x0601` or `0x0A00`) — this is a macro redefinition with a non-identical replacement list (`-DHTTP_IMPLEMENTATION` expands to `1`, here it expands to empty; `0x0501` differs from any newer target). That requires a diagnostic; GCC/Clang warn and use the new definition, MSVC warns (C4005), and any `-Werror` / `/WX` build fails outright. Where it does not fail, it overrides, after the diagnostic, the project's intended Windows target for exactly the TU that compiles the socket implementation.
- Trigger/specific case: Configure the build with a project-wide `_WIN32_WINNT` definition (or a per-file `-DHTTP_IMPLEMENTATION` for this TU) and compile `src/http.c` with warnings-as-errors. Note a project-wide `-DHTTP_IMPLEMENTATION` is a different, worse misconfiguration: `hud.c:73` also includes `http.h`, so it would emit a second implementation there and duplicate symbols regardless of any guard in this file.
- In-game/runtime effect: None if it compiles; build failure, or this TU compiled against the XP API surface while the rest of the game targets a newer Windows (see S1), if it does not.
- Suggested fix:
  ```c
  #ifndef HTTP_IMPLEMENTATION
  #define HTTP_IMPLEMENTATION
  #endif
  #if defined(_WIN32) && !defined(_WIN32_WINNT)
  #define _WIN32_WINNT 0x0501
  #endif
  ```
  (For `_WIN32_WINNT`, alternatively delete the pin entirely and let the project-wide target apply uniformly — see S1. The `HTTP_IMPLEMENTATION` guard only silences a per-TU command-line define; it does not make a project-wide `-DHTTP_IMPLEMENTATION` safe — that must be removed from the build, per the trigger note.)

## Gameplay / physics / feel risks

N/A directly: this file has no runtime code, no per-frame work, no input, rendering, or physics. Indirectly, it is the sole TU emitting the `http.h` client used elsewhere (only other includer found: `hud.c:73`, declarations only), so a build/link failure from S4/S3 would remove whatever server-list/HUD HTTP functionality depends on it — a build-time, not gameplay-feel, risk.

## Suggestions (not bugs)

1. **Comment the sole-implementation-TU contract** above line 21 (e.g. "Only TU that may define HTTP_IMPLEMENTATION; see http.h"). Benefit: prevents a future contributor adding the define elsewhere and getting duplicate-symbol link errors. Risk/effort: none / trivial.
2. **Drop the redundant `#include <stdint.h>`** (line 27; `http.h:20` already includes it), or keep it with a comment if it is deliberately defensive. Benefit: marginally clearer intent. Risk/effort: none, but also near-zero benefit — purely cosmetic.
3. **Align the Windows target with the rest of the project** once S1 is checked: either remove lines 23–25 or set `_WIN32_WINNT` to the project-wide value (`WINVER` defaults from it; set both only if the project defines `WINVER` separately). Benefit: one consistent API surface across TUs. Risk/effort: low; must confirm minimum supported Windows version first, since raising it can drop XP.
4. **Consider guarded `WIN32_LEAN_AND_MEAN` / `NOMINMAX`** (`#ifndef`-wrapped, to avoid recreating S4) before line 29 on Windows to reduce header bulk and `min`/`max` macro pollution from the Windows headers `http.h` pulls in. Benefit: compile-time hygiene in this TU only; no code follows the include, so current impact is nil. Risk/effort: low, but verify `http.h` does not rely on anything `WIN32_LEAN_AND_MEAN` excludes before adopting.

## Cross-file checks

One batched grep pass over `/mnt/data/game_src_audit/src` (`.c/.h/.cpp/.hpp`), capped output; no other file read in full:
- `HTTP_IMPLEMENTATION`: 7 hits — real definition only at `http.c:21`; `http.h:185` `#ifdef` / `http.h:838` `#endif` delimit the implementation; `http.h:10/59/100/109` are documentation examples. Confirms single instantiation, no duplicate symbols.
- `#include "http.h"`: 4 hits — `http.c:29`, examples at `http.h:60/112`, and `hud.c:73` (declarations-only consumer; it does not define `HTTP_IMPLEMENTATION`). Lead for the `hud.c` auditor: `hud.c:36-39` comments mention `windows.h` arriving "through winsock2.h", but without `HTTP_IMPLEMENTATION` the `http.h` implementation section (which includes `<winsock2.h>` at `http.h:209`) is not emitted in `hud.c` — comment may be stale or refer to another include; not judged here.
- `_WIN32_WINNT`: 1 hit — only `http.c:24` in `src/` (build-system definitions, if any, are outside `src/` and were not checked; see S4/S1).
- Winsock/Windows headers: `http.h:209-212` (`winsock2.h`, `ws2tcpip.h`, `Ws2_32.lib` pragma), `http.h:463/522` (`WSAStartup`), `httpclient.c:33/420` (separate HTTP client, own Winsock use) — used to judge S1/S3 and include ordering.
- `http.h` structural markers (899 lines, 34,788 bytes): include guard `http.h:14-46`, `<stdint.h>` at `http.h:20`, implementation from `http.h:185`, platform branches at `http.h:199-232`. Used only to confirm what lines 21–29 of this file activate; the implementation body was not audited.

## Coverage statement

- Read: lines 1–29 of `src/http.c` in full (entire file, 811 bytes), with line numbers verified from numbered output. Block table tiles 1–29 contiguously with no gaps. File ends with a trailing newline (byte-checked).
- Not verified: the `http.h` implementation body (lines ~185–838) beyond grep/marker hits — all socket, parsing, memory-safety, and untrusted-server-input behavior lives there and needs its own audit; build-system flags, PCH/forced includes, link line, and supported-Windows-version policy (outside `src/`); actual compilation on any toolchain. S1–S4 all depend on those unverified build facts and are labelled accordingly.

## Verification pass 1
- Source lines re-read: 29; findings checked: 4 (originally 1 confirmed + 3 suspected; after edits 0 confirmed + 4 suspected); corrections: (1) former F1 downgraded/moved from Confirmed bugs to Suspected as S4, with header verdict/counts, coverage-table IDs, and all cross-references updated, since no colliding definition exists in `src/` and its trigger depends on uninspected build flags; (2) S4 reasoning/fix corrected — a project-wide `-DHTTP_IMPLEMENTATION` would also emit the implementation in `hud.c:73` and duplicate symbols despite the suggested guard (guard only helps a per-TU define / `_WIN32_WINNT`), and the override is not "silent"/"quiet" given the redefinition diagnostic; (3) S1 `WINVER` claim corrected — SDK/MinGW headers default `WINVER` from `_WIN32_WINNT`, so its absence alone is not an inconsistency (title, evidence, point (b), test step, and Suggestion 3 updated); (4) Suggestion 4 now specifies `#ifndef`-guarding `WIN32_LEAN_AND_MEAN`/`NOMINMAX` so it does not recreate S4; (5) trailing newline byte-verified present and removed from the not-verified list; false positives removed/downgraded: F1 as a confirmed bug (downgraded to S4; the hazard itself is real only under the stated build configuration); missed findings added: None (file has no runtime code; all blocks re-scanned); coverage fixes: None to ranges — table already tiles 1–29 contiguously and block names/ranges match source (only the F1→S4 ID relabel); remaining unverified: `http.h` implementation body beyond grep markers (185–838), build-system flags/PCH/forced includes/link line and supported-Windows policy, and actual compilation on MSVC/MinGW/Linux strict-ISO modes (S1–S4 all depend on these).
