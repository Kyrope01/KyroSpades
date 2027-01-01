# Audit: src/hud.h
- Lines/bytes: 122 lines, 4155 bytes. Role: declaration-only header for the HUD/screen system — defines the `struct hud` callback vtable (init/render/input/touch/ui_images/overlay), `struct serverlist_entry`, extern screen instances and globals (`hud_active`, `screen_current`, `show_exit`, player stats), and prototypes for scale/rect/accent helpers. No executable code, macros with side effects, or inline functions.
- Overall risk verdict: Low in-file risk. No memory/logic bug can execute from this header alone; the real risks are contract gaps it leaves to callers (NULL callbacks/`hud_active`, fixed-size untrusted server strings, undocumented flag-icon sentinel) plus three confirmed Low defects (two portability/type-safety, one dead-declaration pair). Nothing Critical/High/Medium confirmed.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-19 | Blank line + GPL license comment | Provenance (KyroSpades, 2017-2020) | OK |
| 20-28 | Include guard, `<stdbool.h>`, `microui.h`/`texture.h`/`window.h` | Guard + types for `bool`, `mu_Context`, `texture`, `window_instance` | OK; heavy includes, see Suggestions 3 |
| 29-56 | `struct hud` vtable + `render_world`/`render_localplayer`/`ctx`/`render_2D_overlay` | Per-screen callbacks; long comment (43-54) correctly explains overlay must draw after microui replay and why it is last for positional initializers | F1, S1, S5 |
| 57-67 | `struct serverlist_entry` | Fixed buffers `name[32] map[21] gamemode[8] identifier[32] country[4]`, `current/max/ping/pinned` ints | S3 |
| 68-73 | `screen_current`, `show_exit` externs; `hud_process_aimtrainer_request(void)`, `hud_deinit(void)` | Menu state globals + 2 prototypes (correct `(void)`) | S6 |
| 74-90 | 13 extern `hud_*` instances; `hud_active`, `hud_window` pointers | Screen registry + active-screen/window globals | S1, F3 |
| 91-99 | `HUD_FLAG_INDEX_START 64`; `hud_change`, `hud_ui_scale`, `hud_minimap_rect` | Flag icon base; screen switch; scale; minimap rect (y-down documented) | F2, S1, S4 |
| 100-111 | `hud_palette_rect`, accent getters, `hud_init`, `hud_ime_update`, `hud_mousemode`, `hud_accent_color`, `hud_common_sidebar` | Palette rect, accent colour, lifecycle, mouse mode, sidebar | F1, F3 |
| 112-122 | Player-stats externs, `player_stats_reset(void)`, `#endif` | Session counters (`int` x5, `float distance`) | S6 |

## Confirmed bugs
### [F1] Empty-parentheses declarations disable parameter type checking — Severity: Low; Category: portability/type-safety; Location: lines 31-32, 107-108, 110
Evidence: `void (*init)();`, `void (*render_3D)();`, `void hud_init();`, `void hud_ime_update();`, `int hud_accent_color();` — inconsistent with `(void)` used at lines 72-73, 95, 104-106, 120.
Why wrong: In pre-C23 C, `()` means *unspecified* parameters, not "no parameters" (in C23/C++ it means `(void)`), so semantics depend on dialect. A caller may pass arguments, or a positional initializer may install an `init`/`render_3D` function with an incompatible signature, with no required diagnostic — precisely the two vtable slots where the positional-initializer design (lines 52-54) most needs checking.
Trigger/specific case: `hud_init(1);` or assigning `void f(int)` to `.init` compiles silently under C17; definitions `hud.c:313 void hud_init()`, `hud.c:385 inline int hud_accent_color()`, `hud.c:511 void hud_ime_update()` perpetuate it.
In-game/runtime effect: None today (all observed calls pass no arguments); latent ABI/stack mismatch if a signature drifts.
Suggested fix: `void (*init)(void); void (*render_3D)(void); void hud_init(void);` etc., and match definitions.

