# Audit: src/skins.c
- Lines/bytes: 542 lines, 21654 bytes. Role: discovers `basename(suffix).kv6` skin mods per category, builds menu previews, applies selected model/tracer/sound/scope assets, persists weapon flip preferences, and renders spinning previews. Overall risk: **Medium** — no confirmed memory-safety crash in normal flow (bounds, hex parsing, and `kv6_reload` failure-preservation are generally careful), but selection identity, rescan reconciliation, and unconditional synchronous asset reloads can silently equip/play the wrong assets or hitch (partial player skins are a lower-severity latent case, F3).

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-21 | Includes, `skin_categories` global | Dependencies; zero-initialised category table | OK; sizes verified cross-file |
| 22-45 | Flip store: `skins_weapon_category`, `flip_find/add` | Suffix-keyed flip list, dedup, realloc | OK mostly; S5 |
| 46-87 | `flip_load` | Parses `skin-flips.txt` category + hex suffix, rejects NUL/odd/non-hex | Careful; S5 |
| 88-99 | `flip_save` | Rewrites flip file, `-` for empty suffix | F10 |
| 100-117 | `skins_flip_get/toggle` | Bounds via weapon-category check; updates preview/live flip; saves | F2, F10, S3, S6 |
| 118-123 | `entry_compare` | `strcmp` name sort | F1 |
| 124-137 | `skin_reload_model` | KV6 reload + hi-res weapon scaling, special default-rifle scale | OK; contrast F5 |
| 138-151 | Player model enum, scan context | 7 player parts in live-model order | F3 |
| 152-192 | `skin_scan_file` | Validates `prefix(suffix).kv6`, grows entries, loads previews, rejects empty first model | F3, S4 |
| 193-302 | `skins_scan` | Frees old previews/display lists, defines 8 categories, Default entry, dir scan, sorts customs | F1, F2, F7, F9, S1 |
| 303-322 | `skin_load_scope`, `sound_uses_skin_suffix` | Scope decode-or-fallback preserving old sight; legacy reload-sound gate | OK scope; F8 contrast, F11 |
| 323-426 | `skins_apply` | Reloads models, tracer, sounds, scope; partial-failure policy | F3, F5, F6, F7, F8, F11 |
| 427-437 | `skins_apply_all` | Applies all 8 settings indices, ignores results | F2, F6, F7, F11 |
| 438-458 | `skins_preview_fit` | Bounds pitched/yawed model in cell + depth planes | F4, S6 |
| 459-526 | `skins_render_preview` | Saves/restores matrices, ortho preview, spin, centring, player offsets | F4, S2, S6 |
| 527-542 | `skins_init` | Loads flips, scans, clamps indices, applies all | F1, F9 |

## Confirmed bugs
### [F1] Equipped skin persisted as sorted index, so adding/removing a mod silently changes it — Severity: Medium; Category: logic/persistence
Location: 299-300, 532-541. Evidence: `qsort(cat->entries + 1, cat->count - 1, ...)`; init only range-clamps `settings.skin_rifle` etc. Why wrong: identity is position in alphabetical order, not suffix — the flip code at 23-24 explicitly avoids this, selection does not. Trigger: select rifle index 2, install a mod sorting before it (or delete one before it), restart. Effect: a different skin/model/sound/scope is equipped and later saved as if chosen; deleted selection becomes the next skin rather than Default. Fix: persist suffix per category (hex like flips, empty=Default), resolve to index after scan, migrate old index once; keep index only as derived UI state.

### [F2] `skins_scan` never reconciles settings/live model after rescan — Severity: Medium; Category: stale state
Location: 194-302 (absence), 104-116, 428-437. Evidence: scan frees/rebuilds/sorts entries but does not clamp `settings.skin_*`, remap by suffix, or re-apply; `skins_apply_all` ignores failures; toggle flips live model when `selected==entry`. Trigger: while running, delete/add a skin file, open Skins menu (caller copies settings to selected-entry before `skins_scan()`), or receive a packet calling `skins_apply_all(0)`. Effect: highlight/flip target can be a different suffix than the live model (flip then reverses the wrong gun), out-of-range selection silently keeps old sound/scope/model, deleted skin stays live until restart then becomes another skin (F1). Fix: in scan, capture old selected suffixes first, rebuild, remap/clamp, and re-apply categories whose resolved suffix changed or vanished (fallback Default); log failures.

