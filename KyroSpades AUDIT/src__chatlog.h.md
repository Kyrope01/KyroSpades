# Audit: src/chatlog.h

- **Size:** 57 lines, 2104 bytes.
- **Role:** Public interface for the chat-log HUD tab. It declares the shared `hud_chatlog` object and two hooks (`chatlog_search_active`, `chatlog_search_text_input`) that let `main.c`'s global text-input dispatcher route raw UTF-8 into the chatlog find-in-chat search bar. All behaviour (rendering, selection, copying, searching) lives in `chatlog.c`; this header contains no executable code, no macros beyond the include guard, and no types of its own.
- **Overall risk verdict: Low.** Declaration-only header; the three declarations match their definitions and sole external call site found by grep. No confirmed bugs. Residual risk is contract underspecification (termination/encoding/lifetime of the `utf8` parameter, exact semantics of "active") and minor coupling/portability nits, detailed below.

## Block-by-block coverage

| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1–18 | License banner | GPL-3.0-or-later copyright notice | OK |
| 19–23 | Include guard + `#include "hud.h"` | `CHATLOG_H` guard; pulls in complete `struct hud` definition for line 39 | OK; coupling noted in Suggestions 1, 4 |
| 24–38 | Feature doc comment | Documents chat-log tab: ESC-menu HUD, channel-0 history, colour codes, mouse select + Ctrl+C/right-click copy, hidden when disconnected, Ctrl+F/Cmd+F find bar, Enter/F3/Down (+Shift) match navigation, Esc closes | Behaviour claims not verifiable from this file (impl. in `chatlog.c`, out of scope); see Coverage |
| 39 | `extern struct hud hud_chatlog;` | Declares the HUD instance defined in `chatlog.c:2479` | OK; duplicate declaration also at `hud.h:80` (legal, redundant) — Suggestion 1 |
| 40–53 | Search-hook doc comment | Explains hand-rolled search bar (no microui textbox) and that `main.c::text_input()` consults the hooks, forwarding only when the bar is open and the chatlog HUD is active, then returning early | Matches call site `main.c:2042–2043`; semantics split noted in S2 |
| 54–55 | `chatlog_search_active` / `chatlog_search_text_input` declarations | `int (void)` predicate (non-zero = accepting input); `void (const char* utf8)` sink for raw UTF-8 | Signatures match definitions `chatlog.c:1391/1395`; contract gaps S1, S2; `int`-vs-`bool` Suggestion 2 |
| 56–57 | Blank line + `#endif` | Closes include guard | OK |

## Confirmed bugs

None found. Confidence basis:

- The file contains only comments, an include guard, one `#include`, and three declarations — there is no code path in which memory, arithmetic, control-flow, GL-state, or frame-timing defects could exist in this file itself.
- Each declaration was cross-checked against its definition by symbol grep: `struct hud hud_chatlog = { ... }` at `chatlog.c:2479` (non-`static`, so the `extern` at line 39 is correct — not a tentative definition, no multiple-definition risk); `int chatlog_search_active(void)` at `chatlog.c:1391` and `void chatlog_search_text_input(const char* utf8)` at `chatlog.c:1395` match lines 54–55 exactly, including `const`-correctness on the input pointer.
- The documented dispatcher contract (lines 46–52: forward only when on the chatlog HUD and the bar is open, then return early) matches the sole external call site found, `main.c:2042–2043`: `if(hud_active == &hud_chatlog && chatlog_search_active()) { chatlog_search_text_input(utf8); ...`.
- The duplicate `extern struct hud hud_chatlog;` at `hud.h:80` is a redundant declaration of identical type, which is legal C and harmless at link time (not an ODR/multiple-definition issue).
- Include-guard name `CHATLOG_H` is defined once and correctly paired (lines 20–21, 57); no other file in `src/` was found including this header in a cycle (`hud.h` does not include `chatlog.h`, per the include grep).

## Suspected issues / needs runtime test

