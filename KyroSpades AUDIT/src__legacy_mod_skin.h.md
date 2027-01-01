# Audit: src/legacy_mod_skin.h

- **Lines/bytes:** 16 lines, 601 bytes.
- **Role:** A tiny header-only predicate, `legacy_mod_reload_suffix()`, that whitelists five imported semi/rifle skin names (`USP-S BluePrint`, `USP-S RoyalBlue`, `Desert Eagle Asiimov`, `Desert Eagle Blaze`, `M9 Diamond`) which are allowed to use a skin-specific reload sound in the rifle/semi reload case. Other rifle/semi skins fall back to the pre-existing/default reload-sound behaviour, per the comment at lines 7–8; in the caller, non-rifle categories and `sound_index == 0` bypass this predicate entirely (see Cross-file checks). Its sole in-tree caller found by grep is `sound_uses_skin_suffix()` in `skins.c`.
- **Overall risk verdict:** **Low.** The logic is a bounded exact-match scan over a compile-time constant table; there is no allocation, indexing by external data, arithmetic, GL, or state. The only real exposures are contractual (no `NULL`/termination guard on the input string) and maintainability drift between this hardcoded list and the shipped sound resources. No confirmed bug was found; the five literals were verified character-for-character against the resource manifest.

## Block-by-block coverage

| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1–2 | Include guard open | `#ifndef LEGACY_MOD_SKIN_H` / `#define LEGACY_MOD_SKIN_H` | OK. Guard name is file-specific; collision risk negligible. |
| 3 | Blank separator | — | OK |
| 4–5 | Includes | `<stdbool.h>` for `bool`/`true`/`false`; `<string.h>` for `strcmp` | OK. Self-contained: every identifier used is declared by these two headers. No transitive-include reliance. |
| 6 | Blank separator | — | OK |
| 7–8 | Rationale comment | States only these imported packs supply reload sounds; pre-existing skins keep the default reload sound | OK, and corroborated by the resource list (see Cross-file checks). This comment is the only statement of the function's contract — notably it does not state a non-`NULL` precondition (S1). |
| 9 | Function signature | `static inline bool legacy_mod_reload_suffix(const char* name)` | OK linkage-wise: `static inline` in a header avoids multiple-definition link errors and unused-function warnings in translation units that include but don't call it. Naming is misleading (returns a bool, not a suffix; parameter is really a skin suffix) — Suggestion 1. No `NULL` contract — S1. |
| 10–11 | Name table | `static const char* const names[] = { ... }` with the five skin names | OK. Both the array and its pointers are `const`; string literals have static storage duration, so no lifetime/UAF issue. `static` inside the function avoids rebuilding the pointer array per call. All five literals match shipped resource names exactly, including the idiosyncratic capitalisation `BluePrint`, `RoyalBlue`, `Asiimov` (verified against `CMakeLists.txt`). Drift risk if resources change — S3. |
| 12 | Loop header | `for (unsigned i = 0; i < sizeof(names)/sizeof(names[0]); ++i)` | OK. Bound is derived from the array, so adding/removing an entry cannot desynchronise the count (no off-by-one, no hardcoded `5`). `unsigned` vs `size_t` comparison: `i` is promoted to `size_t`; with 5 elements overflow/wraparound is impossible. Style only — Suggestion 3. |
| 13 | Match test | `if (strcmp(name, names[i]) == 0) return true;` | Correct exact-match semantics. Byte-wise, locale-independent, case- and whitespace-sensitive — S2. Dereferences `name` unconditionally — S1. Early return on first match; table has no duplicates, so order is irrelevant. |
| 14 | Fallthrough | `return false;` | OK. Empty string, unknown skin, and near-miss spellings all return `false` (default reload sound) rather than erroring — consistent with the stated preserve-old-behaviour intent. |
| 15 | Function close | `}` | OK |
| 16 | Include guard close | `#endif` | OK. No trailing comment on `#endif`, harmless at this size. |

## Confirmed bugs

None found. Confidence basis:

- Every line was read; the function is 7 lines of executable code with a single bounded loop.
- The loop bound is computed from the array itself, eliminating count-mismatch OOB reads of `names[]`.
- No allocation, freeing, pointer arithmetic, casts, division, floating point, or mutable state exists to go wrong; re-entrancy/threading are non-issues (read-only static data).
- All five string literals were cross-checked against the shipped resource filenames in `CMakeLists.txt` (kv6 model, png, `semishoot(...)` and `semireload(...)` wav entries) and match exactly, so there is no typo silently disabling the feature for a listed skin.
- The sole caller found (`skins.c:321`) evaluates `suffix[0]` before this function can be reached (short-circuit `&&`), so a `NULL` argument cannot reach line 13 through the current call graph — it would fault earlier in the caller. That is why the missing `NULL` guard is filed as suspected/defensive (S1), not confirmed.

## Suspected issues / needs runtime test

### [S1] No `NULL` / NUL-termination guard on `name` — Severity: Low (suspected)
- **Category:** Crash / null deref; undocumented precondition.
- **Location:** Line 9 (signature), line 13 (`strcmp(name, names[i])`).
- **Evidence:** `if(strcmp(name,names[i]) == 0) return true;` — `name` is dereferenced with no check, and neither the comment (lines 7–8) nor the signature documents that it must be non-`NULL` and NUL-terminated.
- **Why possibly wrong:** `strcmp(NULL, ...)` is UB and in practice segfaults. Likewise, a non-terminated fixed-size buffer passed as `name` makes `strcmp` read past its end until it happens to hit a zero byte (OOB read; could also false-match garbage). The current sole caller, `skins.c:321`, is `return suffix[0] && (category != SKIN_RIFLE || sound_index == 0 || legacy_mod_reload_suffix(suffix));` — it dereferences `suffix` first, so `NULL` is unreachable *today*. A non-terminated buffer with at least one readable byte would not fault at `suffix[0]` itself, however — the OOB read would occur in this header's `strcmp` (or in any upstream string handling, which was not verified). The risk is a future/second caller (or a refactor of that condition, e.g. reordering the `||` chain) silently inheriting a crash.
- **Trigger/specific case:** Any new call site passing a possibly-`NULL` skin suffix (e.g. "no skin selected" represented as `NULL` instead of `""`), or a suffix stored in a non-terminated char array filled from a file/packet.
- **In-game/runtime effect:** Hard crash on weapon-skin apply/reload-sound selection instead of falling back to the default reload sound.
- **How to test:** Grep currently shows one caller; confirm no other TU includes the header. Runtime: call `legacy_mod_reload_suffix(NULL)` in a unit harness — expect a segfault pre-fix, `false` post-fix.
- **Suggested fix:** One-line defensive guard that also documents the contract:
  ```c
  static inline bool legacy_mod_reload_suffix(const char* name) {
      if (!name || !name[0]) return false;
      ...
  }
  ```
  (The empty-string check is redundant — `""` already returns `false` — but short-circuits the common no-skin case.)