### [F3] Partial player skin implicitly mixes parts; preview and in-game disagree — Severity: Low; Category: logic/partial apply
Location: 153-191, 334-355. Evidence: discovery/validation only checks `e->previews[0].voxels`; apply sets `ok=1` if *any* model reloads. Why wrong: `kv6_reload` preserves the old model on failure (verified cross-file), so missing torso/arms/legs/crouch/dead parts retain whatever skin was live before, while preview renders missing parts as nothing. Trigger: only `playerhead(X).kv6` present. Current HUD hides the player category, so the normal path is `skin_player` at init, mixing custom parts with the default-loaded parts (a head-only pack may intend exactly that); mixing with a *previous* skin requires an in-session apply via API or a future unhide. Effect: implicit custom/default mix in game vs head-only preview, and order-dependent Franken-player appearance if applied in-session after another player skin; downgraded from Medium for this limited reachability. Fix: for multi-model categories require all parts, or explicitly load Default part on per-part failure; validate all previews at scan (or mark entry incomplete) and return failure if any required part fails.

### [F4] Preview pitch is -0.524 degrees, not -30 degrees — Severity: Low; Category: units/visual
Location: 441, 446, 488-489. Evidence: `#define SKINS_PREVIEW_PITCH (-0.524F)`, fit converts `* (3.14159265F/180.0F)`, render passes it to `matrix_rotate`, which itself converts degrees to radians (matrix.c:47). Why wrong: 0.524 is pi/6 radians; as degrees it is a near-invisible tilt, and fit bounds that tiny pitch consistently. Trigger: every non-player preview. Effect: previews spin almost level instead of the intended pitched view; top faces barely visible. Fix: `#define SKINS_PREVIEW_PITCH (-30.0F)` — one change fixes both fit and render; verify cell margins after.

### [F5] Hi-res custom tracer bypasses weapon skin scaling — Severity: Low; Category: visual/gameplay
Location: 359-371 vs 132-135. Evidence: gun scale fitted via `weapon_skin_scale(scale, ysiz)` for length>=64, tracer always `kv6_reload(tracer, tracer_path, 0.05F)`. Trigger: hi-res pack with `semitracer(X).kv6` length >=64 voxels. Effect: tracer projectile oversized relative to correctly fitted gun (e.g. 2x at 72 voxels). Fix: after tracer reload apply `tracer->scale = weapon_skin_scale(tracer->scale, tracer->ysiz)` for custom and default alike (the scale helper is a no-op below length 64).

### [F6] `skins_apply(..., reload_models=0)` always returns failure — Severity: Low; Category: API contract/ignored error
Location: 332, 354-355, 374-425. Evidence: `int ok = 0;` only set inside reload block; sound/scope still applied, then `return ok ? 0 : -1;`. Trigger: direct caller using sound/scope-only mode (current network path goes through void `skins_apply_all`, so impact is latent). Effect: caller cannot distinguish success from bad category/entry; a future caller checking the result would revert/retry wrongly. Fix: `return reload_models ? (ok?0:-1) : 0;` after validating entry, or track sound/scope success explicitly.

### [F7] Unconditional synchronous decode/reload on apply-all and every menu scan — Severity: Medium; Category: hot-path performance
Location: 179-184, 288-297, 374-423, 428-437. Evidence: no unchanged-suffix cache; `skins_apply_all(0)` reloads all category sounds and 3 scope PNGs (decode + GL upload) even if identical; scan reloads every preview KV6 for all categories. Cross-file callers invoke apply-all(0) on StateData/CreatePlayer/Restock packets and scan on entering Skins menu. Trigger: respawn/restock (repeatable by server), large custom scope PNG/WAV, many/large mods, opening menu. Effect: frame hitch/disk+decode stall, repeated GL/OpenAL buffer churn. Fix: cache last applied suffix+path/mtime per category and skip identical sound/scope/tracer; lazy-load previews for visible category only; coalesce/rate-limit packet-driven reapply if weapon state truly needs refresh.

