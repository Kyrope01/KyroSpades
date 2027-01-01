# Audit: src/smoke_ext_outfits.h

- Lines/bytes: 40 lines, 1366 bytes.
- Role: Declaration-only header for extension `0x35` outfit model sets (ids 64 Zombie through 70 Boomer, per lines 1-3). It defines the nine player-model part indices and declares three lookup functions returning borrowed-looking `struct kv6_t*` model pointers: a body part with fallback chain, a held tool, and an intro-page head. All logic lives in `smoke_ext_outfits.c`; this file's risk is therefore API contract, typing, and documentation, not computation.
- Overall risk verdict: **Low.** Self-contained (forward-declares `kv6_t`, needs no includes), include guard is correct, and no code executes here. Two documented guarantees are false/conditional as written (F1, F2); the rest are latent type-safety/portability hazards for future callers.

## Block-by-block coverage

| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-5 | Provenance/license comment | States outfit ids 64-70 name whole model sets (extension 0x35), XRSpades `PlayerOutfit.cpp` as reference, GPL-3.0-or-later | OK; id range not encoded as constants (S5/Suggestion 3) |
| 6-9 | Include guard | `SMOKE_EXT_OUTFITS_H` guard open | OK |
| 10-11 | Forward declaration | `struct kv6_t;` so header needs no model header | OK |
| 12-24 | `enum smoke_outfit_part` | Part indices `DEAD=0, HEAD, TORSO, TORSOC, ARMS, LEG, LEGC, LEGRIGHT, LEGRIGHTC`, sentinel/count `PARTS` (=9) | Order is load-bearing, values mostly implicit (S4); enum type itself never used (S1) |
| 25-29 | `smoke_ext_outfits_part()` decl + comment | Fallback: outfit's part, stand-in, undead model, usual model; claims "Never returns NULL" | F1 (claim false if `usual==NULL`), F2 (undead step conditional; outfit 1 undocumented), S1, S2, S3 |
| 30-34 | `smoke_ext_outfits_tool()` decl + comment | Outfit's `Spade.kv6`, else `Pickaxe.kv6`, else NULL for usual tool | OK as documented; S2, S3 |
| 35-38 | `smoke_ext_outfits_intro_head()` decl + comment | Head for a named special, or NULL if pak gives none | NULL/unknown-name semantics undocumented (S3) |
| 39-40 | Guard close | `#endif` (no trailing guard comment) | OK |

## Confirmed bugs

### [F1] "Never returns NULL" is false when `usual` is NULL — Severity: Low; Category: API contract / null deref (caller-dependent); Location: lines 26-29

- Evidence:
  ```c
  /* Picks the outfit's own part, then its stand-in, then the undead
     model, then the usual one. Never returns NULL. */
  struct kv6_t* smoke_ext_outfits_part(unsigned char outfit, int player_id, int part,
                                       struct kv6_t* undead, struct kv6_t* usual);
  ```
  Implementation entry (cross-check, `smoke_ext_outfits.c:108-109`): `if(part < 0 || part >= SMOKE_OUTFIT_PARTS || !undead || !usual) return usual;` — i.e. `usual==NULL` returns NULL verbatim.
- Why wrong: The guarantee is unconditional, but the signature admits NULL `undead`/`usual` and the implementation propagates a NULL `usual`. A caller trusting the comment passes the result straight to the renderer — which is exactly the observed usage pattern (`kv6_render(smoke_ext_outfits_part(...), ...)` at `player.c:576, 2179, 2278, 2293, 2550`).
- Trigger/specific case: Any (future) call with `usual==NULL` (invalid `part` or not — the guard returns `usual` regardless). No current caller triggers it: all pass `&model_player…` globals, except `player.c:2219-2220` pass `leg_left`, which is itself the result at `player.c:2215-2217` of a call with `usual=&model_playerleg[c]`, non-NULL `undead` and a valid part — every return path (`smoke_ext_outfits.c:109,117,120,121`) is then non-NULL, so `leg_left` cannot be NULL. Hence Low.
- In-game/runtime effect: No crash via the direct render calls: `kv6_render` NULL-checks its model (`model.c:1157-1158`: `if(!kv6 || !kv6->voxels || ...) return;`), so a NULL `usual` there is a silently missing part. A crash would require a caller dereferencing the result directly (the `torso->`/`leg_left->xsiz` pattern at `player.c:2341`, currently safe per above).
- Suggested fix: Make code and comment agree. Either document the precondition — `/* … Never returns NULL provided undead and usual are non-NULL. */` (see also F2) — or, safer, drop the claim and require callers to check. Optionally annotate: `__attribute__((nonnull(4,5)))` on the declaration (guarded for portability) so misuse is caught at compile time.

