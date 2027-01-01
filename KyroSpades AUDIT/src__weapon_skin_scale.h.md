# Audit: src/weapon_skin_scale.h
- Lines/bytes: 23 lines, 968 bytes.
- Role: Header-only pair of `static inline` helpers that decide the render scale for KV6 rifle/SMG/shotgun skins. Models whose Y size (`length`, passed as `ysiz` by callers) is under 64 voxels keep the legacy scale; models of 64+ voxels are assumed to be high-resolution versions and are uniformly shrunk so their length equals 36 legacy voxels (generic skins) or 44 legacy voxels (bundled default rifle, preserving its historical size).
- Overall risk verdict: **Low.** No memory, crash, or div-by-zero hazard is reachable through the known callers (length 0 is caught by the `< 64` branch, so the division only runs for `length >= 64`). The real risks are visual/heuristic: a hard classification threshold with a non-monotonic size jump, a non-idempotent transform that silently double-shrinks if ever applied twice, and one arithmetic-ordering overflow that is unreachable with the scales the known callers pass.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1–2 | Include guard open | `#ifndef WEAPON_SKIN_SCALE_H` / `#define` | OK |
| 3 | Blank | Separator | OK |
| 4–7 | Doc comment (generic policy) | States Y axis is weapon length; normal skins keep size; longer models treated as hi-res, fitted to 36 legacy voxels; weapon skins only | Mostly accurate; "longer" is imprecise — 37–63 voxel models are longer than 36 but not fitted (S1) |
| 8–12 | `weapon_skin_scale(legacy_scale, length)` | Returns `legacy_scale` if `length < 64`, else `legacy_scale * 36.0f / (float)length` | F1 (overflow ordering), S1 (threshold), S2 (non-idempotent) |
| 13 | Blank | Separator | OK |
| 14–16 | Doc comment (default rifle) | Default rifle spans 44 voxels vs 36 target for optional skins; preserve old size and pivot for hi-res replacement | Size claim implemented; pivot not touched by this code (S3) |
| 17–21 | `weapon_default_rifle_scale(legacy_scale, length)` | Identical to above with 44.0f target instead of 36.0f | F1, S1, S2 (same shape) |
| 22 | Blank | Separator | OK |
| 23 | `#endif` | Closes include guard | OK |

## Confirmed bugs
### [F1] Multiplication before division can overflow to Inf for large `legacy_scale` — Severity: Low; Category: numeric/overflow; Location: lines 11, 20
- Evidence: `return legacy_scale * 36.0f / (float)length;` (and the `44.0f` twin). Left-to-right evaluation computes `legacy_scale * 36.0f` first.
- Why wrong: For `legacy_scale > FLT_MAX/36 ≈ 9.45e36` (or `> FLT_MAX/44 ≈ 7.73e36` for the rifle variant) the intermediate overflows to `+Inf`, and `Inf / length` stays `Inf`, even when the true result `legacy_scale * (36/length)` is well within float range for large `length`. Symmetrically, a NaN/Inf/negative/zero `legacy_scale` propagates unchecked into the model's scale (negative would mirror the model, zero makes it invisible, Inf/NaN makes it vanish or corrupt downstream matrix math).
- Trigger/specific case: Any future caller passing a huge, negative, or non-finite legacy scale with `length >= 64`. Not reachable from the two known call sites today: `src/model.c:184` loads with `0.05F`, and `src/skins.c:130` passes the catalog scale `cat->models[model].scale` (values not verified, presumed ~0.05). Hence Low, not higher.
- In-game/runtime effect: Weapon model scaled to Inf/NaN — invisible weapon or garbage vertices; no crash expected from the float itself.
- Suggested fix: Reorder to divide first and optionally validate: `return legacy_scale * (36.0f / (float)length);` — the parenthesized factor is in (0, 0.5625], so no intermediate overflow. If defensive checks are wanted: `if(!(legacy_scale > 0.0f)) return legacy_scale;` also rejects NaN. Note `(float)length` itself is safe: max `unsigned int` converts to ~4.295e9f with only integer-precision loss above 2^24, a negligible relative error in scale.

No other confirmed bugs. In particular: division by zero is impossible (`length >= 64` in the dividing branch, so `length == 0` returns legacy scale); there are no pointers, allocations, or GL/state interactions in the file; `static inline` in a guarded header is correct C and also valid if included from C++.