### [F8] Corrupt custom sound keeps previous skin's sound instead of falling back — Severity: Low; Category: ignored error/fallback
Location: 374-388. Evidence: existence check only, `sound_reload(...)` return ignored; contrast tracer fallback 367-371 and scope fallback 305-317. Cross-file `sound_upload` retains old buffer on decode failure. Trigger: select skin B whose `semishoot(B).wav` exists but is truncated/not WAV, after skin A with custom sound. Effect: B's gun plays A's shot sound indefinitely; no log from this file. Fix: if custom reload fails and path was custom, reload default path and log; check return.

### [F9] Default entry is offered even when its model failed to load — Severity: Low; Category: asset failure handling
Location: 279-294 vs 186-190, 532-541. Evidence: customs rejected when `previews[0].voxels` is null, Default is counted unconditionally; init clamp with `count==0` (alloc failure) yields index 0 anyway. Trigger: missing/corrupt default KV6 or preview alloc failure. Effect: menu shows unselectable Default (`skins_apply` returns -1, selection not updated), or settings point at a nonexistent entry while live model is stale; silent apart from loader logs. Fix: mark category/entry unavailable, log category+path in scan, and define clamp result for count==0 (e.g. keep -1 internally and guard UI/apply).

### [F10] Flip save truncates before writing and ignores write errors — Severity: Low; Category: persistence robustness
Location: 88-99, 104-117. Evidence: `file_open("skin-flips.txt","w")`, unchecked `file_printf`/`file_close`; toggle saves even if `flip_add` failed OOM. Trigger: crash/power loss/disk-full during toggle, or OOM add. Effect: all previously saved flip preferences can be lost/partial, UI state diverges from file with no warning. Fix: write temp file in same directory, check close, rename over original; only save when toggle actually changed state.

### [F11] Missing/corrupt scope PNG logs a warning on every packet-driven reapply — Severity: Low; Category: log spam/performance
Location: 305-317, 411-422, 428-437. Evidence: a custom suffix without `png/<basename>(<suffix>).png` hits `log_warn("Skin PNG not found...")` at 416 before loading the default; corrupt custom/default PNGs likewise warn in `skin_load_scope`; there is no cache or log-once, and cross-file network callers invoke `skins_apply_all(0)` on StateData/CreatePlayer/Restock packets. Trigger: select a custom weapon skin with no companion scope PNG (a common pack shape), then respawn/restock repeatedly. Effect: repeated log writes/IO compounding F7's decode hitch and burying other warnings; the scope itself correctly falls back to default. Fix: cache the applied scope path/suffix per category (F7) or log once per distinct missing/corrupt path until selection/scan changes.

## Suspected issues / needs runtime test
### [S1] Android packaged skins shadowed by an existing external directory — Severity: Medium; Category: platform/integration (suspected)
Location: 297 (return ignored). Evidence: cross-file `file_dir_list` returns after successful `opendir` and never merges APK assets. Trigger/test: Android build with writable `kv6/weapons/` present but empty/partial and packaged skins in APK; open Skins menu. Effect if confirmed: packaged customs vanish, only Default (loaded by direct path fallback) remains. Fix: merge asset + filesystem listings with dedup, or log/return source and fall back when listing has no skin files.

### [S2] Preview GL state restoration is matrices-only — Severity: Low; Category: GL state (suspected)
Location: 467-525. Evidence: saves/restores model/view/projection and uploads them, but does not set/restore depth test, shader program, texture binding, cull/blend, or flush 2D batch; caller overlay sets blend/colour/scissor/calclight but no depth/shader in consulted snippet. Test: open Skins from in-game dark/depth-filled frame and from main menu on fixed-function, Core, and ES builds; compare preview occlusion/dimness and subsequent UI/world frame. Fix: explicitly set required state in `skins_render_preview` and restore prior values.

