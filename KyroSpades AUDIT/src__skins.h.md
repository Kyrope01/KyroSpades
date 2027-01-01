# Audit: src/skins.h
- Lines/bytes: 62 lines, 1362 bytes. Role: public interface for the skin system — category enum, fixed caps, entry/model/sound/category structs, the global `skin_categories[]` table, and prototypes for scan/apply/flip/preview. It contains no executable logic, so risk is concentrated in API contracts, ownership/invalidation, and unchecked invariants that `skins.c`/HUD must uphold. Overall risk: **Low** — no confirmed bug in this header itself; current constants are internally consistent (8 enum values vs `SKIN_CATEGORIES 8`), but several contracts are implicit (Suggestions 7-8), with one Low suspected lifetime issue (S1) and one Low float-precondition issue (S3).

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-11 | Guard, includes, caps | `SKINS_H` guard; includes `model.h`/`sound.h`; `SKIN_NAME_MAX 48`, `SKIN_CATEGORIES 8`, `SKIN_MODELS_MAX 8`, `SKIN_SOUNDS_MAX 4` | Suggestion 7 |
| 12-22 | `enum skin_category_type` | Implicit values 0-7: spade, grenade, rifle, SMG, shotgun, player, intel, tent | OK now; Suggestion 1 |
| 23-28 | `struct skin_entry` | `name[48]`, `suffix[48]`, `struct kv6_t* previews` (array, length implicit) | S1 |
| 29-39 | `skin_model_def` / `skin_sound_def` | Target pointer + `const char* basename` (+ `float scale` for models) | OK (verified literals/positive scales in `skins.c` setup) |
| 40-49 | `struct skin_category` | `label[32]`, `models[8]`+`model_count`, `sounds[4]`+`sound_count`, heap `entries`+`count` (no capacity) | S1 |
| 50-51 | `extern skin_categories[SKIN_CATEGORIES]` | Public mutable global table | S1 |
| 52-60 | 8 prototypes | weapon-category test, flip get/toggle, init, scan, apply, apply-all, render-preview | S3; Suggestion 8 |
| 61-62 | `#endif` | Closes guard | OK |

## Confirmed bugs
None confirmed in this 62-line header itself. Former F1 (transitive includes/`bool`) and F2 (undocumented apply result/`int reload_models`) are real API/build-coupling observations but have no current-build failure trigger, so they are demoted to Suggestions 7-8 rather than counted as bugs.

## Suspected issues / needs runtime test
### [S1] Public mutable table + no ownership/invalidation contract — Severity: Low (suspected); Category: memory/lifetime; Location: lines 41-51
Evidence: fully exposed structs and `extern struct skin_category skin_categories[SKIN_CATEGORIES];`; `entries`/`count` with no capacity field; `previews` ownership unstated.
Why suspected: cross-check shows `skins_scan` frees every `entries[i].previews` and `entries` (`skins.c:199-209`), so any `skin_entry*`/`name`/`previews` pointer cached by HUD across a scan dangles (UAF). Likewise any includer can set `count`/`model_count`/`sound_count` beyond the backing allocation/caps and `skins.c` loops trust them (`skins.c:179,335,374,491`). Structs are shallow-copyable, so a copied entry/category aliases heap pointers (double-free risk). No HUD pointer caching was found in consulted hits: HUD takes a frame-local `cat` pointer (`hud.c:8970`) and calls `skins_scan()` separately (`hud.c:8919`), hence Low rather than Medium.
How to test: grep/audit HUD for stored entry/preview pointers across `skins_scan`; ASan run: open skin menu, trigger rescan, navigate/apply; unit-set `model_count=9` and call apply/preview under ASan.
Suggested fix: comment ownership + "pointers invalidated by `skins_scan`", add `capacity`/`preview_count` or accessor/`const` view API.

### [S3] `skins_render_preview` float preconditions undefined (NaN/Inf/negative) — Severity: Low (suspected); Category: edge case/GL state; Location: line 60
Evidence: `void skins_render_preview(..., float cx, float cy, float size, float width, float height);` — no valid-range contract.
Why suspected: consulted implementation guard is `width <= 0.0F || height <= 0.0F` (`skins.c:461`), which NaN passes (all NaN comparisons false); `size`/`cx`/`cy` show no finite/positive check in the snippet. NaN/Inf or negative `size` can produce a NaN model matrix and a vanished/inverted preview; matrices are saved/restored (`skins.c:468-523`), so lasting corruption is unlikely but unverified.
Consulted HUD caller passes layout-derived centre/size (`hud.c:9142-9143`) with no NaN source identified, so this is a precondition gap only. How to test: call with NaN width, Inf/negative/0 size in a debug build; check preview, subsequent HUD rendering, GL errors.
Suggested fix: document finite + `size,width,height > 0` precondition, or guard with `!(width > 0.0F)` style / `isfinite` checks.

## Gameplay / physics / feel risks
No physics, movement, collision, or timing code — N/A directly. Indirect feel risks only: preview disappearing/inverting on bad floats (S3) and menu crash if stale entry pointers were cached across a rescan (S1, none found).