### [F2] Parameter named `new` (and no `extern "C"`) makes header unusable from C++ — Severity: Low; Category: portability; Location: line 94 (whole header for linkage)
Evidence: `void hud_change(struct hud* new);`
Why wrong: `new` is a C++ keyword; any C++ TU including this header fails to parse, and without `extern "C"` guards declarations would also get C++ linkage. Harmless in a pure-C build, a hard break for C++ tools/tests/platform shims.
Trigger/specific case: `#include "hud.h"` from a `.cpp`/`.mm` file.
In-game/runtime effect: Build failure only; no runtime effect in current C build. (Definition at `hud.c:543` uses the same name.)
Suggested fix: Rename to `next`/`new_hud` in declaration and definition; optionally wrap declarations in `#ifdef __cplusplus extern "C" { ... } #endif`.

### [F3] `hud_mapload` and `hud_mousemode` declared with no definition or use in src/ — Severity: Low; Category: dead declaration / link risk; Location: lines 76, 109
Evidence: Full `src/**/*.{c,h}` grep: `hud_mapload` occurs only at hud.h:76 and `hud_mousemode(` only at hud.h:109. The other 12 declared screens have definitions, `hud_init` allocates ctxs for 11 screens (hud.c:314-324, omitting ingame/mapload; lines 341-344 are its alloc-failure cleanup, not `hud_deinit`), and `hud_deinit` (hud.c:6494-6504) frees those 11.
Why wrong: A declared-but-undefined screen/function invites a switch/call that fails at link time, and misleads readers about available screens/mouse modes.
Trigger/specific case: First reference to `hud_mapload`/`hud_mousemode` from any TU in this tree.
In-game/runtime effect: None while unreferenced; link failure on first use.
Suggested fix: Remove both declarations, or add definitions if the screen/mode is intended.

## Suspected issues / needs runtime test
### [S1] NULL contract for `hud_active`, callbacks, and `hud_change` argument is unstated and inconsistently defended — Severity: Low (Medium if reachable pre-init); Category: null deref / UI state; Location: lines 30-56, 89, 94
Evidence: Most vtable slots are optional in practice — e.g. `hud_serverlist` (`hud.c:7526-7540`) has NULL `render_3D`/keyboard/mouse/scroll, `hud_ingame` NULL `ui_images`/overlay — and observed dispatchers do check (`hud.c:568 if(hud_active->init)`, `main.c:1769/1788/1860/1892`, `window.c:405/1549`). But many sites dereference `hud_active` itself unchecked (`main.c:687,1437,2945`, `player.c:316`, `hud.c:513,553`), while others explicitly check it (`cameracontroller.c:306,418`, `window.c:1554,1690`), implying NULL is possible. Header states neither "hud_active is non-NULL after hud_init" nor "hud_change(NULL) is/isn't allowed" (`hud.c:551 hud_active = new;` then line 553 dereferences it). Verified: `hud_active` is zero-initialised (`hud.c:108 struct hud* hud_active;`), no observed caller passes NULL (all `&hud_*` or the `hud_struct` nav parameter, hud.c:6897), and `hud_init`'s alloc-failure path returns at hud.c:345 without calling `hud_change`, leaving `hud_active` NULL if it was the first init.
Trigger/test: Fire a window/input/resize callback before first `hud_change`, or call `hud_change(NULL)` in a debug build; confirm initial value of `hud_active` and init ordering vs window callback registration.
Effect if real: Null-deref crash on startup/edge input. Fix: document invariant in header; guard `hud_change` (`if(!new) return;`) and/or the unchecked dispatch sites.