### [S3] Flip does not flip tracer/casing; casing skin never loaded — Severity: Low; Category: visual consistency (suspected)
Location: 104-116, 359-372; no casing handling in file. Evidence: live gun `flip_yaw` toggled, tracer reload resets `flip_yaw=false` in loader and is never set here. Test: backwards-authored gun+tracer pack, enable flip, fire and observe tracer nose direction and ejected casing model/orientation. Fix if wrong: set tracer flip from same preference after reload/apply/toggle and load `*casing(suffix).kv6` with fallback+scaling.

### [S4] Case-sensitive discovery ignores otherwise-valid mods — Severity: Low; Category: portability (suspected)
Location: 157-162, 181, 339-343, 364-378, 413-414. Evidence: exact lowercase basename prefix and `.kv6`; constructed sound/scope paths likewise. Test: on Windows/macOS/Android place `Semi(X).KV6` / `semi(X).Kv6`; it is invisible despite case-insensitive filesystem expectations, and mixed-case companion assets may not match on Linux. Fix: case-insensitive prefix/extension match while preserving exact suffix *and* remembering the actual discovered filename (or resolving companions case-insensitively) — discovery alone still constructs lowercase paths at 181/339-343 and the entry is rejected on case-sensitive filesystems; document canonical casing.

### [S5] Flip file parser: uppercase hex dropped, unbounded O(n^2) load — Severity: Low; Category: input robustness/perf (suspected)
Location: 37-44, 52-85. Evidence: hex digits only `0-9a-f`; trailing tokens ignored; each `flip_add` linear-searches and reallocs. Test: hand-edit uppercase hex (dropped, then erased on next save per F10 path), and generate 100k-line file measuring startup. Fix: accept A-F, reject/ignore trailing junk consistently, cap entries/file size, reserve capacity geometrically.

### [S6] Inconsistent-state null derefs and non-finite preview inputs unguarded — Severity: Low; Category: robustness (suspected)
Location: 106-115, 386-387, 442-464. Evidence: toggle dereferences `previews[0]` and `models[0].ptr` without null checks (safe only if scan completed normally); sound ptr dereferenced; preview checks `width/height<=0` but not NaN size/cx/cy, and fit ignores huge finite pivots. Test: call toggle/apply in partially-initialised state under ASan; render preview with NaN size and pivot=1e30 KV6. Fix: null/finite guards at public API boundary.

### [S7] Skins beyond HUD preview cap are loaded but unreachable — Severity: Low; Category: UI/perf (suspected)
Location: 163-191 (no cap in this file); cross-file HUD breaks cell collection at 256. Test: install >256 rifle skins; scan loads all previews, later entries cannot be selected/highlighted in menu though config index can still apply one at init. Fix: paginate/virtualise menu or cap scan with warning; lazy preview loading (F7) reduces cost either way.

## Gameplay / physics / feel risks
No physics/collision code here. Feel/visual risks are F1/F2 (wrong gun/sound/scope equipped), F3 (mixed player body), F5/S3 (tracer size/orientation), F7/F11 (restock/menu hitch and log spam), and F4 (preview readability). Spin uses absolute `window_time()*20` degrees/s (488): frame-rate independent, but all previews share phase and float time precision will eventually jitter after very long uptime — minor, see Suggestions.

## Suggestions (not bugs)
1. Add a category-definition table + `_Static_assert(SKIN_CATEGORIES==8)`, models<=SKIN_MODELS_MAX, sounds<=SKIN_SOUNDS_MAX, and a `default:` log in scan switch; prevents silent stale definitions when a category is added. Low effort.
2. Factor the repeated directory-choice ternary (181, 290, 297, 340, 343) into `skin_dir(category)` and check `snprintf` truncation; currently safe with SKIN_NAME_MAX=48 and short basenames, but fragile if limits grow. Low effort.
3. Precompute preview pitch sin/cos once; optionally offset spin phase per entry and wrap angle `fmodf(window_time()*20,360)`. Tiny CPU/precision benefit.
4. Give player previews a fit calculation (currently excluded at 482-483) if player category is ever unhidden; current fixed offsets/scale will overflow small cells with large parts. Medium effort, test with stock assets.
5. Document or relax legacy-only rifle reload sounds (320-321): e.g. honour `semireload(suffix).wav` for all skins behind a naming/version marker, since new mod authors reasonably expect it to work; intentional legacy behaviour should be in mod docs. Low-medium effort.
6. Checked growth arithmetic for flip/entry arrays and a sane entry cap with warning; overflow is not practically reachable before OOM today, but caps also bound F7/S5/S7. Low effort.
7. Add unit/fuzz tests for flip hex round-trip (empty, `-`, spaces, UTF-8, 47-byte suffix), scan filename validation, and apply return codes. Low-medium effort, high regression value for this file's parsers.

