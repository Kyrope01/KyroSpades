# Audit: src/smoke_ext_outfits.c

- Lines/bytes: 167 lines, 5538 bytes.
- Role: Lazily loads per-outfit KV6 model sets (extension 0x35, outfit ids 64–70) from `TowerDefense/kv6/Player/<folder>/`, caches them in static storage, and picks body parts, a held tool, and intro-page heads with fallbacks when files are missing. It is render-path glue between untrusted outfit ids/player ids/names and the KV6 loader; it does no physics, networking, or GL state manipulation itself.
- Overall risk verdict: **Low–Medium.** Memory safety in this file is good (bounded part index, bounded name copy, switch-default for unknown outfits, path buffers verified large enough, missing/invalid files leave `voxels == NULL`). The main defect is a confirmed fallback-chain logic bug that can dress zombie specials in human parts. Remaining risks are latent contract, stale-cache/context, and visual-consistency issues.

## Block-by-block coverage

| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1–6 | File header comment | States lazy load + stand-in → undead → usual fallback promise | Promise broken by F1 |
| 7–15 | Includes | `stdbool/stdio/string`, common/log/model/own header | OK |
| 16–29 | `set_folders[9]` | Folder names: 3 grunt variants + 6 specials | OK; alias-name inconsistency S7 (comments at 98/100) |
| 30–41 | `part_files[SMOKE_OUTFIT_PARTS]` | 9 part filenames in enum order | OK today (PARTS=9 verified); fragility Sugg.1 |
| 42–54 | `stand_in[SMOKE_OUTFIT_PARTS]` | Right-leg parts borrow left leg; others self | OK by design; visual risk S5 |
| 55–62 | `struct outfit_set`, static `sets[9]` | `tried` flag + 9 parts + spade/pickaxe, zero-initialised | No cleanup/reload API: S1, S2 |
| 63–90 | `outfit_set_load(idx)` | Once-only load of 9 parts (scale 0.1) + 2 tools (0.05); logs part count | Unchecked `idx` safe for current internal callers; S1, S6, Sugg.2/3 |
| 91–104 | `outfit_set_for(outfit, player_id)` | 64→grunt `(unsigned)player_id % 3`; 65–70→sets 3–8; else NULL | Safe for any `unsigned char`; S7 comment names |
| 105–122 | `smoke_ext_outfits_part(...)` | Bounds/NULL guard, outfit part → stand-in → undead (only outfit 1) → usual | **F1, F2** |
| 123–137 | `smoke_ext_outfits_tool(...)` | Set's spade → pickaxe → NULL | OK per contract; visual risk S5 |
| 138–167 | `smoke_ext_outfits_intro_head(name)` | First space-delimited word matched against 7 special names; returns head or NULL | Bounded copy safe; parsing limits S3 |

## Confirmed bugs

### [F1] Undead fallback skipped for outfits 64–70; missing parts fall through to the human model — Severity: Medium; Category: logic / gameplay readability
- Location: lines 110–121 (esp. 119), vs. promise at lines 3–4.
- Evidence:
  ```c
  if(outfit == 1 && undead->voxels)
      return undead;
  return usual;
  ```
  Header contract (smoke_ext_outfits.h:26–27): "Picks the outfit's own part, then its stand-in, then the undead model, then the usual one."
- Why wrong: For outfits 64–70 a set exists, but if the part and its stand-in both failed to load (`voxels == NULL`), the `outfit == 1` test fails and `usual` is returned even when `undead->voxels` is present. Callers pass zombie models as `undead` and human models as `usual` (player.c:2213–2220, 2278–2279, 2550–2551; dead model at 576–577, 2179–2180), so the documented middle fallback never fires for exactly the outfits this file exists for. It only fires for outfit 1, which has no set at all.
- Trigger/specific case: TowerDefense pak absent/partial (e.g. `ZombieTank/Head.kv6` missing) while stock zombie models loaded; outfit 69 player drawn. Also fires if `usual->voxels` is itself NULL (usual failed to load) — an empty model is returned instead of the loaded undead one, making the part invisible.
- In-game/runtime effect: Zombie specials render with human head/torso/arms/legs (mixed with any outfit parts that did load), hurting enemy-type readability in a tower-defense mode; worst case an invisible part. Right legs are not masked when both leg files are missing: `leg_left` itself fell through to the human leg (player.c:2215–2220), so it propagates as the right leg's `usual`; only a missing right-leg file alone is covered, by the stand-in.
- Suggested fix:
  ```c
  if((outfit == 1 || set) && undead->voxels)
      return undead;
  ```
  (`set` is non-NULL exactly for 64–70; this keeps non-zombie outfits 0, 2–63, 71–255 on `usual`.) Optionally also prefer `undead` when `!usual->voxels && undead->voxels`.