### [S2] Exact case/whitespace-sensitive matching may silently miss renamed skins — Severity: Low (suspected)
- **Category:** Feature silently not working / input-normalisation mismatch.
- **Location:** Line 13.
- **Evidence:** Plain `strcmp` against literals containing mixed case (`"USP-S BluePrint"`, `"USP-S RoyalBlue"`).
- **Why possibly wrong:** If the suffix reaching this function is derived from a user-installed pack's filename or a config value, then on a case-insensitive filesystem (Windows/macOS default) a pack folder/file renamed to e.g. `usp-s blueprint` or with a trailing space would still load its model/shoot sound (filesystem resolves it) but fail this test, silently reverting only the reload sound to default. Whether the suffix is canonicalised upstream (e.g. taken from a fixed skin registry rather than raw filenames) could not be verified within this file — hence suspected, not confirmed.
- **Trigger/specific case:** User-renamed or third-party re-packaged skin whose name differs only in case/spacing from the canonical literal.
- **In-game/runtime effect:** Cosmetic audio inconsistency: custom shoot sound, default reload sound. No crash, no gameplay effect.
- **How to test:** Install/copy one listed pack with lowercased filename, select it, reload the semi; listen for default vs custom reload sound (or log the predicate's return). Also inspect where `suffix` originates in `skins.c` to see if it is registry-canonical.
- **Suggested fix:** Only if the test shows raw user input reaches here: compare with a case-insensitive ASCII compare (project-local helper; avoid POSIX `strcasecmp` for portability) — accepting the trade-off that two skins differing only by case would then collide, which the current table does not contain. If the suffix is registry-canonical, leave `strcmp` and note that in the comment instead.

### [S3] Hardcoded list can drift from shipped reload-sound resources — Severity: Low (suspected)
- **Category:** Maintainability / data-list desynchronisation.
- **Location:** Lines 10–11 (table), comment lines 7–8.
- **Evidence:** The five names duplicate information already present in `CMakeLists.txt` resource entries such as `resources.override/wav/weapons/semireload(USP-S BluePrint).wav` (lines 677–681 there).
- **Why possibly wrong:** Two failure directions, neither guarded by any compile-time or test check: (a) a future imported pack ships a `semireload(<name>).wav` but nobody adds `<name>` here → its reload sound silently never plays (the exact bug this file was presumably created to fix, recurring); (b) a listed pack's reload wav is removed/renamed but the entry stays → caller is told to use a skin-suffixed reload path that doesn't exist, and the fallback behaviour for a missing wav (silence? default? error log?) lives in the caller and was not verified here.
- **Trigger/specific case:** Adding/removing a semi skin pack in a future content update without touching this header.
- **In-game/runtime effect:** (a) missing custom reload sound; (b) possibly silent reload or a load-error path, depending on caller fallback.
- **How to test:** Script a comparison of this table against `semireload(*).wav` entries in `CMakeLists.txt`/the resources tree — currently they agree for all five names. For (b), temporarily rename one listed wav and reload in-game to observe fallback.
- **Suggested fix:** Add a comment at lines 7–8 pointing maintainers at the resource manifest ("keep in sync with semireload(...) wavs in CMakeLists.txt"), and/or a build/test-time check diffing the two lists. Generating the table from the manifest is the robust version but likely over-engineering for five entries (see Suggestion 4).

## Gameplay / physics / feel risks

Essentially N/A: this file contains no movement, collision, timing, input, or rendering code, and its result only selects which reload sound file is used. The worst in-game outcomes are cosmetic-audio ones already covered: wrong/default reload sound (S2, S3a), possibly silent reload if a listed sound file goes missing (S3b), or — only via a hypothetical future caller — a crash on skin apply (S1). There is no frame-rate dependence: the predicate is a pure function of the name string, and its cost (≤5 short `strcmp`s) is negligible even if evaluated per reload or per skin-apply; it is not a per-frame hot path as far as the sole caller shows.

## Suggestions (not bugs)

1. **Rename for clarity** — e.g. `legacy_mod_has_reload_sound(const char* suffix)`. The current name reads like it returns a suffix string, and the parameter is actually the skin suffix at the call site. Benefit: fewer misreadings by future callers (relevant to S1). Risk/effort: trivial, one call site; do it together with the S1 guard if at all.
2. **Document the contract in the existing comment** — add " `name` must be a NUL-terminated skin suffix (empty = no skin)" (or, post-S1-fix, "`NULL`/empty return false"). Benefit: the precondition stops being tribal knowledge. Effort: one line.
3. **Use `size_t` for the loop index** (line 12) to match `sizeof`'s type and silence sign-compare warnings under stricter flags (`-Wsign-compare` does not fire here since `unsigned`→`size_t` is a widening conversion, but some static analysers flag it). Benefit: warning hygiene. Risk: none. Purely stylistic.
4. **Sync check instead of table generation** (see S3): a small CI/test script asserting table ↔ `semireload(...)` manifest equality gives most of the drift protection for a fraction of the build complexity of codegen. Effort: small script; risk: false failures if intentional exceptions appear — allowlist them explicitly.
5. **`extern "C"` guard only if C++ inclusion is ever needed:** currently the only includer found is `skins.c`, and `<stdbool.h>`/`bool` work in C++ anyway, so this is not needed now. Noted only so a future C++ TU doesn't rediscover it; adding it pre-emptively is harmless but unnecessary churn.

## Cross-file checks

One batched grep over `/mnt/data/game_src_audit/src` for `legacy_mod_reload_suffix|legacy_mod_skin|USP-S BluePrint|Desert Eagle Asiimov|M9 Diamond` (17 hits shown). Snippets actually relied on:

- `skins.c:12` — `#include "legacy_mod_skin.h"`: the only includer found; confirms C (not C++) compilation context.
- `skins.c:320–321` — `static bool sound_uses_skin_suffix(enum skin_category_type category, int sound_index, const char* suffix) { return suffix[0] && (category != SKIN_RIFLE || sound_index == 0 || legacy_mod_reload_suffix(suffix)); }`: the sole call site. Establishes (i) argument is a skin *suffix*, (ii) `suffix` is dereferenced before the call, so `NULL` cannot reach this header through the current graph (basis for S1 being suspected, not confirmed), (iii) the predicate is only decisive for the rifle-category, non-zero sound index case (the intended reload case per the header comment; the `sound_index` enumeration itself was not verified) — consistent with the header comment, and `SKIN_RIFLE` is indeed the semi category (`skins.c:224–227` sets its model to `model_semi`/`"semi"`).
- `CMakeLists.txt:657–661` — `kv6/weapons/semi(<name>).kv6` entries for all five names; `:667–671` — matching `png/semi(<name>).png`; `:677–681` — matching `wav/weapons/semireload(<name>).wav` for Asiimov, Blaze, M9 Diamond, BluePrint, RoyalBlue; `:682–686` — matching `semishoot(<name>).wav`. Basis for: no literal typos, and each listed skin really does ship a reload sound today (S3 is about future drift, not a current mismatch).

Not consulted: the origin/canonicalisation of `suffix` upstream of `skins.c:321`, and the caller's missing-wav fallback — both flagged as unverified in S2/S3 rather than guessed.

## Coverage statement

Read in full: lines 1–16 of 16 (601 bytes) — the entire file, in one numbered read. Every block above tiles lines 1–16 contiguously with no gaps. Cross-file verification was limited to the single batched grep described above (call site, includer, resource manifest entries); no other file was read in full. Could not verify: where `suffix` originates and whether it is canonicalised (affects S2), what happens if a skin-suffixed reload wav is missing at runtime (affects S3b severity), whether any out-of-tree/future caller passes `NULL` (S1), and runtime audio behaviour. No compilation or execution was performed; findings are from source inspection only.

## Verification pass 1
- Source lines re-read: 16; findings checked: 3 (0 confirmed, S1–S3; 5 suggestions also checked); corrections: 3 — (1) qualified the Role summary: only other rifle/semi skins fall back to the default reload sound, since non-rifle categories and `sound_index == 0` bypass the predicate in the caller; (2) corrected S1: a non-terminated buffer would not fault at the caller's `suffix[0]` itself, the OOB read would be in this header's `strcmp`; (3) clarified the Cross-file check: non-zero `sound_index` is the intended reload case per the header comment (enumeration unverified), and added corroboration that `SKIN_RIFLE` is the semi category (`skins.c:224–227`).
- False positives removed/downgraded: None. S1–S3 remain genuinely caller/runtime/future-change dependent; cross-file grep re-confirmed the sole caller `skins.c:321`, sole includer `skins.c:12`, and all five literals matching `semireload(...)` entries at `CMakeLists.txt:677–681`.
- Missed findings added: None (no allocation, arithmetic, indexing by external data, or state in the 16 lines; loop bound is array-derived).
- Coverage fixes: None; table tiles 1–16 contiguously and block ranges match the source.
- Remaining unverified: origin/canonicalisation of `suffix` (S2), caller missing-wav fallback (S3b), `sound_index` enumeration, and runtime audio behaviour.
