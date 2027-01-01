# Audit: src/file.h

- Lines/bytes: 43 lines, 1582 bytes.
- Role: Public interface for file/directory access, whole-file loading, little-endian buffer readers, and opening a URL. It is project code (KyroSpades, GPL header), not vendored code, although `file_load_sized` and its comment look like a later addition. Almost all risk is in the contracts the declarations do/do not express: unchecked buffer access, an untyped handle, ambiguous `int` results, and undocumented ownership/NULL/error semantics.
- Overall risk verdict: **Low–Medium.** No defect is proven reachable from a current caller in this audit, but line 37–40's API cannot bounds-check at all, which is a standing crash risk when parsing truncated/modded assets.

## Block-by-block coverage

| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1–19 | Blank line, GPL licence | Copyright/licence block | OK |
| 20–22 | `FILE_H` include guard | Prevents re-inclusion | S3 (generic guard name) |
| 23–24 | `#include <stddef.h>` | Provides `size_t` used at line 36; correctly minimal | OK |
| 25–28 | `file_open`/`file_printf`/`file_close` | Opaque-by-`void*` handle trio; variadic formatted write | F2, S4 |
| 29–33 | `file_size`, `file_dir_exists`, `file_dir_list`, `file_dir_create`, `file_exists` | Size query, directory test/list/create, existence test; all return bare `int` | F3, F5, S2 |
| 34–36 | `file_load`, `file_load_sized` | Whole-file load; sized variant documented as caller-frees | F4 |
| 37–40 | `buffer_readf/32/16/8` | Little-endian reads at a signed `int` index, no length | F1 |
| 41 | `file_url` | Opens a URL from a non-`const char*`, returns nothing | S1 |
| 42–43 | Blank line, `#endif` | Closes guard | OK |

## Confirmed bugs

### [F1] Buffer readers cannot bounds-check; signed index also overflows — Severity: Medium; Category: memory safety / API design; Location: lines 37–40

- Evidence: `unsigned int buffer_read32(unsigned char* buffer, int index);` (and 16/8/float equivalents). No length parameter exists. The definition snippet confirms unchecked access: `((unsigned int)buffer[index + 3] << 24) | ... | (unsigned int)buffer[index]` (`file.c:315–316`), likewise `file.c:319–324`.
- Why wrong: Neither callee nor signature can reject a negative index, an index within 1–3 bytes of the end of a truncated buffer, or `index > INT_MAX-3`, where `index + 3` is signed-overflow UB before any access. Buffer is also non-`const` although the shown implementation only reads it, forcing casts away from `const` at call sites.
- Trigger/specific case: `buffer_read32(buf, len-2)` on a truncated file reads 2 bytes past the allocation; `buffer_read32(buf, INT_MAX)` overflows. Cross-file samples show these parse KV6 model data (`model.c:261–289`) and cast wider arithmetic down at `buffer_read16(data, (int)(table + 2 * i))` (`model.c:336`) — although `model.c:333` checks `table + columns * 2 > INT_MAX` (and `> size`) just before it, so a wrap at this specific site is not proven; the wrap/overflow exposure remains in the API's `int` type for any unguarded caller.
- In-game/runtime effect: Crash or garbage dimensions/pivots/voxel counts from a truncated or modded skin/model. No currently-reachable OOB is proven here — `model.c:323` checks `size < 32` before the header reads and `model.c:333` bounds the table extent against both `size` and `INT_MAX` — hence Medium, not High.
- Suggested fix: `bool buffer_read32(const unsigned char* buf, size_t len, size_t off, uint32_t* out);` (likewise 16/8/float), checking `off <= len && len - off >= 4`. At minimum change `int index` to `size_t` and add `len`.

### [F2] Untyped `void*` handle with no NULL/ownership/error contract; `file_close(NULL)`/`file_printf(NULL)` unsafe on all platforms — Severity: Low; Category: type safety / contract; Location: lines 26–28

- Evidence: `void* file_open(...); void file_printf(void* file, ...); void file_close(void* file);`
- Why wrong: Any pointer (a `FILE*`, freed handle, unrelated allocation) type-checks; double-close/use-after-close are undetectable; `void` returns hide write/close errors (e.g. disk-full while writing config/keys). Nothing states whether NULL (the failure result other code checks for, e.g. `file.c:185,194`) may be passed on. The definition shows it may not on any platform: on Android `file.c:295–296` casts then immediately tests `f->type` with no NULL check in between (same in `file_printf`, `file.c:264–265`), and the non-Android path calls `fclose((FILE*)file)` (`file.c:304`) / `vfprintf((FILE*)file, ...)` (`file.c:288`), both UB with NULL.
- Trigger/specific case: A caller that forwards a failed `file_open` result to `file_close`/`file_printf` instead of checking it crashes rather than no-opping (unlike `free(NULL)`).
- In-game/runtime effect: Crash on unwritable/missing-file paths; silently truncated config/key files on write error.
- Suggested fix: Declare `struct file_handle;` and use `struct file_handle*` throughout; document NULL-safety and make close/printf NULL-tolerant; return `int` status from `file_printf`/`file_close`.

