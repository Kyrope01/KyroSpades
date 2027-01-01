# Audit: src/ini.c
- Lines/bytes: 305 lines, 8303 bytes. Role: vendored inih (Ben Hoyt, BSD-3) INI parser — callback-based `ini_parse`/`ini_parse_file`/`ini_parse_stream`/`ini_parse_string`, with sections, `=`/`:` pairs, `;`/`#` start comments, `;` inline comments, BOM skip, and multi-line continuation. Per `ini.h` defaults (no override found in `src/`): `INI_USE_STACK=1`, `INI_MAX_LINE=200`, `INI_ALLOW_MULTILINE=1`, `INI_ALLOW_BOM=1`, `INI_ALLOW_INLINE_COMMENTS=1`, `INI_ALLOW_REALLOC=0`, `INI_ALLOW_NO_VALUE=0`, `INI_STOP_ON_FIRST_ERROR=0`. Sole in-tree caller found: `config.c:1073 ini_parse_string(s, config_read_key, NULL)` on the `file_load("config.ini")` result, NULL-guarded (`if(s)`, config.c:1071) but with the return value ignored; handler `config_read_key` (config.c:573) exact-matches section `"client"` via `strcmp` and converts values immediately with `atoi`/`atof`.
- Overall risk verdict: **Low–Medium**. Memory-safe in the default configuration for ordinary input (correct `unsigned char` casts, NUL-termination, no alloc/leak on stack path), but several *silent* data-corruption modes on plausible hand-edited/generated config: >199-char lines chunked as separate lines, 49-char section/name truncation, untrimmed section names, indented lines swallowed as continuations, and ` ;` truncating values. No Critical/High found. (9 confirmed F1–F9, F9 conditional/compiled-out; 2 suspected S2–S3, after verification pass 1.)

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1–24 | License, MSVC warning define, includes | Vendored inih header, `stdio/ctype/string`, `ini.h` | OK |
| 25–41 | Allocator selection, `MAX_SECTION/MAX_NAME` | Custom/malloc allocator only if `!INI_USE_STACK`; fixed 50-byte section/name caps | F2, F7 |
| 42–47 | `ini_parse_string_ctx` | String-reader state (`ptr`, `num_left`) | OK |
| 48–56 | `rstrip` | In-place trailing-whitespace strip; empty-string safe (`p>s` guard) | OK |
| 57–64 | `lskip` | Skip leading whitespace, NUL-safe | OK |
| 65–84 | `find_chars_or_comment` | Scan to delimiter char or whitespace-prefixed inline comment | F3 |
| 85–96 | `strncpy0` | Bounded copy, always NUL-terminates (size 0 would underflow `size-1`; only called with `sizeof` 50) | F2 |
| 97–129 | `ini_parse_stream` setup | Stack `line[200]` (default) or heap alloc with `-2` on failure; `section`/`prev_name` zeroed | F1, F6, F7 |
| 130–157 | `HANDLER` macro, read loop, realloc growth | `reader(line,(int)max_line,stream)`; realloc-doubling only if `INI_ALLOW_REALLOC && !INI_USE_STACK` (compiled out by default) | F1, F7 |
| 158–172 | Line strip, BOM, comment test | `lineno++` per chunk, UTF-8 BOM skip on chunk 1, `rstrip`+`lskip`, start-comment test | F1, F5 (empty line: `strchr(";#", '\0')` returns terminator, so blank lines harmlessly take comment branch) |
| 173–186 | Multi-line continuation | Indented non-blank line after a pair re-calls handler with `prev_name` | F8, F2 |
| 187–203 | `[section]` handling | Find `]`, copy to `section[50]`, clear `prev_name`; missing `]` sets error, keeps old section/`prev_name` | F2, F3, F4 |
| 204–236 | `name[=:]value` / no-value | First `=`/`:` splits, trims name/value, strips inline comment, saves `prev_name`, calls handler; no delimiter = error (default) | F3, F4, F9 |
| 237–249 | Stop-on-error, free, return | Default keeps parsing after error; frees heap line; returns first-error line or 0 | F6, S2 |
| 250–255 | `ini_parse_file` | `ini_parse_stream((ini_reader)fgets, …)` | F6, Suggestions |
| 256–269 | `ini_parse` | `fopen(filename,"r")`, `-1` on failure, parse, `fclose` | F6 |
| 270–296 | `ini_reader_string` | fgets-equivalent over string; `num<2`/exhausted → NULL; copies ≤`num-1` chars + NUL | OK (count verified: `num` 200→2 writes 199 chars) |
| 297–305 | `ini_parse_string` | `strlen` + stream parse | F6 |