## Suspected issues / needs runtime test
### [S1] Hard 64-voxel threshold misclassifies models and makes rendered length non-monotonic — Severity: Low (suspected); Category: heuristic/gameplay-visual; Location: lines 9, 18 (and targets 36/44 at lines 11, 20)
- Evidence: `if(length < 64) return legacy_scale;` then fit to exactly 36 (or 44).
- Why suspect: Rendered length in legacy voxels is `length` for 0–63, then drops to exactly 36 at `length == 64` (scale factor 0.5625; rifle: 44, factor 0.6875). So a 63-voxel model renders 75% longer than a 64-voxel model (63 vs 36), and ordering inverts across the boundary. Two misclassification modes follow from the single threshold: (a) a genuinely long normal-resolution skin (64+ voxels, authored long on purpose) is shrunk to 36, losing its intended proportions relative to other weapons; (b) a modest hi-res skin below the threshold is not shrunk at all — e.g. a 1.5× version of a 36-voxel original is 54 voxels and renders 50% too large; a 1.25× version of the 44-voxel rifle is 55 and renders 25% too large. The comments (lines 5–6) present this as intentional classification, so it may be an accepted trade-off rather than a bug — hence suspected, not confirmed.
- Trigger: Custom/mod skins with `ysiz` in 37–63 that are hi-res, or `ysiz >= 64` that are normal-res long guns.
- How to test: Load test skins with `ysiz` = 54, 63, 64, 72, 88 and compare rendered length against the default weapons in first and third person; check whether the 63→64 inversion and the un-shrunk 54 case look wrong in practice.
- Suggested fix if undesired: Lower/raise the threshold to match actual bundled asset resolutions, or classify by ratio to a per-weapon expected length instead of one global 64; at minimum document the accepted misclassification band.

### [S2] Transform is not idempotent; a second application silently shrinks again — Severity: Low (suspected); Category: API contract/state; Location: lines 8–12, 17–21
- Evidence: Output scale depends only on input scale and length; nothing marks a model as already normalized. Applying twice at `length == 72` gives factor 0.5² = 0.25 instead of 0.5.
- Why suspect: The parameter name `legacy_scale` implies "pass the unscaled value", but nothing enforces it. Known callers look safe — `src/model.c:187` applies once right after `kv6_load_file`, and `src/skins.c:130–135` applies after `kv6_reload(target, path, cat->models[model].scale)`, which presumably resets `target->scale` from the catalog value before scaling (reload internals not verified). If any preview/selected-model path ever re-runs the skins loader on an already-scaled target without a scale reset, the weapon shrinks quadratically with no error.
- How to test: Switch skins back and forth / re-open the skin preview repeatedly with a hi-res skin and check the weapon does not get progressively smaller.
- Suggested fix: Document "input must be the un-normalized legacy scale; do not apply twice" in the header comment, or restructure so normalization always starts from the catalog scale (as `skins.c` appears to do).

### [S3] "Preserve pivot" (line 15) is not implemented in this file — Severity: Low (suspected); Category: integration/visual; Location: lines 14–21
- Evidence: `weapon_default_rifle_scale` only returns a scalar; no pivot field is read or adjusted.
- Why suspect: Pivot preservation holds only if the renderer scales the KV6 pivot (`xpiv/ypiv/zpiv`-style fields) by the same factor when placing the model. If any render path offsets by the unscaled pivot, a hi-res default rifle would sit displaced from the hands/eye by an amount growing with resolution, even though its size is correct.
- How to test: Replace `kv6/weapons/semi.kv6` with a 2× (88-voxel) version with proportionally doubled pivot and compare grip/eye alignment against the original in first and third person.
- Suggested fix: None in this file if the renderer already scales the pivot; otherwise scale pivot at the same call sites. Verify rather than assume.

### [S4] Integration asymmetry: startup SMG/shotgun not normalized; default-rifle special case keyed by exact path — Severity: Low (suspected); Category: integration; Location: lines 8–21 as used from `src/model.c:184–190`, `src/skins.c:132–135`
- Evidence: `src/model.c` normalizes only `model_semi` at startup (line 187); `model_smg`/`model_shotgun` (lines 188–189) get no `weapon_skin_scale` call. In `src/skins.c:132`, the 44-voxel rifle policy applies only when `strcmp(path, "kv6/weapons/semi.kv6") == 0`; the same asset reached via any other path string (different directory, `./` prefix, case difference, mod folder) falls to the 36-voxel policy and renders 36/44 ≈ 18% smaller.
- Why suspect: If the bundled SMG/shotgun assets are ever replaced with hi-res versions (the exact scenario line 16 anticipates for the rifle), the startup models would render oversized until/unless the skins system reloads them through `skins.c`. Likewise the path-string check is brittle. Both may be fully covered by load flow outside the snippets consulted — hence suspected.
- How to test: Drop hi-res `smg.kv6`/`shotgun.kv6` into place and check size on first spawn before opening any skin UI; select the default rifle via an alternate path if the UI allows it.
- Suggested fix: Apply `weapon_skin_scale` to `model_smg`/`model_shotgun` in `model.c` for symmetry, and key the rifle special case on category+identity rather than a raw path string if feasible.

