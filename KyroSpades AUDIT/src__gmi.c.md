# Audit: src/gmi.c

- **Size:** 51 lines, 1074 bytes.
- **Role:** Unfinished, text-message-based gamemode detector. `gmi_mode_detect_message()` lowercases a server/chat message, looks for a `game mode: ` / `gamemode: ` prefix, and sets the global `gmi_mode` (arena/babel/tdm/unknown); `gmi_tdm_kills[2]` and `gmi_parse_tdm()` are placeholders for TDM score tracking. Per `src/README.md:3` and a tree-wide symbol search, **no active translation unit other than `gmi.c` itself includes `gmi.h`, and CMake does not compile `gmi.c`** — it is retained reference/dead code.
- **Overall risk verdict: Low as shipped (inert, not built); Medium latent risk if re-enabled as-is.** No memory-safety bug was found in the code as written (null check, malloc-failure check, correct `(unsigned char)` cast for `tolower`, correct prefix offsets, matched `free` on all paths). The real problems are functional: exact-match parsing that rejects almost any realistic message variation, inconsistent/stale global state, and a TDM feature that is silently absent.

## Block-by-block coverage

| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1–8 | Preamble/includes | Blank line, commented-out `network.h`, includes `<stdlib.h>`, `<ctype.h>`, `<string.h>`, `gmi.h`, `log.h` | OK; all includes used |
| 9–10 | Globals | `gmi_mode = GMI_MODE_UNDETECTED`; `gmi_tdm_kills[] = {0,0}` | F2, F3 (never reset/updated), S3 |
| 11–23 | `gmi_mode_detect_message()` entry + lowercase copy | Null check, `strlen`, `malloc(length+1)`, malloc-failure return, per-char `tolower((unsigned char)…)`, NUL-terminate | OK memory-wise; S2, S5 |
| 24–32 | Prefix search | `strstr` for `"game mode: "` (+11) else `"gamemode: "` (+10), else `goto end` | Offsets verified correct; F1, F2, S1, S4 |
| 33–47 | Classification, logging, cleanup | Exact `strcmp` of remainder vs `arena`/`arena by yourself`/`babel`/`tdm`; else `UNKNOWN` + log; success log; `free(lower)` | F1, F2, F4, S3, S4 |
| 48–51 | `gmi_parse_tdm()` | Empty stub; not declared in `gmi.h` | F3 |

## Confirmed bugs