### [F3] `file_size` returns ambiguous, width-capped `int` — and is dead API — Severity: Low; Category: error handling / overflow; Location: line 29

- Evidence: `int file_size(const char* name);` Definition snippet (`file.c:183–188`): returns `0` if open fails, `0` if the internal size is negative, else the size.
- Why wrong: Missing file, unreadable file, and empty file are indistinguishable, and no file over 2,147,483,647 bytes can be represented. A whole-tree grep found no caller outside its own definition, so it is also unmaintained surface inviting future misuse.
- Trigger/specific case: `file_size("missing.vxl") == file_size("empty.vxl") == 0`.
- In-game/runtime effect: None today (unused); a future caller could treat a missing asset as empty and proceed into a parser.
- Suggested fix: Delete it, or change to `bool file_size(const char* name, size_t* out);`.

### [F4] `file_load` contract is undocumented; `file_load_sized`'s `size_t` overstates its real ceiling — Severity: Low; Category: contract / ownership; Location: lines 34–36

- Evidence: `unsigned char* file_load(const char* name);` with no comment; the only ownership note (line 35) sits above `file_load_sized`.
- Why wrong: From the header alone a reader cannot know the result must be `free()`d (leak risk), that it is NUL-terminated (shown only in `file.c:219`, `data[size] = 0;`), that NULL means error, or — critically for a size-less API — where binary data ends, so treating it as a C string silently truncates at the first embedded NUL. Callers do load binary data this way (`font.c:106,108`). Conversely `file_load_sized` advertises `size_t*` but the snippet shows an internal `int size` (`file.c:195`) cast to `size_t` at `file.c:220`, so >2 GiB files cannot actually be reported/loaded despite the type; whether `size` may be NULL (implementation allows it) and is zeroed on failure (it is, `file.c:192`) is also unstated.
- Trigger/specific case: New caller leaks every config load, or parses a font/model only up to its first zero byte.
- In-game/runtime effect: Slow leak per load; subtly broken assets.
- Suggested fix: Document ownership, NUL terminator, NULL-on-error, NULL-`size` permission, and the `INT_MAX` ceiling on both; steer binary callers to `file_load_sized`.

### [F5] Bare-`int` status returns with unstated meanings; failures are silently ignorable — Severity: Low; Category: error handling / contract; Location: lines 30–33