### [S3] `serverlist_entry` fixed buffers have no size constants or NUL-termination contract for untrusted data — Severity: Low; Category: buffer/truncation, untrusted input; Location: lines 58-67
Evidence: `char name[32]; char map[21]; char gamemode[8]; char identifier[32]; char country[4];` (usable 31/20/7/31/3 chars + NUL). Entries are built from server-list data (`ping.c:256 struct serverlist_entry e;`, `hud.c:7430` count validation, `hud.c:7453` memset, `hud.c:6702` memcpy into list) and sorted/displayed, but header exports no `*_MAX` defines and doesn't state fields are always NUL-terminated/truncated.
Trigger/test: Feed a server list with over-long name/map/gamemode/identifier/country (incl. exactly buffer-size, no NUL) and audit fill sites in ping.c/hud.c for `strcpy`/`strncpy`-without-terminator; check `current>max`, negative `ping/current` rendering/sort.
Effect if real: Truncated/garbled rows at best; OOB read in `%s`/strcmp sort comparators (hud.c:6596-6670) at worst. Fix: named constants + documented "always NUL-terminated, truncated" invariant, or `snprintf` at fill sites. Not confirmed, and narrowed on verification: the LAN fill path terminates fields explicitly (`ping.c:258-270` strncpy + forced NUL, `snprintf` identifier) and the master-list path uses `calloc`+`memset`+`hud_serverlist_copy_field` (hud.c:7436,7453,7459-7463); only `copy_field`'s body was not read, so the remaining risk is the undocumented contract, not an observed overflow.

### [S4] Flag-icon sentinel (id 63 / offset -1) is implicit and undocumented — Severity: Low; Category: magic number / possible OOB atlas offset; Location: line 92 (with line 39 `ui_images`)
Evidence: `#define HUD_FLAG_INDEX_START 64`, producer `hud.c:7256 texture_flag_index(serverlist[k].country) + HUD_FLAG_INDEX_START`, consumer `main.c:1852 if(cmd->icon.id >= HUD_FLAG_INDEX_START - 1)` then `main.c:1854 texture_flag_offset(cmd->icon.id - HUD_FLAG_INDEX_START, &u, &v)`. So id 63 is treated as a flag with offset -1 — consistent with `texture_flag_index` returning -1 for unknown country, but header defines no `HUD_FLAG_INDEX_UNKNOWN` and doesn't reserve id 63.
Trigger/test: Unknown/empty `country[4]` is safe — verified `texture_flag_index` returns -1 (texture.c:125-128) and `texture_flag_offset(-1)` explicitly yields the fallback UV (texture.c:131-138), so no OOB atlas read. Remaining check: no legitimate `ui_images` icon uses id 63 (it would be misrouted to the flag atlas and never reach `main.c:1860`); observed icon ids are small (e.g. 16/17, hud.c:6880-6881).
Effect if real: Only a misrouted icon if id 63 is ever assigned to a non-flag image. Fix: `#define HUD_FLAG_INDEX_UNKNOWN (HUD_FLAG_INDEX_START-1)` + comment reserving the range.