### [F1] Exact `strcmp` on the whole remainder rejects any trailing/leading variation — Severity: Medium (latent; currently inert); Category: logic / fragile parsing of untrusted text; Location: lines 26–41
- **Evidence:** `if(!strcmp(ptr, "arena") || …) … else if(!strcmp(ptr, "tdm")) … else { gmi_mode = GMI_MODE_UNKNOWN; … }` where `ptr` is everything after the prefix.
- **Why wrong:** The remainder must be byte-for-byte the mode name and nothing else. Any of these realistic server strings fails: `"Game mode: TDM\n"` (trailing newline — the single most likely framing), `"Game mode: tdm "` , `"Game mode: tdm!"`, `"Game mode:  tdm"` (double space), `"Game mode:\ttdm"` (prefix itself won't match), `"Game mode: tdm (first to 50)"`, or a message with colour/control codes after the name. The special case `"arena by yourself"` (line 34) shows the author already hit one such variant and patched it by enumeration rather than by parsing.
- **Trigger:** Re-enable the detector and feed it a newline-terminated announcement — detection lands in `UNKNOWN` every time.
- **Effect:** Feature silently never works (or works only for one exact server message format), and per F2 it actively overwrites a previously correct mode with `UNKNOWN`.
- **Suggested fix:** After the prefix, skip leading whitespace, then compare a bounded token: e.g. trim trailing whitespace/punctuation in-place on the `lower` copy, or use a table of `{name, mode}` with `strncmp(ptr, name, strlen(name))` plus a check that the next char is not alphanumeric. Keep `"arena by yourself"` as a table entry checked before `"arena"`.

### [F2] Inconsistent, sticky global state: near-misses keep a stale mode, unknown values clobber a known one, nothing ever resets — Severity: Low (Medium if re-enabled across server switches); Category: state machine / stale state; Location: lines 9, 30–41
- **Evidence:** No prefix match → `goto end` with `gmi_mode` untouched (lines 30–32); prefix match with unrecognised value → `gmi_mode = GMI_MODE_UNKNOWN` (line 38); no reset function exists in the file or header.
- **Why wrong:** Three different outcomes for "this message didn't tell us the mode": stale previous value, `UNKNOWN`, and (initially) `UNDETECTED`. On disconnect/reconnect to a different server, the old server's mode persists until a perfectly-formed announcement arrives; conversely one malformed/unknown announcement (see F1) destroys a correct detection. `"Game Mode : tdm"` (space before colon) doesn't even match the prefix, so it silently keeps the stale mode rather than reporting unknown.
- **Trigger:** Detect `tdm` on server A, join a babel server whose announcement has a trailing newline → mode becomes `UNKNOWN`; join one with no announcement → mode still reports `tdm`.
- **Effect:** Any future HUD/scoring logic keyed on `gmi_mode` shows the previous match's mode — wrong-mode UI with no error anywhere.
- **Suggested fix:** Add `gmi_reset()` (mode → `UNDETECTED`, kills → 0) called on disconnect/map load; decide one policy for unrecognised values (prefer: only downgrade to `UNKNOWN` if currently `UNDETECTED`, or always overwrite — but document it).

### [F3] TDM score feature is silently absent: empty stub, undeclared, counter never touched — Severity: Low; Category: feature silently not working / dead code; Location: lines 10, 49–51
- **Evidence:** `void gmi_parse_tdm(char* message) { }` (unused parameter, empty body); `gmi.h` declares only `gmi_mode`, `gmi_tdm_kills[2]`, `gmi_mode_detect_message` — `gmi_parse_tdm` is not declared, so no other TU is given a declaration to call it through (calling it without adding one would be an implicit-declaration error in C99+). Tree-wide grep: `gmi_tdm_kills` appears only at its definition and its `extern` declaration — never incremented, read, or reset.
- **Why wrong:** Anyone wiring up TDM scoring from the header would find a kills array that is always `{0,0}` and no parser to call.
- **Trigger:** Any future integration attempt; currently nil because the file isn't compiled (README confirms unfinished/reference status, which mitigates this to Low).
- **Effect:** None today; a trap for whoever revives the module.
- **Suggested fix:** Either implement + declare `gmi_parse_tdm` (with the reset from F2), or delete the stub and counter until implemented so the header doesn't advertise them.

### [F4] Untrusted remainder logged raw and unbounded; success logged on every match — Severity: Low; Category: log injection / spam; Location: lines 39, 43
- **Evidence:** `log_info("unknown mode %s", ptr);` and `log_info("DETERMINED GAMEMODE: %s", ptr);` — `ptr` is the entire rest of a server-controlled message.
- **Why wrong:** Not a format-string bug (`%s` is correct), but embedded newlines/ANSI escapes in `ptr` forge log lines / inject terminal escapes, and because of F1 the unknown branch is the common path, so one long chat message containing `game mode: ` dumps its whole tail into the log. Line 43 also logs on *every* matching message, even if the mode didn't change.
- **Trigger:** Server (or, if chat is ever fed in, any player) sends `game mode: <newline>fake log line…`.
- **Effect:** Log forgery/noise; minor DoS-by-log-volume only.
- **Suggested fix:** Log a bounded, sanitised token (e.g. `%.32s` after stripping control chars), and only log when `gmi_mode` actually changes.

## Suspected issues / needs runtime test

### [S1] No anchoring/word boundary: first substring anywhere wins, incl. inside other words or quoted chat — Severity: Low–Medium if fed general chat; Category: spoofing / false positive; Location: lines 26–29
- **Evidence:** `strstr(lower, "game mode: ")` — matches inside `"endgame mode: tdm"` and inside any sentence quoting the phrase; the first occurrence of the preferred `"game mode: "` spelling wins even if a later one is the real announcement, and that spelling is tried before `"gamemode: "` regardless of position — so `"gamemode: babel … game mode: tdm"` yields tdm, and a malformed/unknown `"game mode: …"` match suppresses any `"gamemode: "` fallback (the `else if` at line 28 is never reached).
- **Why suspected, not confirmed:** There is no caller, so what messages would be fed in (server announcements only vs all chat) is unknown. If all chat is fed in, any player typing `game mode: babel` flips the local detector.
- **How to test:** Decide the intended input source when reviving; unit-test `"endgame mode: tdm"`, `"he said game mode: babel lol"`, a message containing two prefixes, and both spellings in either order (incl. malformed preferred spelling + valid `gamemode:`). Fix by anchoring to message start (after stripping colour codes) or requiring a word boundary before the prefix.

### [S2] API contract requires NUL-termination but doesn't say so; no length parameter — Severity: Low; Category: untrusted-input contract; Location: lines 12–15, `gmi.h:15`
- **Evidence:** `void gmi_mode_detect_message(char* message)` immediately calls `strlen(message)`. Embedded NULs truncate parsing; a non-terminated network buffer would be over-read by `strlen`/`strstr`.
- **Why suspected:** With no caller, whether the eventual input is guaranteed NUL-terminated is unverifiable. The parameter is also non-`const` despite never being mutated, inviting callers to pass writable buffers / preventing `const char*` and (in C++) string literals.
- **How to test:** Inspect the intended call site when reviving. Fix: `const char*` at minimum, ideally `(const char* message, size_t length)` with bounded search.

### [S3] Plain global mutated with no synchronisation — Severity: Low; Category: data race (formal UB); Location: lines 9–10, 34–38
- **Evidence:** `gmi_mode`/`gmi_tdm_kills` are bare globals written by the parser; nothing documents which thread may call it or read them.
- **Why suspected:** No caller exists today. If revived with parsing on a network thread and reads on the render thread, that's a C data race (in practice an enum-sized store is atomic on common platforms, so likely benign, but formally UB and TSan will flag it).
- **How to test:** When integrating, note the calling thread; run a TSan build. Fix if needed: `_Atomic enum gmi_mode` or confine calls to the main thread and document it.

### [S4] Mode/prefix vocabulary may be incomplete — Severity: Low; Category: coverage; Location: lines 26–36
- **Evidence:** Only `arena`, `arena by yourself`, `babel`, `tdm` and two prefix spellings are recognised; everything else is `UNKNOWN`/ignored.
- **Why suspected:** The full set of mode strings real servers announce cannot be determined from this file, and I did not invent one. `"gamemode:tdm"` (no space), `"mode: tdm"`, etc. all miss.
- **How to test:** Collect sample announcements from target servers (the `unknown mode %s` log at line 39 is actually a reasonable discovery mechanism once F4's bounding is applied) and extend the table from F1's fix.

### [S5] Allocation failure and empty/unmatched input are indistinguishable from "no announcement" — Severity: Low; Category: ignored error; Location: lines 13–18
- **Evidence:** `if(!message) return;` and `if(!lower) return;` — silent, mode left stale (compounds F2). Empty string is handled safely (malloc(1), no match, freed) but also silently.
- **Why suspected:** Returning silently on OOM is defensible for a cosmetic detector; it's only a problem combined with F2's stale state. `malloc(length + 1)` overflow would require a `SIZE_MAX`-length string, which cannot exist as a valid C string in the address space — checked and dismissed as non-exploitable.
- **How to test:** Fault-inject malloc failure if this is ever made load-bearing. Fix: at most a debug-level log; the F2 reset/policy change matters more.

## Gameplay / physics / feel risks

N/A directly: no physics, timing, input, or rendering code, and the module is not compiled or called, so it cannot affect gameplay today. The latent gameplay-adjacent risk is F1+F2: if a HUD/scoreboard is ever keyed on `gmi_mode`, it would show the wrong mode (or `UNKNOWN`) in ordinary conditions, and F3 means TDM kill counts would read 0–0 forever.

## Suggestions (not bugs)

1. **Drop the malloc/copy entirely.** Compare case-insensitively in place (`strncasecmp`-style helper or a small ASCII fold compare against the prefix + mode table). Benefit: no allocation per message, no failure path (S5), `const`-correct (S2); trivial at chat-message rates either way, so this is about simplicity, not speed. Effort: small; risk: low (must handle non-ASCII bytes — compare only ASCII letters).
2. **Table-driven modes.** One `{const char* name; enum gmi_mode mode;}` table replaces the if/else chain and makes S4 additions one line. Benefit: extensibility; effort: small.
3. **Declare or delete `gmi_parse_tdm`** and mark the parameter unused if kept, to silence `-Wunused-parameter` when the file is added back to the build (F3). Also remove the commented-out `#include "network.h"` (line 2) or restore it — dead includes rot.
4. **Return a status** (`bool`/new mode) from `gmi_mode_detect_message` so a future caller can react to changes instead of polling the global; pairs with F4's log-on-change. Effort: small, but changes the header contract — do it before first integration, not after.
5. **Unit tests on revival:** the F1/S1 example strings above are a ready-made test corpus; the function is pure apart from the global, so tests are cheap.

## Cross-file checks

- `src/gmi.h` (lines 1–17, read in full — small header, needed for the contract): enum values `UNDETECTED/UNKNOWN/ARENA/BABEL/TDM`; `extern` declarations match the definitions (`gmi_tdm_kills[2]` vs `[] = {0,0}` — consistent); `gmi_parse_tdm` absent (F3); non-`const` parameter (S2).
- Tree-wide grep of `/mnt/data/game_src_audit/src` for `gmi_mode`, `gmi_tdm_kills`, `gmi_mode_detect_message`, `gmi_parse_tdm`, `GMI_MODE_`, `gmi.h`: hits only in `gmi.c`, `gmi.h`, and `src/README.md:3` (states the module is unfinished, unincluded, and not compiled by CMake). This establishes the "inert" severity calibration and that there are no callers whose input guarantees could be checked (S1, S2).
- Arithmetic check: `len("game mode: ") == 11`, `len("gamemode: ") == 10` — the `ptr += 11` / `ptr += 10` offsets at lines 27/29 are exactly right, and `ptr` can at worst point at the terminating NUL, so lines 34–43 are in-bounds.
- Not consulted: `log.h` (the `log_info` signature is assumed printf-like from usage at lines 39/43; if it were not variadic-printf, F4's assessment would need revisiting).

## Coverage statement

Read every line of `src/gmi.c` (lines 1–51 of 51, 1074 bytes) from numbered output, plus `src/gmi.h` in full and the grep hits listed above. Could not verify: `log_info`'s actual signature/behaviour (log.h not read); whether CMake truly excludes the file (taken from README + absence of includers, build files not read); what real server announcement strings look like (S4); and any runtime behaviour, since the module has no caller to exercise. No other files were read.

## Verification pass 1
- Source lines re-read: 51; findings checked: 9 (F1–F4, S1–S5; suggestions 1–5 also checked, all concrete and correct).
- Corrections: 4 — (1) role wording: no *active* TU other than `gmi.c` itself (line 6) includes `gmi.h`; (2) coverage-table finding-ID mapping completed (S3 on lines 9–10, S4 on 24–32, S3/S4 on 33–47); (3) F3 softened: header gives no declaration for `gmi_parse_tdm` (a TU could add its own), rather than it being impossible to call; (4) S1 corrected/expanded: preferred `"game mode: "` spelling beats `"gamemode: "` regardless of position and suppresses fallback, not simply first-occurrence-wins.
- False positives removed/downgraded: none. F1–F4 line numbers, evidence, reachability (latent/inert calibration) and severities re-verified; offsets 11/10, null/malloc checks, `(unsigned char)` cast, and `free` on all paths confirmed, so no missed memory-safety bug.
- Missed findings added: none (the prefix-priority/no-fallback sub-case found on re-scan was folded into S1 as correction 4, not a new ID).
- Coverage fixes: ranges already tiled 1–51 contiguously with correct block names; only the ID-mapping completion in correction 2.
- Remaining unverified: CMake exclusion (README.md:3 only; build files not read); downstream `log_log` printf semantics (verification checked only the `log.h:30` variadic `log_info` macro forwarding); real server announcement strings, intended caller input source and threading (S1–S4); runtime behaviour (module inert, no caller). Cross-file grep re-confirmed `gmi*`/`GMI_MODE_` hits only in `gmi.c`, `gmi.h` (enum 5–10, externs 13–14, declaration 15) and `README.md:3`, apart from unrelated `gmi_y` in `hud.c`.