## Suggestions (not bugs)
1. Add `SKIN_CATEGORY_COUNT` sentinel (or `_Static_assert(SKIN_TENT + 1 == SKIN_CATEGORIES)`) and explicit enum values with an append-only comment — category ints are persisted by flip loading (`skins.c:55-56`), so mid-enum insertion would remap saved flips; Low effort, prevents silent drift.
2. Document per-prototype contracts in one comment block: valid entry range, entry 0 = Default (implied by `skins.c:279,294,300`), flip is weapon-only/no-op otherwise (`skins.c:101,105`), scan invalidates pointers. Near-zero risk.
3. `#define SKIN_LABEL_MAX 32` for line 42 and clarify `SKIN_NAME_MAX` NUL semantics (see S5).
4. Add `skins_shutdown(void)` for leak-checker cleanliness/repeated init; currently allocations are only freed on rescan. Low priority — OS reclaims at exit.
5. Add `extern "C"` guards if any C++ TU may include this header; currently C-only includers were found, so optional.
6. Consider `const` accessors for HUD reads of `skin_categories` instead of the mutable extern (mitigates S1 without a full opaque-type refactor).

7. (Former F1) Forward-declare pointer-only types and include `<stdbool.h>` directly: lines 5-6 include `model.h`/`sound.h` although lines 27/31/37 use only `struct kv6_t*`/`struct Sound_wav*`, and `bool` (53-54) currently arrives via `model.h:25`; via `sound.h` includers also get OpenAL + `player.h`. No current-build failure was shown. Fix: `struct kv6_t; struct Sound_wav;` + `<stdbool.h>`, adding direct includes to includers relying on transitivity.
8. (Former F2) Document result/error contracts and type `reload_models` as `bool`: `skins_apply` (58) is undocumented in the header, though implementation returns `-1` for invalid category (`skins.c:325-326`) and HUD treats `0` as success (`hud.c:9024`); other failure/partial-apply cases and void toggle/init/scan/apply-all behaviour remain unstated. `int reload_models` (58-59) vs `bool` at 53-54 is a footgun only, not a demonstrated bug.

## Cross-file checks
- `model.h:25` (`#include <stdbool.h>`) and `sound.h:26-41` (OpenAL + `player.h`) — why: F1 transitive-include/bool claim.
- Includers: `hud.c:101`, `main.c:83`, `network.c:55`, `skins.c:10`; symbol hit counts per file for all `skins_*`/`SKIN_*` names — why: scope of contract consumers.
- `skins.c` grep lines only (not whole file): definitions/bounds `29,100-105,324-328,428,460-464,528`; allocation/free `163-191,194-209,274-300`; category setup `213-268`; apply/preview loops `335-420,478-523`; settings clamping `532-539` — why: verify validation, invalidation, count/scale/basename usage.
- `hud.c:8919` scan, `8955/8958` label reads, `8970` local category pointer, `8977/8980` flip, `9024` apply `==0` success, `9142-9143` preview centre/size — why: caching, return-contract, and float-source checks.
- Verification-pass greps: `skins_weapon_category` is rifle/SMG/shotgun only (`skins.c:29-30`), so flip short-circuits before `skin_categories[c]` (`101,105`); player model enum/setup is 7 models (`141-143,249-255`) <= cap 8, other model_counts 1 and sound_counts 0-2 (`213-268`); basename/ptr/scale assignments there are literals/globals/positive scales; name length is rejected at `name_len >= SKIN_NAME_MAX` (`162`) before copies at `171-173`, so max 47 chars + NUL, no truncation — resolving former S2/S4/S5.
- Arithmetic: 8 enum values == `SKIN_CATEGORIES 8`; caps 8 models / 4 sounds vs hardcoded counts seen.

## Coverage statement
Read all 62 lines (1-62) of `src/skins.h`; block table tiles 1-EOF with no gaps. Cross-file work was limited to grep snippets above. Now verified: weapon-category short-circuit, player model count (7), count ranges, basename/scale/ptr initialisers, and name-length rejection. NOT verified: `skins_apply` returns for invalid entry/partial model-sound-PNG failure beyond invalid-category `-1`/HUD `0`-success, exhaustive HUD pointer-caching beyond consulted hits, and preview behaviour under NaN/Inf. No runtime/ASan test was run.

## Verification pass 1
- Source lines re-read: 62; findings checked: 7 (F1-F2, S1-S5) plus 6 suggestions; corrections: 8 — (1) F1 demoted to Suggestion 7, (2) F2 demoted to Suggestion 8, (3) S1 Medium->Low, (4) S2 removed as current counts verified in-range, (5) S4 removed as initialisers verified literal/non-NULL/positive, (6) S5 removed as >=48-char names are rejected not truncated, (7) coverage/gameplay IDs updated, (8) stale HUD line refs and coverage statement corrected; false positives removed/downgraded: F1, F2, S2, S4, S5; missed findings added: none; coverage fixes: none needed (table already tiles 1-62), only verdict IDs updated; remaining unverified: apply partial-failure returns, exhaustive HUD caching, NaN/Inf preview runtime behaviour.