### [F2] Documented fallback chain is conditional in ways the header never states: undead step only for outfit 1, and NULL `undead` skips the outfit set — Severity: Low; Category: API contract / wrong fallback model; Location: lines 1-3, 26-29

- Evidence: Header (lines 26-27): `Picks the outfit's own part, then its stand-in, then the undead model, then the usual one.` and lines 1-3 mention only outfit ids 64-70. Implementation: guard `if(part < 0 || part >= SMOKE_OUTFIT_PARTS || !undead || !usual) return usual;` (`smoke_ext_outfits.c:108-109`) runs before the set lookup (line 110), and the undead step is `if(outfit == 1 && undead->voxels) return undead; return usual;` (lines 119-121), with `outfit_set_for` accepting only 64-70 (lines 92-102).
- Why wrong: (a) For outfits 64-70 whose own part and stand-in are both missing, the documented undead model is never returned — the usual (plain player) part is, even though every current caller passes a `&model_zombie_…` undead fallback (e.g. `player.c:2213-2220, 2278, 2550`). (b) Outfit 1, the only id that ever yields `undead`, is not documented anywhere in this header. (c) A caller passing `undead==NULL` (reasonable if it has no undead model, since undead reads as a mere fallback) silently loses the outfit's own part too.
- Trigger/specific case: `smoke_ext_outfits_part(64, id, SMOKE_OUTFIT_HEAD, &model_zombie_head, &model_playerhead)` with the Zombie set's `Head.kv6` missing from the pak (part and stand-in `voxels==NULL`) returns `&model_playerhead`, not `&model_zombie_head`. Case (c) has no current caller (all pass non-NULL undead).
- In-game/runtime effect: Cosmetic: a zombie-set player renders with a plain-player body part instead of the undead one when a set file is missing — silhouette/readability confusion, no crash.
- Suggested fix: Make comment and code agree: either document the actual chain (`64-70: own part/stand-in, else usual; outfit 1: undead if loaded, else usual; undead and usual must be non-NULL`) or, if the documented chain was intended, return `undead` before `usual` for 64-70 in the `.c` and move the `!undead` check after the set lookup.

No other confirmed bugs: there is no executable code, no macros with side effects, no struct layout, and the guard/forward-declaration are correct.

## Suspected issues / needs runtime test

### [S1] `part` is `int`, not `enum smoke_outfit_part` — Severity: Low (suspected/latent); Category: type safety; Location: lines 13-24, 28

- Evidence: The enum type `smoke_outfit_part` is declared but referenced nowhere else in `src/` (grep: only line 13 of this header); the parameter is plain `int part`, and `SMOKE_OUTFIT_PARTS` itself is a valid-looking enumerator that is actually an invalid part.
- Why suspected: Any integer (including `PARTS`, or an unrelated enum) compiles silently. The implementation does range-check (`part < 0 || part >= SMOKE_OUTFIT_PARTS`, `smoke_ext_outfits.c:108`) and falls back to `usual`, so today the failure mode is a silently wrong/usual model part rather than OOB indexing — but that safety lives in the `.c`, not in this contract, and is undocumented here.
- Trigger/test: Call with `part == SMOKE_OUTFIT_PARTS` and `part == -1` in a debug build; confirm fallback model renders and no assert/OOB. Compile a misuse snippet passing an unrelated enum to confirm it compiles without warning.
- Suggested fix: `enum smoke_outfit_part part` in the declaration (and definition); keep the runtime range check for cast/wire-derived values.

### [S2] Narrow/undocumented parameter ranges: `unsigned char outfit`, `int player_id` — Severity: Low (downgraded in verification: documentation only, runtime hazard disproven); Category: truncation / untrusted input; Location: lines 1-2, 28, 34

- Evidence: Comment says outfit sets are 64-70 (plus the undocumented outfit-1 undead case, F2), but no constants/enum encode that, and neither declaration states behaviour for out-of-range `outfit` or for negative/large `player_id`. `outfit` being `unsigned char` matches a one-byte wire value, but if any caller holds it in a wider/ signed type, conversion truncates modulo 256 (e.g. 320 → 64 Zombie, -192 → 64) before the callee can reject it.
- Why suspected (mostly disproven in verification): Current callers pass `c->outfit`/`p->outfit`, both `unsigned char` fields (`player.h:133, 213`), so no truncation occurs at this API today, and `id` is an `int` (`player_render`, `player.c:2119`). Out-of-range values are handled safely: `outfit_set_for` switches on exactly 64-70 with `default: return NULL` (`smoke_ext_outfits.c:92-102`, so part falls back per F2 and tool returns NULL), and `player_id` is used only as `(unsigned)player_id % 3` for outfit 64 (line 95), so negative/large ids cannot index OOB. What remains is documentation: the header states none of this, and a future caller holding outfit in a wider/signed type could still truncate (320 → 64) before the callee can reject it. Packet-side validation of extension 0x35 was not read here.
- Trigger/test: No runtime OOB/truncation test needed for current callers (proven above); check the 0x35 packet handler in its own audit for how outfit values are stored into the `unsigned char` fields.
- Suggested fix: Document ranges and out-of-range behaviour in the header comments; add named constants (e.g. `SMOKE_OUTFIT_FIRST 64`, `SMOKE_OUTFIT_LAST 70`) shared by packet validation and lookup.