### [F2] "Never returns NULL" contract violated; NULL `undead` also discards a valid outfit part — Severity: Low; Category: API contract / latent crash
- Location: lines 108–109.
- Evidence: `if(part < 0 || part >= SMOKE_OUTFIT_PARTS || !undead || !usual) return usual;` vs. header "Never returns NULL" (smoke_ext_outfits.h:27).
- Why wrong: If `usual == NULL` the function returns NULL. `kv6_render` itself NULL-guards (model.c:1158), but torso/leg results are dereferenced before rendering (`torso->zsiz` player.c:2227, `leg_left->xsiz`/`leg_right->xsiz` 2341/2354), so a NULL there would crash. If `undead == NULL` but `usual` and the outfit part are valid, the outfit skin is silently skipped. No current caller triggers this: all pass addresses of globals, except right-leg `usual = leg_left` (player.c:2219–2220), and `leg_left` is provably non-NULL today because its own call passes `&model_playerleg(c)` as `usual` with a valid part.
- Trigger/specific case: Future/other caller with no undead variant, or `leg_left` ever becoming NULL via this path.
- In-game/runtime effect: None today; latent crash via the torso/leg derefs, or silently unskinned player, if the contract is relied on as documented.
- Suggested fix: Only bail on invalid `part`; treat NULL `undead`/`usual` as "not available" inside the chain and return the first non-NULL of outfit/stand-in/undead/usual.

## Suspected issues / needs runtime test

### [S1] Permanent negative caching: no reload if assets appear after first draw — Severity: Low (suspected); Category: state / silently-not-working feature
- Location: lines 66–70 (`set->tried = true;` before loading), no reset/unload function in file or header.
- Evidence/why: A set first drawn before the TowerDefense pak is installed/mounted, or from a wrong working directory (paths are cwd-relative, line 73), is cached as empty for the process lifetime. Same pattern exists in grenade.c:60–61, suggesting convention, hence suspected not confirmed-as-bug.
- How to test: Launch without pak, spawn outfit 64 (log shows `0/9 parts`), install pak / fix cwd without restarting, respawn — check whether skin stays fallback.
- Suggested fix if unwanted: Expose a reload/reset hook called on pak mount or reconnect; or retry when `parts == 0`.

### [S2] No GPU/heap cleanup; stale display lists if GL context is recreated — Severity: Low (suspected); Category: resource lifetime
- Location: lines 56–62, whole file (no teardown).
- Evidence/why: `kv6_reload` (model.c:343–360) allocates `voxels` and `kv6_rebuild` destroys display lists, but nothing ever frees/destroys the 9 sets' 99 models, and `kv6_rebuild_complete` (model.c:218–252, called from `config_save`, config.c:324) rebuilds 33 stock models but no outfit set. Exit-only leak is harmless, and point/greedy setting changes are lazily re-synced per model at render (model.c:648–653), so that path may be covered; remaining risk is if the client destroys/recreates the GL context (fullscreen toggle, window recreate) or invalidates lists another way while `sets[].tried` and `has_display_list` stay set with stale list ids.
- How to test: Load an outfit, force context recreation path if one exists, redraw outfit vs. stock player; watch for missing/garbled parts or GL errors. Also run a leak checker at exit to size the static leak.
- Suggested fix if real: Register sets with whatever model-rebuild/context-loss path stock models use.

### [S3] Intro-head name parsing accepts only exact-case, space-delimited first words — Severity: Low (suspected); Category: input edge cases / UI
- Location: lines 152–165.
- Evidence/why: Copy stops only at `' '` or NUL (bounded at 31 chars — memory-safe, and over-long names simply never match). The hud caller passes the card's first line (hud.c:2549–2560) and the intro parser trims spaces/tabs off line ends (smoke_ext_intro.c:28), so a leading-space name is unlikely from that path; but a tab after the name, lowercase, multi-word, or hyphenated forms (`"Grunt\t..."`, `"grunt ..."`, `"Zombie Grunt"`, `"Grunt-2"`) yield no match → NULL → no head square at all (hud.c:2556–2565). Also "Caller"/"Toppler" names (see S7) have no entry. Card-text authorship beyond the parser was not verified; td_server.c:189–194 names are single exact-case words, so the happy path works.
- How to test: Feed the intro page card names with tab/lowercase/multi-word forms and each special name; check squares.
- Suggested fix if needed: Skip leading whitespace, stop at any `isspace`, `strcasecmp`.