## Confirmed bugs

### [F1] Lines over 199 chars are silently chunked and re-parsed as new lines — Severity: Medium; Category: truncation / silent corruption
- Location: 103–104, 137, 158 (with `INI_MAX_LINE 200`, `ini.h:131`; realloc off by default)
- Evidence: `char line[INI_MAX_LINE];` … `while (reader(line, (int)max_line, stream) != NULL) { … lineno++;`
- Why wrong: Neither `fgets` nor `ini_reader_string` signals "line continues"; a >199-char physical line becomes multiple logical lines, each incrementing `lineno`, with no truncation error. Remainder chunk is classified fresh: if it contains `=`/`:` it becomes a spurious key, if indented-looking/`prev_name` state applies it becomes a continuation, if it starts with `;`/`#` it vanishes as a comment, else it sets a bogus error line. A line of exactly 199 chars + `\n` also yields an extra empty chunk, shifting all subsequent error line numbers.
- Trigger: `key=<200+ char path/URL/token/list>`; long section header (first chunk has no `]` → error, section unchanged, remainder re-parsed).
- Runtime effect: Config value silently truncated and/or phantom keys applied; settings revert to defaults or wrong values with a success (0) return in the comment/continuation/spurious-pair cases.
- Suggested fix: Enable heap+realloc with a generous cap, or detect a full buffer without trailing `\n` (and not EOF) and return an error / consume-and-discard to end of physical line. At minimum raise `INI_MAX_LINE` for this build and treat chunk-continuation as error.

### [F2] Section/`prev_name` silently truncated to 49 chars; section whitespace not trimmed — Severity: Medium; Category: silent misrouting
- Location: 39–40, 113–114, 192, 220; continuation use 183
- Evidence: `#define MAX_SECTION 50` … `strncpy0(section, start + 1, sizeof(section));` … `strncpy0(prev_name, name, sizeof(prev_name));`
- Why wrong: (a) Two sections differing only after char 49 collide into one; handler receives the truncated name for every key, no error. (b) Initial pair's handler gets the full `name` (points into `line`), but continuations get truncated `prev_name` — same logical key delivered under two different names, so a >49-char key's continuation is dropped/misrouted by any exact-match handler. (c) Unlike name/value (trimmed at 209/216–217), section text is copied raw: `[ video ]` yields section `" video "`, which exact-match handlers will not recognise.
- Trigger: `[ video ]`, long generated section/key names.
- Runtime effect: Whole section's settings silently ignored or applied to the wrong section; no parse error.
- Suggested fix: Trim inside brackets (`lskip`/`rstrip` on `start+1` before copy); detect `strlen(src) >= sizeof(dest)` in the two call sites and set `error = lineno` (or enlarge caps / make them build-configurable).

### [F3] ` ;` inside values/names/sections truncates or breaks the line — Severity: Low; Category: data corruption
- Location: 68–83, 189, 206, 212
- Evidence: `!(was_space && strchr(INI_INLINE_COMMENT_PREFIXES, *s))` with `INI_INLINE_COMMENT_PREFIXES ";"`.
- Why wrong: Any whitespace+`;` ends the value, with no quoting/escaping mechanism: `motd = hello ; world` → `"hello"`. Conversely `key=val;comment` (no space) is kept whole, and `key=;comment` is a value while `key= ;comment` is empty. In a section header, `[sec ;note]` stops the `]` search at `;`, so it errors and — worse — leaves the *previous* section active for following keys. `key ;note = v` likewise never finds `=`.
- Trigger: String/path/list values containing " ;", commented section headers.
- Runtime effect: Truncated string settings; keys after a commented header land in the wrong section (only signalled by the returned error line, if the caller checks it — see S2).
- Suggested fix: If config values can contain `;`, build with `INI_ALLOW_INLINE_COMMENTS=0`; otherwise document and consider still accepting `[sec] ;comment` form (already works) in config templates. Note `#` is a start-of-line comment but *not* inline, so `key = v # note` keeps `"v # note"` — asymmetric surprise worth documenting.