### [S3] Ownership, lifetime, NULL-input and threading semantics undocumented — Severity: Low (suspected); Category: API contract; Location: lines 26-38

- Evidence: All three functions return `struct kv6_t*` with no statement of who owns it, how long it stays valid, whether the caller may free/modify it, whether first call lazily loads from disk (the `.c` contains a load loop with `kv6_reload(... "TowerDefense/kv6/Player/%s/%s" ...)` at `smoke_ext_outfits.c:71-74`), or whether calls are thread-safe. `intro_head(const char* name)` does not state NULL/empty/unknown/case-sensitivity behaviour (implementation does handle NULL: `smoke_ext_outfits.c:143` `if(!name) return NULL;`, but the header doesn't promise it; sole caller `hud.c:2560`).
- Why suspected: Callers currently hand results straight to `kv6_render` per frame, consistent with borrowed pointers into static sets; a future caller freeing the result, caching it across a pak reload, or calling first-time from the render thread (disk hitch) would break in ways this header gives no warning about.
- Trigger/test: Read the `.c` audit for load timing/cache invalidation; runtime-test first outfit render for a frame hitch, and `intro_head(NULL)`, `intro_head("")`, wrong-case name from the HUD page.
- Suggested fix: One line per function, e.g. `/* Borrowed pointer into the cached set; do not free; valid until pak reload; loads on first use. */` and `/* name may be NULL; unknown names return NULL. */`

### [S4] Enum order is a silent ABI into positional arrays — Severity: Low (suspected/latent); Category: maintainability / silent model mismatch; Location: lines 13-24

- Evidence: Only `DEAD` has an explicit value. Cross-check shows the `.c` indexes positional arrays by these values: `part_files[SMOKE_OUTFIT_PARTS] = { "Dead.kv6", "Head.kv6", "Torso.kv6", … }` (`smoke_ext_outfits.c:31-34`), `stand_in[SMOKE_OUTFIT_PARTS]` (lines 44-53), `parts[SMOKE_OUTFIT_PARTS]` (line 58). Nothing in this header warns that reordering/inserting an enumerator remaps every model file.
- Why suspected: Current order matches the visible array heads, so no present mismatch is claimed; the hazard is a future edit (e.g. inserting a part alphabetically) silently swapping head/torso/leg models with no compile error.
- Trigger/test: N/A runtime; verify by checking the full `part_files`/`stand_in` arrays against the enum in the `.c` audit.
- Suggested fix: Explicit values for every enumerator plus a `/* Order indexes part_files/stand_in in smoke_ext_outfits.c; append only. */` comment; designated initializers in the `.c` would remove the coupling entirely.

### [S5] No `extern "C"` guards — Severity: Low (suspected); Category: portability/linkage; Location: lines 7-40

- Evidence: Plain C declarations; the header comment references C++ (`PlayerOutfit.cpp` in XRSpades). Current includers are all C TUs (`player.c:56`, `hud.c:105`, `smoke_ext_outfits.c:15`), so it links today.
- Why suspected: If any C++ TU (or a C++ port of a caller) includes this header, the three functions get C++ mangled names and fail to link against the C definitions — a confusing error for a one-line cause.
- Trigger/test: Compile a trivial C++ TU including the header and calling `smoke_ext_outfits_tool(64, 0)`; link against the C object.
- Suggested fix: Standard `#ifdef __cplusplus extern "C" { … } #endif` wrapper; zero cost in C.

## Gameplay / physics / feel risks

No physics, timing, input, or simulation surface in this header. Cosmetic/readability risk only, via cross-refs: F1 (missing part only if a future caller passes `usual==NULL`; `kv6_render` NULL-checks), F2 (plain-player part instead of undead when a 64-70 set file is missing), S2 (documentation only; out-of-range outfit/player_id proven safe in the `.c`), S4 (future enum reorder swapping body-part models). Fallback ordering itself (own part → stand-in → undead → usual; Spade → Pickaxe → NULL) is documented at lines 26-33 and matches the call-site pattern; correctness of the chain is the `.c` file's audit.

## Suggestions (not bugs)

1. Type `part` as `enum smoke_outfit_part` (S1) — benefit: compile-time misuse detection; risk/effort: trivial, one signature change in header + definition.
2. Add `extern "C"` guards and a trailing `/* SMOKE_EXT_OUTFITS_H */` on `#endif` (S5) — benefit: C++-TU safety, guard readability; effort: minutes.
3. Encode the outfit id range as named constants next to the enum (lines 1-2 currently carry 64/70 only in prose) — benefit: packet validation and set lookup share one source of truth, no magic numbers drifting apart; effort: small, needs touching callers that hard-code 64/70 (not inventoried here).
4. Document borrowed-pointer ownership/lifetime/load-on-first-use and `intro_head` NULL behaviour (S3) — benefit: prevents double-free/use-after-reload by future callers; effort: comments only.
5. Explicit enumerator values + "append only" warning (S4) — benefit: reorder becomes a visible diff; effort: comments/values only.
6. Consider `__attribute__((warn_unused_result))` on all three declarations — discarding a lookup result is always a mistake; benefit: catches dead calls; risk: needs portability macro if non-GNU compilers matter.

## Cross-file checks

One batched grep over `/mnt/data/game_src_audit/src` for `smoke_ext_outfits_part`, `smoke_ext_outfits_tool`, `smoke_ext_outfits_intro_head`, `SMOKE_OUTFIT_`, `smoke_outfit_part`, and includers of the header. Snippets consulted:

- `smoke_ext_outfits.c:106-109` — definition guard `part` range / `!undead || !usual` returning `usual` (basis for F1, S1).
- `smoke_ext_outfits.c:92-102, 119-121` — `outfit_set_for` accepts only 64-70 (`default: return NULL`), `player_id` only as `(unsigned)player_id % 3`; undead returned only for outfit 1 (basis for F2, S2 downgrade; verification pass 1).
- `model.c:1157-1158` — `kv6_render` NULL-checks its model; `player.h:133, 213` — `outfit` fields are `unsigned char`; `player.c:2215-2217, 2341` — `leg_left` derivation (non-NULL) and direct `torso->`/`leg_left->` derefs (verification pass 1).
- `smoke_ext_outfits.c:127-130` — `tool` returns NULL when no set (matches lines 31-33 contract).
- `smoke_ext_outfits.c:142-145` — `intro_head` NULL check and name table (S3).
- `smoke_ext_outfits.c:31-34, 44-53, 58, 71-74` — positional `part_files`/`stand_in`/`parts` arrays and `kv6_reload` path construction (S3, S4).
- `player.c:56, 576, 2179, 2213-2220, 2278, 2293, 2550, 2582` — all part/tool call sites, incl. `leg_left` passed as `usual` (F1 trigger scope).
- `hud.c:105, 2560` — sole `intro_head` caller.
- Enum type name `smoke_outfit_part` occurs only in this header (S1).

No other file was read beyond these grep snippets.

## Coverage statement

Read: all 40 lines / 1366 bytes of `src/smoke_ext_outfits.h` (lines 1-40, single numbered dump), plus the cross-file grep snippets listed above. Verified additionally in pass 1: fallback-chain order and set indexing by outfit/player_id (F2, S2), `kv6_render` NULL tolerance, `outfit` field types, and that `leg_left` at `player.c:2219-2220` cannot be NULL. Not verified: caching/reload lifetime beyond the snippets; 0x35 packet validation; full `part_files`/`stand_in` array contents against the enum. Findings depending on those are labelled suspected accordingly.

## Verification pass 1
- Source lines re-read: 40; findings checked: 6 (F1, S1-S5); corrections: (1) F1 trigger/effect — no current caller passes NULL `usual` (`leg_left` proven non-NULL) and `kv6_render` NULL-checks (`model.c:1158`), so no current crash path, severity stays Low; (2) S1 enum-type grep location lines 13-14 corrected to line 13; (3) S2 downgraded (see below); (4) verdict, coverage-table row 25-29, gameplay, cross-file checks and coverage statement updated for F2 and the verified facts; false positives removed/downgraded: none removed, S2 downgraded to documentation-only (outfit fields are `unsigned char`, `outfit_set_for` default-NULL, `player_id` only `(unsigned)%3` — truncation/OOB disproven for current code); missed findings added: F2 (undead fallback only for undocumented outfit 1; NULL `undead` skips outfit set); coverage fixes: none needed — table already tiles 1-40 contiguously, only the 25-29 verdict cell gained F2; remaining unverified: caching/reload lifetime in the `.c` beyond grep snippets, 0x35 packet-side validation, full `part_files`/`stand_in` contents vs enum order.