### [S5] Mutable per-instance state (`ctx`, `render_localplayer`) has no lifecycle/reset contract — Severity: Low; Category: stale state / leak; Location: lines 40-42, 73, 107
Evidence: Screens are shared mutable globals; `hud.c:3021 hud_active->render_localplayer = players[local_player_id].team != TEAM_SPECTATOR && ...` writes through `hud_active` rather than `hud_ingame`, `render_world`/`render_localplayer` are plain `char` (not `bool`, despite `<stdbool.h>`), `ctx` ownership is unstated (`hud_init` mallocs 11 ctxs at hud.c:314-324; ingame/mapload excluded; a second `hud_init()` would overwrite/leak pointers). Verified correction: `hud_deinit` frees the 11 ctxs at hud.c:6494-6504 but does NOT NULL them (hud.c:341-344 is `hud_init`'s alloc-failure cleanup), so `hud_change`/a second `hud_deinit` after deinit would touch freed ctxs via hud.c:553. Conversely `main.c:1790-1800` is guarded by `if(ctx)` at main.c:1792, so no unguarded `ctx->style` deref there.
Trigger/test: Call `hud_init()` twice / `hud_deinit()` then `hud_change()` or `hud_deinit()` again under ASan/LSan (no such sequence observed; `hud_deinit` is called once at main.c:2347); spectate→switch screen→return and check `render_localplayer` isn't stale on a non-ingame screen.
Effect if real: Leaked `mu_Context`s, local player drawn/hidden wrongly after screen switches, crash if a screen lacks ctx. Fix: document ownership/idempotency; write `hud_ingame.render_localplayer` explicitly or reset flags in `hud_change`.

### [S6] Unbounded `int`/`float` state globals: toggle, screen enum, stats counters — Severity: Low; Category: overflow/state machine; Location: lines 59-66, 69-70, 113-118
Evidence: `show_exit` is `int` but toggled with `show_exit ^= 1` (`hud.c:5590`), correct only if invariantly 0/1; `screen_current` is `int` compared against `SCREEN_NONE/TEAM_SELECT/GUN_SELECT` defined elsewhere, so any TU can assign an unmatched value and no branch handles it; stats are `int` incremented from network events (`network.c:399,437,448 player_stats_blocks_placed += blen;`, kills/headshots/deaths 1173-1179) and `float player_stats_distance` accumulated at `hud.c:3037` then cast `(int)` at `hud.c:3908`.
Trigger/test: Long session / large `blen` line-fill for counter overflow (signed overflow is UB); NaN `dist` once poisons distance permanently until reset; set `show_exit=2` then toggle (stays truthy, exit menu stuck).
Effect: Stuck exit menu/screen, wrong/UB stats display; all require extreme or buggy writers — no such writer observed. Fix: `bool show_exit`, an enum type for `screen_current`, saturating/`long long` counters, `isfinite` guard on distance.


## Gameplay / physics / feel risks
No physics, dt, collision, or interpolation code in this header — N/A directly. Indirect feel risks only: screen/input state getting stuck (S1, S6), stale local-player rendering after spectate/screen switch (S5). (Former S7 scale-mismatch claim removed: verified `main.c:1785-1786 scalex=width/800, scalef=height/600`, so `scalef` passed as `scaley` is exactly the Y scale.) The overlay ordering design itself (lines 43-55, verified at main.c:1892-1893) is sound and well documented.

## Suggestions (not bugs)
1. Use designated initializers for all `struct hud` instances (`.init=..., .render_2D=...`): kills the positional-shift hazard the lines 52-54 comment works around (chatlog.c:2479 already relies on trailing zero-fill). Low effort, mechanical; risk is churn in 12 initializers.
2. Add named constants/enums: serverlist field sizes, `HUD_FLAG_INDEX_UNKNOWN`, mouse-mode values for `hud_mousemode(int)` (line 109, modes currently defined elsewhere), and `bool` for `render_world/render_localplayer/pinned`. Benefit: contracts visible at declaration; risk: touching fill/compare sites.
3. Forward-declare `struct texture; struct window_instance;` plus `typedef struct mu_Context mu_Context;` (header uses the typedef name `mu_Context*`, not `struct mu_Context*`, so a plain struct forward-declaration is insufficient) and drop `microui.h`/`texture.h`/`window.h` includes — only pointers are used. Benefit: faster builds, less macro pollution; risk: TUs relying on transitive includes will need explicit includes.
4. Document callback contracts in-header: which slots may be NULL, `ui_images` `resize` out-param (may it be NULL? must callee always set it? may it return NULL texture?), `input_keyboard`'s `internal` argument meaning, `input_touch`'s `void* finger` actual type/lifetime (type erasure invites bad casts), coordinate origin/units for mouse/touch callbacks (lines 35-38, unlike the y-down rect notes at 96-102), and non-NULL requirements for `hud_minimap_rect`/`hud_palette_rect`/`hud_accent_rgb` out-pointers (lines 99-103).
5. Split immutable vtable from mutable state (`const struct hud_vtable` + per-screen state struct for `ctx`/flags): prevents accidental callback overwrite and makes S5 invariants enforceable. Medium effort, touches all dispatch sites.
6. Namespace the include guard (`KYRO_HUD_H`) — `HUD_H` is generic enough to collide with a vendored header, silently skipping this file. Trivial effort/risk.

## Cross-file checks
One batched grep pass over `src/**/*.{c,h}` (no whole files read):
- `struct hud hud_* =` definitions + 14 lines context each: chatlog.c:2479, hud.c:6163/7526/8143/8844/9171/9409/9524/10008/10024/10040/10058 — verified field order/count vs lines 30-56, NULL-optionality, chatlog omitting overlay, and absence of `hud_mapload`/`hud_mousemode` anywhere else in src/ (S1, F3).
- `render_2D_overlay`, `hud_active->`, `hud_active =/==/!=`, callback call sites: main.c:687/1437/1769-1893/2030-2322/2945-2995, hud.c:513-569/3021, window.c:405-410/768-774/1114-1119/1486-1697, cameracontroller.c:306/418, player.c:316 — NULL-check consistency, overlay dispatch, `scalef`=height/600=Y-scale (S1, S5).
- `serverlist_entry`, `HUD_FLAG_INDEX_START`: hud.c:6185/6596-6707/7185-7205/7256/7319/7430-7483, ping.c:256, main.c:1852-1862 — entry storage/sort, flag sentinel (S3, S4). Generic `.name/.map/...` grep was too noisy (517 hits) to audit fill sites; hence S3 stays suspected.
- `hud_init/hud_ime_update/hud_accent_color`, `hud_change(`, `screen_current/show_exit`, `player_stats_*`, rect/accent/scale helpers, `hud_window`, `->ctx =`: hud.c:109-132/229-444/511-597/6482-6901, main.c:1824/1979/2890, network.c:399-448/1173-1179/2207, player.c:2851, chatlog.c:46-2157 — definition forms (F1/F2), ctx allocation set (S2/S5), toggle/counter writers (S6).

## Coverage statement
Read all 122 lines (1-122) of src/hud.h in full via numbered output; block table tiles 1-EOF with no gaps. Cross-file evidence is grep-level only (snippets above), per budget: implementations in hud.c/main.c/window.c/ping.c were not read in full, so S1,S3-S6 runtime reachability could not be fully verified and are labelled suspected accordingly; `texture_flag_offset(-1)` safety, `hud_mapload`/`hud_mousemode` absence, LAN/master serverlist termination, guarded `ctx->style` access, and `scalef` semantics were verified in pass 1 (see log). Build dialect (C standard/C++ TUs) also unverified, which bounds F1/F2 severity.

## Verification pass 1
- Source lines re-read: 122; findings checked: 9 (F1-F2, S1-S7); corrections: 7 — (1) S2 promoted to F3, (2) S7 removed, (3) S4 OOB claim withdrawn/-1 verified safe, (4) S3 narrowed (LAN ping.c:258-270 and master hud.c:7436/7453/7459-7463 terminate fields), (5) S5 corrected (main.c:1792 `if(ctx)` guard; hud_deinit hud.c:6494-6504 frees without NULLing, hud.c:341-344 is hud_init alloc-failure cleanup not hud_deinit), (6) S1 strengthened (hud_active zero-init hud.c:108, hud_init alloc-fail return hud.c:345 leaves it NULL, no NULL caller observed), (7) Suggestion 3 fixed to require `typedef struct mu_Context mu_Context;`; header/coverage/gameplay/cross-file references updated to match. F1/F2 line numbers, evidence and Low severity verified correct.
- False positives removed/downgraded: S7 removed (scalef=height/600 is the Y scale, main.c:1785-1786); S3 and S4 downgraded/narrowed as above (downgraded=2).
- Missed findings added: none with new IDs (hud_deinit non-NULLing folded into existing S5); block-by-block re-scan found no other memory/OOB/overflow/state bug in this declaration-only header.
- Coverage fixes: none needed — table tiles 1-122 contiguously; only finding-ID references in rows updated (S7/S2 removed, F3 added).
- Remaining unverified: hud_serverlist_copy_field body, pre-init callback ordering vs hud_init, build C dialect/C++ TUs (bounds F1/F2), whether any ui_images icon will use id 63, double-init/deinit call sequences.