### [F4] Malformed lines accepted without error: trailing junk after `]`, empty name/section — Severity: Low; Category: validation
- Location: 187–197, 204–222
- Evidence: `if (*end == ']') { *end = '\0'; strncpy0(section, start + 1, …)` — nothing examines text after `]`; `name = rstrip(start);` with no emptiness check.
- Why wrong: `[sec] garbage = x`, `[sec]]`, `[]` (section `""`, indistinguishable from pre-section globals), `=value` and `:value` (handler called with `name=""`, `prev_name` cleared) all parse "successfully". First `:` also splits, so an unquoted `C:\path = x` line becomes name `C`, value `\path = x`.
- Trigger: Typos in hand-edited config; Windows paths as bare lines.
- Runtime effect: Misconfiguration passes silently instead of surfacing as a parse error at load.
- Suggested fix: After `]`, allow only whitespace/inline comment; reject empty section and empty name with `error = lineno`.

### [F5] Embedded NUL / CR-only / non-UTF-8 input silently truncates; BOM only at byte 0 — Severity: Low; Category: malformed-input handling
- Location: 160–168, 51, 302
- Evidence: BOM test only `if (lineno == 1 && start[0]==0xEF …)`; all scanning is C-string based (`strlen`, `strchr`).
- Why wrong: In file mode `fgets` reads past an embedded NUL but every scan stops there — rest of the chunk is invisible, no error (string mode can't even see past NUL due to `strlen` at 302). CR-only (old Mac) files are one giant line: interior `\r`s end up inside values. A BOM after a leading blank line/space is not stripped and breaks/contaminates the first name/section line. UTF-16 config parses as garbage/empty rather than erroring. (BOM check itself is memory-safe: short-circuit means `start[1]`/`start[2]` are only read when prior bytes matched, and the reader NUL-terminates.)
- Trigger: Config saved by an editor in UTF-16, binary-corrupted config, BOM not at offset 0.
- Runtime effect: Partial/default settings with success return.
- Suggested fix: Validate input encoding before parsing (reject NUL bytes / UTF-16 BOM in the caller), or accept as documented limitation.

### [F6] No NULL guards; read errors indistinguishable from EOF — Severity: Low; Category: robustness / ignored errors
- Location: 137, 253, 262, 302
- Evidence: `ctx.num_left = strlen(string);` `file = fopen(filename, "r");` `while (reader(…) != NULL)`.
- Why wrong: `ini_parse_string(NULL,…)` crashes in `strlen`; `ini_parse(NULL,…)` passes NULL to `fopen` (UB); NULL `handler` crashes on first pair (but returns 0 for an empty file, masking the bug); NULL `reader`/`file` crash. Separately, `fgets` returning NULL on I/O error is treated as clean EOF — no `ferror` check — so a truncated read returns success; `fclose` result ignored (benign for read mode). `lineno` is `int`: >2^31 chunks is signed-overflow UB (only practical via F1 chunking of a huge file).
- Trigger: A future/other caller passing NULL (sole in-tree caller is NULL-guarded at config.c:1071, so not live today); disk/read failure mid-file on the currently-unused `ini_parse_file`/`ini_parse` path.
- Runtime effect: Crash on NULL; silently partial config on read error.
- Suggested fix: Guard `if (!string || !handler) return -1;` etc. at each entry point; in `ini_parse_file`, wrap reader or check `ferror(file)` after stream parse.

### [F7] Non-default build configs have OOB/infinite-loop edges (compiled out today) — Severity: Low; Category: conditional memory safety / portability
- Location: 25–37, 102–156
- Evidence: `while (offset == max_line - 1 && line[offset - 1] != '\n') { max_line *= 2; if (max_line > INI_MAX_LINE) max_line = INI_MAX_LINE; new_line = ini_realloc(line, max_line); … reader(line + offset, (int)(max_line - offset), stream)`
- Why wrong: If someone flips defines: `INI_MAX_LINE < INI_INITIAL_ALLOC` → realloc *shrinks* below `offset`, negative `(int)(max_line-offset)` passed to `fgets` (UB) and possibly no NUL in the shrunk buffer → OOB read in `rstrip`. `INI_INITIAL_ALLOC==1` (or stack `INI_MAX_LINE==1`) → `fgets(line,1)` consumes nothing and returns non-NULL forever → infinite loop (string reader instead returns NULL, so behaviour differs by entry point); realloc path with `max_line==1, offset==0` reads `line[-1]`. `max_line *= 2` is unchecked before the cap (overflow would require a prior huge realloc to succeed, so the realloc-failure `-2` normally intervenes), `(int)max_line` (137/150) goes negative for `max_line > INT_MAX`, and on the heap-without-realloc path `INI_MAX_LINE` is ignored entirely (`max_line = INI_INITIAL_ALLOC`, 107), so lines chunk at `INI_INITIAL_ALLOC-1` regardless of the documented cap. No `src/` override of these defines was found, but build-system `-D` flags were not checked.
- Trigger: Future build-flag change to enable realloc/long lines (the natural fix for F1!) without setting sane limits.
- Runtime effect: Hang or heap corruption in a config that today is safe.
- Suggested fix: Add compile-time asserts: `INI_MAX_LINE >= 8`, `INI_INITIAL_ALLOC >= 8 && INI_INITIAL_ALLOC <= INI_MAX_LINE`; clamp before doubling; cast-check against `INT_MAX`.

### [F8] Indented keys/sections after the first pair are swallowed as continuations, overwriting the previous setting — Severity: Medium; Category: state machine / silent corruption
- Location: 173–185 (branch order: comment → multiline → section → pair); handler config.c:573ff, caller config.c:1070–1073
- Evidence: `else if (*prev_name && *start && start > line) { … HANDLER(user, section, prev_name, start) }`
- Why wrong: After any pair, an indented `key2 = v` is delivered as a continuation of the previous key with value `"key2 = v"`, and an indented `[newsection]` likewise never switches section — subsequent unindented keys keep landing in the old section. Blank and comment lines do *not* clear `prev_name`, and a failed section header doesn't either, so continuation can resume across them. The first key under a section may be indented (section clears `prev_name`), making the failure start at the second key — very confusing to debug. Verified handler effect: `config_read_key` (config.c:573) exact-matches section `"client"` and converts values immediately via `atoi`/`atof` (config.c:576ff), so a continuation value like `"yres = 768"` delivered under the previous key converts to 0 (or a clamped bound) and overwrites that previous numeric setting, while the indented key itself is never applied. (Promoted from S1: mechanism and handler effect are now proven; only the shipped config's own indentation remains unknown, and the trigger is ordinary hand-indentation of the user-editable `config.ini` loaded at config.c:1070.)
- Trigger: Hand-indenting keys (or a section header) in `config.ini` under `[client]`, e.g. aligning values with leading spaces/tabs.
- Runtime effect: Indented settings silently not applied and the preceding numeric setting reset to 0/clamped; no parse error, and the caller ignores the return value anyway (S2).
- Suggested fix: If indentation isn't meant as continuation, build with `INI_ALLOW_MULTILINE=0` (unless a setting genuinely needs continuation values); alternatively only treat an indented line as continuation if it contains no `=`/`:` and doesn't start with `[`. Ensure any config writer never indents keys/headers and document it.