### [S1] `utf8` parameter contract unspecified (termination, validity, lifetime; null/empty already handled by callee) — Severity: Low; Category: API contract / untrusted input; Location: lines 47, 55
- **Evidence:** `void chatlog_search_text_input(const char* utf8);` with doc only saying "route raw UTF-8 characters into the search query buffer". Verification of the callee head shows `chatlog.c:1396` guards `if(!search_visible || !utf8 || !*utf8) return;`, then `strlen(utf8)` at 1397 and a control-byte-rejection comment at 1398–1402; the internal paste caller also null/empty-checks `clip` at `chatlog.c:1430–1431`.
- **Why suspect:** The header never states that `utf8` must be NUL-terminated (as the callee's `strlen` at `chatlog.c:1397` requires), must be valid UTF-8 (vs. arbitrary bytes from the OS/text-input layer or a paste buffer — note the internal caller `chatlog.c:1432` passes a variable named `clip`), or whether the callee copies vs. retains the pointer. The `NULL`/empty crash sub-case is disproved by the guard at `chatlog.c:1396`; a non-terminated buffer from any present/future caller would still over-read in `strlen`; invalid UTF-8 could corrupt the query buffer or match highlighting. Validity/lifetime handling beyond the callee head (lines 1395–1402) was not inspected, so those parts cannot be confirmed or cleared here.
- **Trigger/test:** `NULL`/`""` are verified safe by inspection at `chatlog.c:1396` (regression-test only); test a lone continuation byte (`"\x80"`), a truncated multi-byte sequence (`"\xC3"`), and a very long paste; run under ASan/UBSan and confirm no crash and sane query contents.
- **Effect if real:** Over-read on a non-terminated buffer, or garbled search query on malformed clipboard/IME input (not a `NULL`/empty crash — guarded at `chatlog.c:1396`).
- **Suggested fix:** Document the precondition at lines 41–53 (e.g. "NULL/empty tolerated, otherwise NUL-terminated, copied before return; invalid sequences are dropped"). The null/empty guard already exists at `chatlog.c:1396` (do not re-add it); ensure UTF-8 validation beyond the control-byte rejection noted at 1398–1402 is consistent with the rest of the text pipeline.

### [S2] "Active" semantics split between callee and dispatcher — Severity: Low; Category: API contract / state machine; Location: lines 48–52, 54
- **Evidence:** Doc says routing happens "only when the bar is actually open and we're sitting on the chatlog HUD", but `chatlog_search_active()` is documented (lines 50–51) only as "non-zero when the bar is open and accepting input" — the HUD check is performed by the caller (`main.c:2042`), not promised by the predicate.
- **Why suspect:** The current sole caller does both checks, so no bug is observable today. But the header invites a future caller to treat `chatlog_search_active()` alone as sufficient, which would route typed characters into a hidden search bar (swallowing input meant for chat/game) if the bar was left open while switching HUDs. Whether the bar auto-closes on HUD switch is implementation behaviour not stated here.
- **Trigger/test:** Open find bar, switch away from chatlog HUD via ESC menu, type, switch back; verify keystrokes were not captured and query state is as intended. Also grep-confirm no new callers rely on the predicate alone.
- **Effect if real:** Silently swallowed text input / mysteriously pre-filled search query.
- **Suggested fix:** Either fold the `hud_active == &hud_chatlog` check into `chatlog_search_active()` (making the predicate self-contained) or state explicitly in the comment that callers must also verify the active HUD.

### [S3] No C++ linkage guards — Severity: Low; Category: portability; Location: lines 20–57 (whole file)
- **Evidence:** No `#ifdef __cplusplus / extern "C"` wrapper around lines 39, 54–55.
- **Why suspect:** Harmless in the current all-C tree (all includers found are `.c` files: `chatlog.c`, `hud.c`, `main.c`, `teamplay.c`). If any C++ translation unit ever includes this header, the three symbols get C++ mangling and the link fails with undefined references — a confusing failure for a header that otherwise looks includable anywhere.
- **Trigger/test:** Compile a one-line `.cpp` including `chatlog.h` and referencing `hud_chatlog`; check link result.
- **Effect if real:** Build break only, no runtime effect.
- **Suggested fix:** Add standard `extern "C"` guards if C++ inclusion is ever anticipated; otherwise explicitly note "C only" — low priority either way.

## Gameplay / physics / feel risks

N/A for physics: no simulation, timing, collision, or rendering code or constants in this file. The only feel-adjacent risks are input-routing ones already captured as S2 (search bar potentially swallowing keystrokes) and the unverified doc claims at lines 28–37 (copy gestures, find navigation keys, hidden-when-disconnected) whose correctness depends entirely on `chatlog.c`. Per-keystroke cost of the two hook calls is negligible; no hot-path concern.

## Suggestions (not bugs)

1. **Deduplicate / decouple the `hud_chatlog` declaration.** `hud.h:80` already declares `extern struct hud hud_chatlog;`, and line 39 only needs `struct hud` to be a declared tag, not complete. Either drop line 39 (relying on `hud.h`) or replace `#include "hud.h"` (line 23) with a forward declaration `struct hud;` and keep this header self-contained and cheap to include. Benefit: less compile-time coupling (every includer currently transitively pulls `hud.h` → `window.h` etc.) and one canonical declaration. Risk/effort: low, but check includers that implicitly rely on getting `hud.h` via `chatlog.h` (e.g. `teamplay.c`, see 3).
2. **Return `bool` from `chatlog_search_active`.** Line 54's `int` + "returns non-zero" prose (line 50) is a C89-ism; `bool` (if `<stdbool.h>` is already pulled in via `hud.h`, as `hud.h:39` uses `bool`) makes the predicate self-documenting. Benefit: clarity. Risk: trivial signature churn at definition + one call site.
3. **Remove the unused include in `teamplay.c:13`.** Symbol grep found no use of `hud_chatlog`, `chatlog_search_active`, or `chatlog_search_text_input` in `teamplay.c`, and this header exports no macros/types it could be using. Benefit: faster builds, clearer dependencies. Risk: it may be (ab)used to transitively obtain `hud.h` declarations — verify by compiling after removal. (Fix is in `teamplay.c`, noted here because it concerns this header's includer set.)
4. **Project-prefix the include guard** (e.g. `KYROSPADES_CHATLOG_H`). `CHATLOG_H` is generic enough to collide with a third-party header in the include path, which would silently turn this header into a no-op and produce baffling "undeclared identifier" errors. Benefit: collision-proofing. Risk/effort: near zero.
5. **Document state lifecycle in the header comment:** whether the search query/bar-open state persists across HUD switches, disconnect/reconnect, and channel changes. Lines 28–37 describe visibility ("hidden when not connected") but not state retention, which is exactly the kind of contract future callers guess at. Benefit: prevents S2-class misuse. Effort: a few comment lines once behaviour is confirmed in `chatlog.c`.

## Cross-file checks

One batched symbol grep over `/mnt/data/game_src_audit/src` (recursive) for `hud_chatlog`, `chatlog_search_active`, `chatlog_search_text_input`, and `chatlog\.h`, plus the `struct hud` definition head in `hud.h`. Snippets consulted:

- `chatlog.c:2479` — `struct hud hud_chatlog = {` (definition; confirms `extern` correctness). Callback members at 2480–2488 not audited.
- `chatlog.c:1391` — `int chatlog_search_active(void) {`; `chatlog.c:1395` — `void chatlog_search_text_input(const char* utf8) {` (signature match; verification also saw `chatlog_search_active` returns only `search_visible` at 1392, and the `chatlog_search_text_input` head guard/`strlen`/control-byte comment at 1396–1402 — rest of body not read).
- `chatlog.c:1432` — internal call `chatlog_search_text_input(clip);` (`clip` from `window_clipboard()`, null/empty-checked at 1430–1431; motivates the remaining S1 paste-input concern).
- `main.c:2042–2043` — dispatcher guard + forwarding call (confirms lines 46–52 contract).
- `hud.h:30–42` — `struct hud` definition head (confirms line 23's include supplies the complete type; also shows `bool` already in use at `hud.h:39`).
- `hud.h:80` — duplicate `extern struct hud hud_chatlog;` (Suggestion 1).
- `hud.c:317, 327, 333, 342, 558, 6497, 6964` — other `hud_chatlog` uses (ctx alloc/free, nav button); noted for context, not audited.
- Includers of `chatlog.h`: `chatlog.c:29`, `hud.c:98`, `main.c:84`, `teamplay.c:13` (last one apparently unused — Suggestion 3).

No whole other file was read.

## Coverage statement

Read all 57 lines of `src/chatlog.h` (1–57, numbered output) and audited every block above. Cross-file evidence is limited to the grep snippets listed; function bodies in `chatlog.c` (beyond the heads at 1391–1402 and paste caller at 1427–1432 inspected in verification — including full UTF-8 validation/copying in `chatlog_search_text_input`, whether the search bar closes on HUD switch/disconnect, and whether the line 28–37 feature claims — channel-0 history, colour-code preservation, Ctrl+C/right-click copy, find highlighting/navigation keys — actually hold) were **not** read and could not be verified within this assignment's scope. Build-system inclusion of `chatlog.c` was likewise not checked. Findings S1–S3 are therefore explicitly labelled suspected pending those checks.

## Verification pass 1
- Source lines re-read: 57; findings checked: 8 (0 confirmed, S1–S3, Suggestions 1–5); corrections: 2 — (1) S1 narrowed: `NULL`/empty crash sub-claim and redundant add-a-null-guard fix removed, since `chatlog.c:1396` already guards `!utf8 || !*utf8` (paste caller also guards `clip` at 1430–1431), leaving only termination/validity/lifetime contract gaps (`strlen` at 1397); (2) verdict/cross-file/coverage wording updated to record the verified callee heads (`chatlog_search_active` returns only `search_visible` at `chatlog.c:1392`, confirming S2's split; text-input head 1396–1402) instead of "bodies not read / null-check unknown". All other cross-file claims re-grepped and confirmed: definitions `chatlog.c:1391/1395/2479`, dispatcher `main.c:2042–2045`, duplicate decl `hud.h:80`, `bool`/`<stdbool.h>` at `hud.h:39/24`, includers `chatlog.c:29`, `hud.c:98`, `main.c:84`, `teamplay.c:13` (no `hud_` use in teamplay.c), `CHATLOG_H` only at lines 20–21.
- False positives removed/downgraded: S1 `NULL`/empty crash sub-claim removed (partial; S1 kept at Low for termination/validity/lifetime); no severity downgrades, no promotions.
- Missed findings added: none — block-by-block re-scan (license, guard, include, doc comments, `extern` at 39, prototypes at 54–55) found no other defect in this declaration-only header.
- Coverage fixes: none — table already tiles 1–57 contiguously with ranges matching source.
- Remaining unverified: `chatlog.c` bodies beyond 1391–1402/1427–1432 (full UTF-8 validation, copying/lifetime, bar close on HUD switch/disconnect), line 28–37 feature claims, build-system inclusion of `chatlog.c`, C++-inclusion link test (S3), compile-after-removal for Suggestion 3.