### [S5] Borrowed models are unmirrored/mismatched: left leg as right leg, pickaxe as spade — Severity: Low (suspected); Category: gameplay feel / visual
- Location: lines 44–54 (stand-in), 132–135 (tool fallback).
- Evidence/why: Both are documented as intentional (XRSpades stand-ins; header tool contract), and the tool is only requested in the `TOOL_SPADE` case (player.c:2581–2584). But an asymmetric left-leg KV6 used on the right side keeps its pivot/asymmetry unmirrored, and a pickaxe swung with spade animation may read wrong. Cannot be judged from code alone.
- How to test: Remove `LegRight.kv6`/`Spade.kv6` from one folder, observe gait silhouette and dig animation.
- Suggested fix if ugly: Mirror at load time for right-leg stand-in; prefer NULL (stock spade) over pickaxe.

### [S6] First-draw synchronous load hitch; validity judged only by `voxels != NULL` — Severity: Low (suspected); Category: performance / malformed input
- Location: lines 71–82, 87, 114–117, 132–135, 163.
- Evidence/why: First render of each set reads/parses 11 files on the render path (intro head loads the whole set for one head); up to 9 such hitches as new specials appear. Separately, a structurally valid KV6 with zero voxels or absurd dimensions/pivot would pass the `voxels` test if `kv6_load` allocates a non-NULL buffer (its body and `kv6_valid_data` strictness were not inspected), rendering nothing instead of falling back (`kv6_render` early-returns on `voxel_count <= 0`, model.c:1158; absurd dimensions/pivot remain unjudged); `kv6_reload`'s return value is ignored everywhere here, which is safe only because missing/invalid files leave the zero-initialised struct untouched (model.c:344–352).
- How to test: Profile frame time on first spawn of each special and on intro-page open; craft valid-header zero-voxel and huge-dimension KV6 files in a folder and observe fallback vs. invisible part.
- Suggested fix if real: Preload sets at mode start/loading screen; check `kv6_reload(...) == 0` and/or voxel count in addition to pointer.

### [S7] Inconsistent special names in comments (Caller/Toppler vs. Healer/Tank) — Severity: Low (suspected); Category: documentation / maintainability
- Location: lines 98, 100 (`case 67: /* Caller */`, `case 69: /* Toppler */`).
- Evidence: td_server.c:190–191 defines `{"Tank", 69, ...}` and `{"Healer", 67, ...}`; this file's own intro table (lines 148–150) also uses Tank/Healer. The id→set mapping itself is correct (67→set 5 ZombiePurple, 69→set 7 ZombieTank, consistent with intro heads).
- Why suspected rather than confirmed stale: Caller/Toppler may be upstream XRSpades names (cf. lines 17–18); nothing in-tree proves them wrong. Either way, two names for the same ids invite a future maintainer to "fix" the mapping or folder choice based on the wrong name.
- Trigger/effect: No runtime effect; maintenance hazard only.
- Suggested fix: Rename comments to Healer/Tank, or note the XRSpades alias explicitly if Caller/Toppler are the upstream names.

## Gameplay / physics / feel risks

No physics, collision, dt, or input handling in this file. Feel/readability risks are F1 (zombie specials wearing human parts when files are missing — the highest-impact item here), S5 (unmirrored leg / wrong tool silhouette), and S6 (first-spawn hitch). Unknown/hostile outfit ids (0, 2–63, 71–255) and out-of-range part indices degrade safely to `usual`/NULL-tool.

## Suggestions (not bugs)

1. **Compile-time size guards** (lines 31, 44, 62): `_Static_assert(sizeof(part_files)/sizeof(*part_files) == SMOKE_OUTFIT_PARTS, ...)` and likewise `stand_in`. Benefit: if the enum grows, today the extra entries are NULL and `snprintf("%s", NULL)` is UB; assert turns it into a build error. Effort/risk: trivial/none.
2. **Check `snprintf` truncation** (lines 73, 79, 81): current longest path is 56 chars into a 96-byte buffer (verified), so safe today; checking the return prevents silently loading a truncated wrong path after a future folder rename. Effort: small.
3. **Log tool load result too** (lines 85–89): log line counts only body parts; a set can log `9/9` while spade+pickaxe both failed. Add `spade/pickaxe` booleans. Effort: trivial; aids pak debugging.
4. **Name the outfit ids** (lines 94–101, 119): constants/enum for 1 (undead) and 64–70 instead of magic numbers duplicated with player.c:183 (`p->outfit == 1`). Benefit: F1-class mistakes get harder. Effort: small, touches header.
5. **Bounds-assert `outfit_set_load` idx** (line 66): all current callers pass 0–8 (pointer difference at 112/131, constants at 148–150), but the function itself dereferences `sets[idx]`/`set_folders[idx]` unchecked. A debug assert documents the precondition. Effort: trivial.
6. **Preload or head-only load for intro page** (lines 161–163): avoid loading 10 unneeded models to show one head, or preload all sets when the mode page opens. Benefit: removes S6 hitch from UI. Effort: moderate; interacts with S1 caching.