## Cross-file checks
- `skins.h:8-49` — SKIN_NAME_MAX=48, 8 categories matching scan switch, models[8]/sounds[4], label[32]; why: buffer/array bounds.
- `weapon_skin_scale.h:8-21`, `legacy_mod_skin.h:9-15` — hi-res length>=64 scaling and legacy reload list; why: F5, sound gate.
- `model.h:44-54,101-104; model.c:322-368,1157-1172` — kv6 fields, validation, reload preserves old on failure, rebuild destroys display lists, render guards null voxels; why: F3/F9, cleanup correctness.
- `file.c:71-111,191-226` — dir list FS-or-asset (not merged), file_load NUL-terminated heap buffer; why: S1, flip parser contract.
- `texture.c:161-222` — texture_create cleans pixels on decode failure, delete is null-safe; why: scope fallback has no replacement leak.
- `sound.c:920-967,971-979` — upload retains old buffer on failure; why: F8.
- `matrix.c:46-48` — rotate takes degrees; why: F4. `common.h:124-129` min/max macros, no side-effect args at clamp sites.
- `hud.c:8864,8905-8920,8947-8980,8999-9049,9090-9148` — player hidden, selected copied before scan, flip/apply call sites, 256-cell cap, overlay GL state; why: F2/S2/S7.
- `network.c:643,793,1365; main.c:1973-1977; config.c:494-501,744-751` — apply-all(0) packet callers, init order after kv6/texture/sound, index persistence; why: F1/F7. `tracer.c:203-205` init does not overwrite tracer models.

## Coverage statement
Read all lines 1-542 of src/skins.c from numbered output; block table tiles 1-EOF with no gaps. Cross-file consultation was snippet-only as listed; whole other files were not read. Not verified at runtime: Android asset shadowing, GL state on each renderer, tracer/casing orientation, >256-skin menu behaviour, packet-rate hitching magnitude, and behaviour under OOM/GL-context loss. No claim is made about callers beyond the snippets listed.

## Verification pass 1
- Source lines re-read: 542; findings checked: 17 (F1-F10, S1-S7; all 7 suggestions also reviewed, none changed); corrections: (1) F3 title/severity/trigger corrected for limited reachability (player category hidden; normal path mixes with default-loaded parts at init, previous-skin mixing needs in-session API apply/future unhide); (2) header overall-risk wording aligned with the F3 downgrade; (3) F5 fix dropped the unverified claim that the default tracer length is <64, replaced with the scale helper's no-op property; (4) S4 fix completed — case-insensitive discovery alone still constructs lowercase paths and is rejected on case-sensitive filesystems, so the actual filename/companions must be resolved; (5) coverage verdict IDs corrected (see coverage fixes); false positives removed/downgraded: none removed; F3 downgraded Medium -> Low (core partial-apply logic stands, severity/reachability were overstated); missed findings added: F11 (missing/corrupt scope PNG warns on every packet-driven `skins_apply_all(0)`, log spam compounding F7); coverage fixes: ranges already tiled 1-542 contiguously with matching block names, no range changes; preview row S3 -> S2, S6, toggle row added F10/S3, apply row added F7, and F11 added to the scope/apply/apply-all rows; remaining unverified: S1 Android asset shadowing, S2 GL state per renderer, S3 tracer/casing orientation intent, S7 exact HUD 256-cell cap and >256-skin behaviour, F7/F11 hitch/log magnitude at runtime, OOM/GL-context-loss behaviour, and `weapon_set` intent immediately before the packet-driven `skins_apply_all(0)` call sites (pass-2 lead).