### [F9] `INI_ALLOW_NO_VALUE` path: bare names dropped after a prior error, and stale `prev_name` kept — Severity: Low; Category: conditional state machine (compiled out by default)
- Location: 224–234 (with `INI_ALLOW_NO_VALUE=1`; default 0, ini.h:163)
- Evidence: `else if (!error) { … name = rstrip(start); if (!HANDLER(user, section, name, NULL) && !error) error = lineno; }` — no `strncpy0(prev_name, …)` in this branch.
- Why wrong: (a) The whole no-value branch is gated on `!error`, so once any earlier line has errored, subsequent bare names are silently never delivered to the handler — inconsistent with normal pairs, which keep being delivered after an error (221, `INI_STOP_ON_FIRST_ERROR=0`). (b) `prev_name` is neither set to the bare name nor cleared, so an indented continuation following a bare name is delivered under the *previous pair's* key.
- Trigger: Future build enabling `INI_ALLOW_NO_VALUE=1` (e.g. for flag-style keys), plus a malformed line before a bare key, or an indented line after a bare key.
- Runtime effect: Flag settings silently lost after the first config typo; continuation values misrouted to an unrelated key.
- Suggested fix: Restructure to `else { if (INI_ALLOW_NO_VALUE) { …deliver…; strncpy0(prev_name, name, sizeof(prev_name)); } else if (!error) error = lineno; }` (compile-time branch as in the original).