## Cross-file checks

- `smoke_ext_outfits.h:13–38` — enum order/count (`SMOKE_OUTFIT_PARTS` = 9, matching both 9-entry tables) and the documented fallback/"Never returns NULL" contract used for F1/F2.
- `player.c:576–577, 2179–2180, 2213–2220, 2278–2279, 2293–2295, 2550–2551` — `undead` = `model_zombie_*`, `usual` = `model_player*` (right leg: `leg_left`); results passed directly to `kv6_render`. Basis for F1/F2 impact.
- `player.c:2581–2584` — tool requested only under `TOOL_SPADE`, NULL falls back to store/usual tool. Basis for S5 scoping.
- `player.c:182–183` — outfit 1 is the undead outfit. Basis for F1 fix shape.
- `hud.c:2549–2565`, `smoke_ext_intro.c:28,62–80` — hud passes the card's first line; parser trims line ends and splits `Name - description`; intro head NULL means no square. Basis for S3.
- `model.c:218–252,343–368,648–653,1157–1158` — `kv6_rebuild_complete` rebuilds 33 stock models, no outfit sets; `kv6_reload` leaves target untouched on missing/invalid file, frees old voxels/display lists on success, return `-1/0`; render lazily re-syncs point/greedy and NULL/`voxel_count<=0`-guards. Basis for F2, S2, S6. Also `player.c:493` (corpse stores `player_id`, not slot), `player.c:2227,2341,2354` (torso/leg derefs), `config.c:324` (rebuild caller).
- `td_server.c:188–195` — special name↔outfit id table (Spitter 65, Tank 69, Healer 67, Leaper 66, Breaker 68, Boomer 70). Basis for F3 and confirming intro-head mapping.
- `grenade.c:49–66` — same lazy `tried`-flag + cwd-relative `TowerDefense/...` path convention. Basis for S1 being convention, not isolated bug.
- Arithmetic: longest constructed path `TowerDefense/kv6/Player/ZombieSpitter/LegRightCrouch.kv6` = 56 chars < 96-byte buffers (lines 72, 78); the TorsoCrouch variant is 53.

## Coverage statement

Read all 167 lines of `src/smoke_ext_outfits.c` in full (numbered output), plus the cross-file snippets listed above (grep-extracted, not whole files). Not verified: `kv6_load`/`kv6_valid_data` internals (zero-voxel allocation/huge-dimension behaviour, S6), card-text authorship beyond the intro parser (S3), GL-context recreation handling (S2), actual asset folder contents/scales/pivots (S5), and thread affinity of callers (no evidence of off-render-thread calls was sought beyond the caller snippets; `tried` flag is not atomic, so concurrent first use would be a data race if such a caller exists). Verified in pass 1: `kv6_render` NULL guard, corpse `player_id` storage, and `kv6_rebuild_complete`'s omission of outfit sets.

## Verification pass 1
- Source lines re-read: 167; findings checked: 9 (F1–F3, S1–S6; plus 6 suggestions); corrections: 8 — (1) F1 right-leg masking claim reversed (human leg propagates via leg_left); (2) F2 corrected: kv6_render NULL-guards (model.c:1158) but torso/leg results are dereferenced (player.c:2227/2341/2354), leg_left provably non-NULL today; (3) F3 downgraded to S7 (Caller/Toppler may be upstream XRSpades names, staleness unproven); (4) S2 strengthened/qualified with kv6_rebuild_complete omission (model.c:218–252, config.c:324) and lazy point/greedy re-sync (model.c:648–653); (5) S3 corrected for intro-parser trimming/card first line and no-square (not empty-square) effect; (6) S4 removed (see below); (7) S6 qualified by kv6_render voxel_count guard; (8) longest-path example fixed (LegRightCrouch=56, TorsoCrouch=53) and cross-file/coverage-statement refs updated. F1/F2 line numbers, evidence, triggers and severities re-verified against header contract and player.c callers; no other finding changed.
- False positives removed/downgraded: S4 removed (corpse stores player_id at player.c:493, not a slot, so alive/corpse variant pop is disproven; negative-id and intro-variant-0 points are not defects); F3 downgraded to suspected S7.
- Missed findings added: None (block-by-block re-scan: bounds, stand-in/enum order, folder/id mapping, name-copy bound, path length, tool/intro fallbacks all verified; remaining risks already covered by F1/F2/S1–S3/S5–S7).
- Coverage fixes: None to ranges — table already tiles 1–167 contiguously; only finding-ID references in table/gameplay section updated for S4 removal and F3→S7.
- Remaining unverified: kv6_load/kv6_valid_data internals (S6), GL-context recreation path (S2), card-text authorship beyond intro parser (S3), asset contents/scales/pivots (S5), caller thread affinity.