## Gameplay / physics / feel risks
No physics/collision involvement: this only scales a weapon model's render size; nothing here feeds hitboxes, movement, or dt. Feel risks are visual only and already covered: threshold size inversion/misclassification (S1), progressive shrink if double-applied (S2), pivot displacement (S3), and the deliberate design asymmetry that an optional hi-res rifle skin is fitted to 36 voxels while the default rifle keeps 44 (lines 14–15) — i.e. the same 88-voxel rifle renders ~18% smaller as a chosen skin than as the default. That last point is documented intent, noted here only because it affects cross-weapon size consistency and first-person screen coverage.

## Suggestions (not bugs)
- Dedupe the two functions into one helper with a target parameter, keeping thin wrappers: `static inline float weapon_fit_scale(float s, unsigned n, float target)`. Benefit: threshold/policy changes can't drift between copies (they already differ only by the 36/44 constant). Risk/effort: trivial, mechanical.
- Name the magic numbers (`WEAPON_SKIN_HIRES_MIN_LENGTH 64`, targets 36/44) or explain in the comment why 64 was chosen (e.g. smallest hi-res asset expected). Benefit: future asset changes can be checked against the assumption. Effort: minimal.
- State the input contract in the header comment: `legacy_scale` must be the un-normalized scale, `length` is the KV6 Y size and assumes the model's length axis is Y (a skin authored rotated, length along X/Z, will be mis-scaled — by design per line 4, but worth stating as an authoring constraint). Benefit: prevents S2-style misuse and rotated-skin surprises.
- Add a tiny table-driven unit test for lengths {0, 36, 63, 64, 72, 88, UINT_MAX} × both functions. Benefit: locks in threshold behavior and catches accidental policy changes. Effort: small; header is dependency-free and trivially testable.

## Cross-file checks
- `src/model.c:37` includes the header; `src/model.c:184–190`: `kv6_load_file(&model_semi, "kv6/weapons/semi.kv6", 0.05F)` then line 187 `model_semi.scale = weapon_default_rifle_scale(model_semi.scale, model_semi.ysiz);` — confirms `length` is `ysiz`, legacy scale originates as 0.05F, and SMG/shotgun/spade/block loads (188–191) receive no normalization (basis for S4). Comment at 185–186 says skins applies the same policy for preview/selected model.
- `src/skins.c:11` includes the header; `src/skins.c:129–136`: after successful `kv6_reload(target, path, cat->models[model].scale)` (failure returns -1 before any scaling), line 132–133 applies `weapon_default_rifle_scale` for `SKIN_RIFLE` + exact path `kv6/weapons/semi.kv6`, lines 134–135 apply `weapon_skin_scale` for rifle/SMG/shotgun categories; other categories unscaled. Basis for S2/S4 and for the caller list.
- Full-tree symbol grep for `weapon_skin_scale`, `weapon_default_rifle_scale`, `WEAPON_SKIN_SCALE_H`: only the definition file plus the two call sites above (`weapon_skin_scale`: 1 call site; `weapon_default_rifle_scale`: 2 call sites). No other callers exist to check.

## Coverage statement
Read all 23 lines (968 bytes) of `src/weapon_skin_scale.h` with line numbers; block table tiles lines 1–23 contiguously with no gaps. Cross-file verification was limited to grep snippets around the symbol uses in `src/model.c` and `src/skins.c` as listed above. Could NOT verify: the type/range validation of `ysiz` inside `kv6_load_file`/`kv6_reload` (including whether a signed negative size could convert to a huge `unsigned int` length — if so it would yield a near-zero scale rather than legacy scale), whether `kv6_reload` resets `target->scale` from its argument (assumed for S2), catalog scale values in `skins.c`, whether the renderer scales the KV6 pivot by model scale (S3), actual bundled asset dimensions, and any runtime/visual behavior. No vendored code in this file.