## Suspected issues / needs runtime test

### [S2] Caller contract partly verified: parse return ignored (confirmed); string-setting copy unverified — Severity: Low (suspected remainder); Category: integration
- Location: config.c:1070–1076, 573ff; ini.c 183, 195, 221, 229 (handler args point into `line`/`section` buffers, overwritten next chunk); 237–247 (default: parsing continues after first error, only first error line returned)
- Evidence: `char* s = file_load("config.ini"); if(s) { … ini_parse_string(s, config_read_key, NULL); free(s); }` — return value discarded. Handler head (config.c:573–642): `strcmp(section, "client")`, `IMPORT_SETTING(…, atoi(value))` / `atof(value)` conversions.
- Why suspected: The ignored return is now confirmed, so F1/F3/F4/F8 partial-config cases apply with no diagnostic (counted in those findings, hence Low here to avoid double-counting). The NULL-`s` crash route is disproven — the sole caller NULL-guards `s`. Numeric handler args are consumed immediately in the checked handler head, with no pointer storage seen; what remains unverified is the `IMPORT_SETTING_STR(settings.name, name)` macro definition and the handler tail beyond the checked head — if the string setting stores the `value` pointer instead of copying, it dangles into the reused stack `line` buffer (and `s` is freed at config.c:1074). Handler return value for unknown keys was also not checked, but is moot while the caller ignores the parse return.
- How to test: Read the `IMPORT_SETTING_STR` macro definition and `config_read_key` tail for bounded copy vs pointer storage; run with a deliberately malformed config and observe whether anything is reported (expected: nothing).
- Suggested fix: Log/check the `ini_parse_string` return at config.c:1073; ensure the string macro copies with a bound.

### [S3] Value syntax surprises: no quote/escape processing — Severity: Low (suspected); Category: semantics
- Location: 210–217, 176–179
- Evidence: `value = lskip(value); rstrip(value);` — quotes, backslashes untouched.
- Why suspected: `"hello world"` keeps its quotes, `\n` stays two chars, and intentional leading/trailing spaces in a value are unrepresentable. Handler converts numerics with `atoi`/`atof` (config.c:576ff), so a quoted number parses as 0; whether the string setting (`IMPORT_SETTING_STR`, macro unchecked) strips quotes is unverified. Only a bug if config authors quote values (common habit).
- How to test: Check default/shipped config text and `config_read_key` string handling for quoted values.

## Gameplay / physics / feel risks
N/A directly — no gameplay, physics, rendering, or per-frame code; parsing is load-time and bounded (200-byte lines, ~300 bytes stack). Indirect risk only: F1/F2/F8 silently reverting settings (resolution, sensitivity, keybinds, etc., depending on what config holds) to defaults/wrong values, which presents as "my settings don't save/apply" rather than a crash.