- Evidence: `int file_dir_exists(...); int file_dir_list(...); int file_dir_create(...); int file_exists(...);`
- Why wrong: The header never says whether these return 0/1, a count (`file_dir_list`'s implementation starts `int count = 0;`, `file.c:79`), or negative-on-error, nor distinguishes "absent" from "permission error". Predictably, callers ignore results: `file_dir_create("logs");` etc. (`main.c:2711–2717`), and `file_dir_list` results are ignored at `hud.c:7739` and `skins.c:297` (only `demo.c:93` checks).
- Trigger/specific case: `demos/` or `screenshots/` creation fails (read-only install dir); nothing notices until a later save fails or vanishes.
- In-game/runtime effect: Missing demos/screenshots/cache with no diagnostic; empty map/skin rosters indistinguishable from error.
- Suggested fix: Document each return precisely (or use `bool` for predicates, count-or-`-1` for list) and annotate with a warn-unused-result attribute where ignoring is never right.

## Suspected issues / needs runtime test

### [S1] `file_url(char*)` is non-`const`, returns no status, and is passed a string literal — Severity: Low (suspected); Category: const-correctness / UB risk; Location: line 41

- Evidence: `void file_url(char* url);` called as `file_url("https://butter.penguins.win/download");` (`hud.c:1393`) and with `current->url` (`hud.c:7094`). The definition (`file.c:123–130`) is a one-line forward, `window_open_url(url);` (`file.c:129`); its comment (`file.c:124–128`) says the old shell implementation was replaced over command-injection risk and the new path safety-checks the URL. Whether `window_open_url` itself writes through the pointer was not inspected.
- Why suspect: If any path writes into `url` (in-place unescaping/normalising), the literal call is UB; even if it never writes, the signature forbids passing genuinely `const` data without a cast, and `void` hides failure to open.
- How to test: Inspect the `window_open_url` body for writes through the parameter (`file_url` itself only forwards it); or run the literal call under ASan/UBSan and a read-only-pages build.
- Suggested fix regardless: `int file_url(const char* url);`

### [S2] NULL-argument, callback, and listing semantics are unspecified — Severity: Low (suspected); Category: contract / robustness; Location: lines 26–33, 37–41

- Evidence: No parameter is documented as nullable or non-null; `file_dir_list`'s callback contract (line 31) says nothing about whether `name` is a basename or full path, its lifetime, `.`/`..` inclusion, ordering, recursion, or whether `cb` may be NULL. The snippet shows `opendir(path)` called directly (`file.c:80`, also `file.c:133`); the implementation does skip `.`/`..` (`file.c:84–85`) and `file_dir_create` is a single non-recursive `mkdir` (`file.c:144,147`), but neither behaviour is documented in the header.
- Why suspect: `file_dir_list(path, NULL, NULL)`, `file_exists(NULL)`, `buffer_read8(NULL, 0)`, or a callback retaining `name` past return could crash or dangle depending on the unseen bodies. Unspecified `readdir` ordering also makes map/skin roster order filesystem-dependent.
- How to test: Unit-call each entry point with NULLs in a subprocess; list a fixture directory (with subdir, dotfiles) and record names/order/lifetime behaviour.
- Suggested fix: Document non-null preconditions (and assert them), name form/lifetime, ordering (sort if rosters should be stable).

### [S3] Portability traps: generic guard, no `extern "C"`, assumed integer widths — Severity: Low (suspected); Category: portability; Location: lines 21–22, 38–40

- Evidence: Guard is the very generic `FILE_H`; no C++ linkage guards; readers return `unsigned int/short/char` rather than `uint32_t/uint16_t/uint8_t`.
- Why suspect: If another header defines `FILE_H` first, this whole header is silently skipped; including from a C++ TU would mangle names differently from the C definitions; on a platform where `unsigned int` is not 32-bit the read semantics change. Mitigating evidence: grep found no other `FILE_H` definition and every includer found is a `.c` file, so none of this bites today.
- How to test: Compile a C++ TU including `file.h` and linking against `file.c`; compile with `-DFILE_H`; `static_assert` the three widths.
- Suggested fix: Rename guard to `KYROSPADES_FILE_H`, add `extern "C"` guards, include `<stdint.h>` and use fixed-width types.

### [S4] Variadic `file_printf` has no format checking — Severity: Low (suspected); Category: format-string safety; Location: line 27

- Evidence: `void file_printf(void* file, const char* fmt, ...);` with no `__attribute__((format(printf, 2, 3)))` or equivalent. Sampled call sites (`client_key.c:121–126`, `config.c:561–564`) look correctly matched, so no live mismatch is claimed.
- Why suspect: A future `%s`/`%d` mismatch is UB the compiler cannot flag through this declaration, in code writing user-influenced strings (server addresses, config values).
- How to test: Introduce a deliberate mismatch in a scratch TU and compile with `-Wformat=2` — currently silent.
- Suggested fix: Add a compiler-guarded format attribute macro.

## Gameplay / physics / feel risks

N/A directly: this header contains no physics, timing, input, or rendering. Indirectly, F1 is a crash vector via modded/truncated model assets, F5 can silently lose demos/screenshots, and S2's unspecified listing order can shuffle map/skin rosters between machines.

## Suggestions (not bugs)

1. Add a per-function contract comment block (ownership, NULL rules, error values, thread-safety/reentrancy of the `file_dir_list` callback). Benefit: removes F2/F4/F5/S2 ambiguity at near-zero risk; effort: small.
2. Const-correct the read-only parameters (`buffer_read*` buffer, `file_url` url) per F1/S1. Benefit: fewer casts, literal-safe; risk: touching call sites that pass non-`const` is fine, only definition signatures change.
3. Add guarded `format`/`warn_unused_result` attributes (S4/F5). Benefit: compile-time catching of two error classes; risk: needs a portability macro for MSVC.
4. Deprecate `file_load` in favour of `file_load_sized`, and delete or fix unused `file_size` (F3/F4). Benefit: one obvious way to load a file, with its length; effort: 6 sampled `file_load` call sites.
5. Add `file_vprintf` (va_list form) so wrappers can forward logging without re-formatting. Benefit: extensibility; risk: minimal, purely additive.

## Cross-file checks

One batched grep over `src/` (180 C/header files) for every declared symbol, printing definition lines plus up to 3 following lines and sampled call sites; no other file was read in full. Snippets consulted:

- `file.c:78–85, 123–130, 132–139, 142–149, 152–160` — `file_dir_list`/`file_url`/`file_dir_exists`/`file_dir_create`/`file_exists` definitions, to judge return/NULL contracts (F5, S1, S2).
- `file.c:183–188, 191–220, 224–225` — `file_size` 0-on-error, `file_load_sized` int ceiling/NUL terminator/size zeroing, `file_load` forwarding (F3, F4).
- `file.c:228–235, 260–265, 288, 293–300, 304` — `file_open`/`file_printf`/`file_close` definitions, incl. NULL-unsafe close/printf on both Android and non-Android paths (F2).
- `file.c:308–324` — `buffer_readf/32/16/8` unchecked indexing (F1).
- Call sites: `model.c:261–289, 323–339` (KV6 parsing, size/INT_MAX validation, int casts — F1); `hud.c:1393, 7094` (URL literal — S1); `main.c:2711–2717`, `hud.c:7739`, `skins.c:297`, `demo.c:93` (ignored/checked returns — F5); `font.c:106,108`, `config.c:1070`, `client_key.c:92` (`file_load` uses — F4); `client_key.c:121–126`, `config.c:561–564` (printf formats — S4). Symbol hit counts also established `file_size` has no external caller and all 19 includers of `file.h` are `.c` files with no competing `FILE_H` (F3, S3).

## Coverage statement

Read all of `src/file.h`, lines 1–43 (43 lines, 1582 bytes), in one numbered pass; the block table tiles 1–43 with no gaps. Cross-file evidence is limited to the grep snippets listed above (definition lines + ≤3 following lines, sampled call sites). Could NOT be verified: full bodies of the `file.c` implementations beyond those snippets (notably whether `window_open_url` writes through `file_url`'s parameter, `file_dir_list` name/lifetime semantics, and short-read handling inside `file_load_sized`), whether every `model.c` read is caller-validated, other platforms' builds (Android/Windows branches), and runtime behaviour — hence the S1–S4 items are labelled suspected with tests rather than asserted.

## Verification pass 1

- Source lines re-read: 43 (1582 bytes, whole file); findings checked: 9 (F1–F5, S1–S4), plus coverage table, suggestions, header verdict/counts. Cross-file re-grep confirmed: `file_size` has no caller outside declaration/definition; no competing `FILE_H`; all 19 includers of `file.h` are `.c` files; `buffer_read*` callers are only in `model.c`; `file_url` literal call at `hud.c:1393`; ignored `file_dir_create`/`file_dir_list` results at `main.c:2711–2719`, `hud.c:7739`, `skins.c:297`; binary `file_load` of TTFs at `font.c:106,108,110`.
- Corrections: (1) F1 evidence quote restored the `(unsigned int)` casts at `file.c:316`; (2) F1's claim that the `(int)(table + 2 * i)` cast at `model.c:336` wraps above `INT_MAX` removed as unproven — `model.c:333` bounds `table + columns * 2` against `INT_MAX`/`size` first, and F1's mitigation updated to `model.c:323` (`size < 32`) + `model.c:333`; F1 retained at Medium as an API that cannot bounds-check, with no proven reachable OOB; (3) F2 widened from Android-only to all platforms — `file_printf` Android deref `file.c:264–265`, non-Android `fclose`/`vfprintf` on the raw pointer `file.c:304`/`288` — title updated; (4) S1 updated: `file_url` body verified as one-line forward to `window_open_url` (`file.c:123–130`), test narrowed to that callee; (5) S2 gained verified-but-undocumented implementation facts: `.`/`..` skipped (`file.c:84–85`), `file_dir_create` non-recursive (`file.c:144,147`); (6) cross-file snippet ranges and coverage-statement unverified list updated to match the verification grep.
- False positives removed/downgraded: none as whole findings (the one false sub-claim, F1's model.c wrap, was corrected in place under correction 2); no suspected item promoted or removed — S1–S4 remain genuinely runtime-/callee-dependent.
- Missed findings added: none. Block-by-block re-scan (guard, `stddef.h`, handle trio, `int` status group, loaders, buffer readers, `file_url`) found no additional real defect beyond F1–F5/S1–S4; candidate extras (void callback cannot early-exit, `file_exists` TOCTOU, generic `buffer_*` namespace) have no current-caller effect and were not padded in.
- Coverage fixes: none needed — block table already tiles 1–43 contiguously with ranges matching the source; header line/byte counts and Low–Medium verdict remain consistent with the body after edits.
- Remaining unverified: `window_open_url` body (writes through `url`?); whether the `model.c:323–339` validation actually guards the parse reads at `model.c:261–304` (call linkage not inspected); short-read handling inside `file_load_sized` (`file.c:199–218` not inspected, so header line 35's "actual byte count" claim is unchecked); `file_dir_list` callback name form/lifetime in the Android branch; sampled `file_printf` format lines in `client_key.c`/`config.c` not re-inspected line-by-line; the "180 C/header files" total not recounted.