## Suggestions (not bugs)
1. Pin the configuration explicitly in the build (define `INI_MAX_LINE`, `INI_ALLOW_MULTILINE`, `INI_ALLOW_INLINE_COMMENTS` deliberately) instead of inheriting vendored defaults, with a comment tying choices to the game's config format. Benefit: F1/F8/F3 become decisions, not accidents. Effort: trivial; risk: none if values match current defaults.
2. Add a tiny unit-test corpus for the parser (long line, indented keys, `[ sec ]`, `a ; b` value, BOM, CRLF, no trailing newline, empty file) asserting handler calls + return code. Benefit: locks semantics before any define flip (F7). Effort: small.
3. Replace `(ini_reader)fgets` cast (253) with a typed wrapper `static char* file_reader(char* s,int n,void* f){return fgets(s,n,(FILE*)f);}` — the cast between incompatible function-pointer types is technically UB, though it works on all mainstream ABIs. Benefit: portability/sanitizer cleanliness. Effort: trivial.
4. `#undef HANDLER` after `ini_parse_stream` (macro defined mid-function at 131–134 leaks to end of TU). Benefit: hygiene if file grows. Effort: trivial.
5. Consider `INI_HANDLER_LINENO=1` or logging the returned error line at the call site so malformed user config is diagnosable. Benefit: turns silent partial config into a visible message. Effort: small; risk: handler signature change ripples to `config_read_key`.

## Cross-file checks
- `src/ini.h` (full, 179 lines): default values for all `INI_*` switches quoted above; handler-lifetime and return-code contract (lines 64–75); `ini_reader` typedef (62). Needed to know which `#if` branches in `ini.c` are live.
- Recursive grep of `src/` for `ini_parse|INI_[A-Z_]+|ini_handler` excluding `ini.c`/`ini.h`: exactly one hit — `config.c:1073: ini_parse_string(s, config_read_key, NULL);`. No in-tree define overrides, no other entry point used. Call-site context (config.c:1070–1076: `file_load("config.ini")`, `if(s)` guard, return ignored, `free(s)`) and handler head indicators (config.c:573–642: `strcmp(section,"client")`, `IMPORT_SETTING`/`IMPORT_SETTING_STR`, `atoi`/`atof`) checked in verification pass 1; `IMPORT_SETTING_STR` macro definition and handler tail not checked, hence the S2/S3 remainder.
- Arithmetic spot-check: `ini_reader_string` write count vs `num` (see block table) — correct, no off-by-one.

## Coverage statement
Read all 305 lines of `src/ini.c` (1–305, single numbered dump) and all of `src/ini.h`; one batched grep across `src/` for callers/overrides, plus caller/handler context in verification pass 1. Could NOT verify: build-system `-D` flags that might override `INI_*` defaults (affects F7 liveness and F1/S1 severity), `IMPORT_SETTING_STR` macro definition and `config_read_key` tail beyond the checked head (S2/S3), the actual shipped config text format (quoting, line lengths — S3, F1 trigger likelihood; the indentation effect itself is F8), and runtime behaviour (no execution). Line numbers verified against the numbered output.

## Verification pass 1
- Source lines re-read: 305; findings checked: 10 (F1–F7, S1–S3) plus coverage table and suggestions; corrections: (1) S1 promoted to confirmed F8 with verified handler effect (exact-match section, atoi/atof overwrite of previous setting); (2) S2 rewritten with verified caller facts (s NULL-guarded, return ignored, numeric args consumed immediately) and downgraded Medium→Low to avoid double-counting F1/F3/F4/F8; (3) F6 trigger corrected — NULL-s route not live at sole caller, ferror route on unused entry points; (4) F7 overflow claim qualified and heap-without-realloc INI_MAX_LINE-ignored case added; (5) F5 BOM wording corrected (breaks/contaminates, not simply part of name/section); (6) S3 updated with handler atoi/atof evidence (quoted number → 0); (7) header/cross-file/coverage-statement updated with config.c:573–642/1070–1076 evidence and finding counts; (8) coverage-table cross-refs updated (173–186 S1→F8, 204–236 +F9); false positives removed/downgraded: none removed (F1–F7 all verified as stated; S2 downgraded as in (2), its NULL-s sub-claim disproven and removed); missed findings added: F9 (INI_ALLOW_NO_VALUE bare names dropped after prior error + stale prev_name, conditional/compiled-out); coverage fixes: garbled empty-line strchr expression corrected, cross-refs as in (8) — ranges already tiled 1–305 contiguously with no gaps/overlaps; remaining unverified: build-system -D flags overriding INI_* defaults, IMPORT_SETTING_STR macro definition and config_read_key tail/return value, shipped config.ini text, runtime execution.
