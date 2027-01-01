# Audit: src/sound.h
- Lines/bytes: 144 lines, 4558 bytes. Role: public sound API — conditional OpenAL header selection, `SOUND_SCALE`, `enum sound_space`, `struct Sound_wav`, 51 extern `Sound_wav` declarations / 54 objects (incl. `sound_lightning[4]`), and prototypes for weather loops, one-shot/sticky playback, load/reload, volume, init/deinit/update. No executable code, macros with bodies, or inline functions.
- Overall risk verdict: **Low.** Clean, self-contained declaration header; no memory/logic bug can execute here. 2 confirmed Low API defects (F1 const, F2 silent load/init failure); remaining risks are suspected API-contract hazards (undocumented ranges/coordinate space, redundant sticky identity, coupling) whose impact depends on `sound.c`/callers.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-20 | License banner | GPL notice, leading blank line | OK |
| 21-39 | Include guard + OpenAL includes | `SOUND_H` guard; under `USE_SOUND`, Apple desktop → `<OpenAL/*.h>`, else `<AL/*.h>` (iOS openal-soft rationale in comment) | S1 |
| 40-44 | `#include "player.h"`, `SOUND_SCALE 0.6F` | Pulls full player/network types; world→OpenAL distance scale | S7, S8 |
| 45-55 | `enum sound_space`, `sound_enabled`, `struct Sound_wav` | `SOUND_WORLD/LOCAL`; mutable enable flag; `{unsigned int openal_buffer; float min,max;}` | S2, S4, S6, S8 |
| 56-120 | 51 extern `Sound_wav` declarations (54 objects) | Footsteps/wade/jump/land/hurt, weapons, hits, UI, debris, zoom, screenshot, rain/snow/dust, `sound_lightning[4]` | S6 |
| 121-130 | Weather API | `sound_{rain,snow,dust}_{start,stop,update(float dt)}` | S4, S8 |
| 131-144 | Core API + `#endif` | `sound_volume/create_sticky/create/create_volume/update/reload/load/init/deinit` | F1, F2, S3-S5, S8 |

## Confirmed bugs
### [F1] `sound_load` takes mutable `char*` for a path, unlike `sound_reload` — Severity: Low; Category: const-correctness/portability; Location: 139-140
Evidence: `int sound_reload(struct Sound_wav* wav, const char* name, ...);` vs `void sound_load(struct Sound_wav* wav, char* name, float min, float max);`
Why wrong: callers pass string literals (e.g. `grenade.c:364`, `smoke_ext_turrets.c:200-202`, many in `sound.c:1085+`) into a writable pointer; a `const char*` path variable cannot be passed without a cast, and `-Wwrite-strings`/C++ compilation rejects/warns. If the callee ever wrote through it, literal mutation is UB (no evidence it does).
Trigger: pass a `const char*` config/skin path, or build as C++.
Effect: compile friction/casts that defeat const checking; no runtime effect today.
Suggested fix: `void sound_load(struct Sound_wav* wav, const char* name, float min, float max);` and match definition at `sound.c:981`.

### [F2] `sound_load`/`sound_init` cannot report failure — Severity: Low; Category: ignored errors/API; Location: 139-141
Evidence: `sound_reload` returns `int`, `sound_load` and `sound_init` return `void`.
Why wrong: missing/corrupt wav, disabled sound, and success are indistinguishable to callers (likewise init success/failure has no return channel); the only observable is later silence (implementation guards `!w->openal_buffer`, `sound.c:636`, so no crash — verified by grep).
Trigger: renamed/missing asset in a skin/mod pack, first load at init.
Effect: silently missing gameplay cues (hit/headshot/reload) with no caller-side fallback/log decision.
Suggested fix: return `int` with documented semantics matching `sound_reload` (whose return meaning is itself undocumented here — see S8), mark warn-unused-result where supported; keep ignoring it at init call sites explicitly if desired.

## Suspected issues / needs runtime test
### [S1] macOS forced to system OpenAL headers regardless of linked library — Severity: Low (suspected); Category: portability; Location: 28-38
Evidence: `#if defined(__APPLE__) && !TARGET_OS_IPHONE` → `<OpenAL/al.h>`; comment says iOS ships openal-soft instead.
Why suspected: if macOS build links openal-soft (or target is tvOS/visionOS, where `TARGET_OS_IPHONE` semantics differ from the "iOS" comment), header/library mismatch or missing framework. Build files not consulted.
Test: check CMake/link line per Apple target; build macOS + iOS + tvOS configs and confirm header matches linked lib.

### [S2] `openal_buffer` is `unsigned int`, not `ALuint` — Severity: Low (suspected); Category: portability; Location: 52-54
Evidence: `unsigned int openal_buffer;` while OpenAL headers are only included under `USE_SOUND` (24-39).
Why suspected: deliberate decoupling for no-sound builds, and `ALuint` is `unsigned int` on all known OpenAL implementations, but the header does not enforce it; a platform where they differ would truncate/alias buffer names.
Test: `_Static_assert(sizeof(unsigned int)==sizeof(ALuint))` in `sound.c` under `USE_SOUND`; grep showed truthiness checks at `sound.c:322,396,636` (assignment sites not exhaustively sampled).

### [S3] `sound_create_sticky` redundant identity can disagree — Severity: Low (suspected); Category: logic/API; Location: 133
Evidence: `void sound_create_sticky(struct Sound_wav* w, struct Player* player, int player_id);`
Why suspected: nothing states `player == &players[player_id]` or which is authoritative. The definition does validate `!player || player_id < 0 || player_id >= PLAYERS_MAX` (`sound.c:735`), so negative/oversized-id OOB is disproven; but it then passes `player->pos` and `player_id` separately to `sound_createEx` (`sound.c:736`), so a mismatched pair can still split the position source from the id used downstream. Sampled call sites pass consistent pairs (`network.c:1398`, `player.c:1209,1232,1254,1280`).
Test: runtime-test a mismatched (but in-range) pair in a debug build; range validation already verified at `sound.c:735`.
Suggested fix: drop one parameter (prefer id, resolve internally with bounds check) or document+assert the invariant.

### [S4] Invalid enum/float inputs unspecified — Severity: Low (suspected); Category: edge cases; Location: 45-48, 124-140
Evidence: plain `enum sound_space {SOUND_WORLD, SOUND_LOCAL}`; all-float params, no stated validation.
Why suspected: cast `(enum sound_space)7`, NaN/Inf coordinates, negative/huge `vol`, `min>max`, negative `dt` may propagate into OpenAL (`alSource3f`/`alListener3f` at `sound.c:689-692,879-880`) producing stuck/silent sources or AL errors. NULL `w`/`wav` is guarded in create/load paths (sound.c:636,983); reload NULL-`wav` not verified.
Test: unit/debug harness calling each entry with NaN coords, `vol=-1/1e30`, `dt=-1`, invalid enum; check `alGetError` and source cleanup in `sound_update`.

### [S5] World-coordinate convention ambiguity causing misplaced audio — Severity: Low (suspected); Category: gameplay/feel; Location: 134, 137
Evidence: see S8 call-site forms; additionally the sticky definition passes raw `(player->pos.x, player->pos.y, player->pos.z)` (`sound.c:736`) and `grenade.c:366` passes raw `(g->pos.x,g->pos.y,g->pos.z)`, vs the transformed `(p->pos.x,63.0F-p->pos.z,p->pos.y)` at `player.c:2928`.
Why suspected: if some world callers pass raw `(x,y,z)` where implementation expects `(x,63-z,y)`, height/lateral position swap — audible as sounds above/below or mirrored, hard to notice in testing. Not proven: grenade/map callers may already store transformed pos.
Test: audit each `SOUND_WORLD` call site against one documented convention (S8 fix); in-game, trigger bounce/debris/build sounds at known heights and compare perceived direction.

### [S6] Mutable extern globals with no invariant protection — Severity: Low (suspected); Category: encapsulation/memory; Location: 50, 57-120
Evidence: `extern int sound_enabled;` and 51 `extern struct Sound_wav sound_*;` declarations (54 objects) (not `const`, not accessor-mediated).
Why suspected: any TU can overwrite `openal_buffer`/`min`/`max` or set `sound_enabled` to arbitrary values; copying one wav over another could make deinit delete the same AL buffer twice or leak the overwritten one. No such write found in grep (writes are in `sound.c` init/deinit/load); `int` vs `bool` also permits values other than 0/1, though all checks are truthiness.
Test: grep assignments to `sound_*`/`sound_enabled` outside `sound.c` (none in sampled hits); consider `extern const` is impossible since load mutates — use accessor or document read-only-after-init.

### [S7] Full `player.h` include for a single pointer parameter — Severity: Low (suspected); Category: coupling/include-cycle fragility; Location: 41, 133
Evidence: `#include "player.h"`; only use is `struct Player* player` in `sound_create_sticky`.
Why suspected (design, not a runtime bug): every includer (15 TUs incl. headers `weapon.h:25`, `skins.h:6`) transitively gets `player.h`→`aabb.h`/`network.h` (player.h:26-27), slowing builds and creating cycle risk: if that chain ever includes `sound.h` while `SOUND_H` is already defined (sound.h included first), the inner inclusion expands empty and any `Sound_wav` use in that chain becomes an unknown/incomplete-type error.
Trigger: adding an include to `player.h`/`network.h`; touching `player.h` rebuilds all sound includers.
Effect: build-time only today; brittle header graph.
Suggested fix: replace line 41 with `struct Player;` forward declaration.

### [S8] No documented contract for ranges, units, or coordinate space — Severity: Low (suspected); Category: API contract; Location: 43, 52-55, 122-140
Evidence: `float min, max;`, `sound_volume(float vol)`, `sound_create(..., float x, float y, float z)`, `sound_rain_update(float dt)`, `sound_reload`'s `int` return — no comments except `sound_create_volume` gain note (135-137).
Why suspected (design, not a runtime bug): header never states whether `min/max` are reference/max distances (sampled pairs include `(0.1F,32.0F)`, with max up to `1024.0F` for pickup/horn/lightning), valid `vol` range, `dt` unit/sign, or whether world coords are raw game `(x,y,z)` or transformed. Call sites differ in form: `player.c:2928` passes `(pos.x, 63.0F-pos.z, pos.y)`, `player.c:2953` passes `(pos.x,pos.y,pos.z)` (local, presumably ignored), `network.c:411` passes `(p->x+0.5F, gy+0.5F, p->y+0.5F)`.
Trigger: new caller copies the wrong convention or passes `min>max`.
Effect: sounds at wrong height/position, inaudible or deafening, weather fades misbehaving — silently, since signatures accept all floats. See S4/S5 for runtime side.
Suggested fix: one comment block: coordinate convention for `SOUND_WORLD` (axis order, height transform), `min/max` meaning + `0<min<=max`, `vol` range, `dt` seconds `>=0`, NULL `w` allowed or not, `sound_reload` return meaning.

## Gameplay / physics / feel risks
No physics here. Feel risks are F2 (silently missing hit/reload cues), S8/S5 (misplaced world audio), S3 (reload/spade sound attached to wrong player), S4 (weather `dt`/volume edge cases → stuck rain/snow/dust loop). `SOUND_SCALE 0.6F` (43) uniformly scales source+listener position/velocity (sound.c:689-692,879-880), so Doppler/attenuation distances are consistently compressed — intentional, but changing it retunes every `min/max` pair.

## Suggestions (not bugs)
1. Forward-declare `struct Player;`, drop `player.h` (S7) — faster builds, no cycle risk; trivial effort.
2. Add `SOUND_LIGHTNING_COUNT 4` and use it in `sound_lightning[COUNT]` (120) so `sky.c:149-150` (`% 4u` + indexing) cannot hardcode a stale bound; likewise consider `sound_footstep[4]`/`sound_wade[4]` arrays instead of 1-4 globals (57-65) to remove array-of-pointers workarounds (`player.c:2947`). Medium churn, do opportunistically.
3. `sound_enabled` → `extern _Bool`/accessor `sound_is_enabled(void)`; documents 0/1 invariant (S6).
4. Add `extern "C"` guards + more unique guard name (`KYROSPADES_SOUND_H`) for C++/vendoring safety; zero runtime risk.
5. Const-qualify `Sound_wav*` in create paths if implementation only reads it, and `struct Player*` in `sound_create_sticky` (definition only reads `player->pos`, `sound.c:736`), and mark `sound_reload` warn-unused-result — catches accidental mutation/ignored failure at compile time.
6. Group weather state/API or add `sound_weather_stop_all()` so map/weather transitions cannot leave one of rain/snow/dust running; verify current callers always pair start/stop first.

## Cross-file checks
- `sound.c` definition lines via grep (222,241-441,734-744,806,856,971,981,1042): all prototypes match except `sound_update()`/`sound_init()` defined with `()` vs header `(void)` — header is correct; definition-side obsolescent form, not a header bug. `sound_enabled` defined 1/0 by `USE_SOUND` (56-59); no-sound stubs exist (internal `#ifdef`s), so unconditional declarations at 122-142 link in both modes.
- `sound.c:636,983` NULL guards, `689-692,752-764,879-880` `SOUND_SCALE` application, `973` reload disabled-return — used for F2/S2/S4.
- Call sites sampled: `grenade.c:352-370,364`, `hud.c:3561-5791`, `network.c:254-1548`, `player.c:1188-2953`, `sky.c:150`, `smoke_ext_turrets.c:184-202`, `skins.c:386`, `map.c:619,651`, `main.c:2291` — literal paths (F1), coordinate forms (S8/S5), sticky pairs (S3), min/max ranges (S8).
- Includers list (15 files incl. `weapon.h:25`,`skins.h:6`) and `player.h:21-27` guard/includes — S7.
- `USE_SOUND` occurrences across tree (32 hits) — S1, stub design.

## Coverage statement
Read every line 1-144 of `src/sound.h` from numbered output. Cross-file evidence is grep excerpts only (capped per pattern); all 51 extern declarations at 57-120 have exactly one `struct Sound_wav` definition in a `.c` file (grep-verified), and `sound_create_sticky` range validation was verified at `sound.c:735`. Build/CMake OpenAL linkage and `player.h` beyond its include lines were NOT read, so S1 linkage, S4 reload-NULL/runtime-float behaviour, S5 intended coordinate convention, and `sound_reload` return semantics remain unverified.

## Verification pass 1
- Source lines re-read: 144; findings checked: 10 (F1-F4, S1-S6); corrections: (1) extern count ~55 -> 51 declarations/54 objects in header role and S6; (2) coverage-table finding IDs fixed per block; (3) F3 downgraded to S7 (coupling/style, not a confirmed bug) with player.h include order and cycle scenario corrected; (4) F4 downgraded to S8 (missing documentation, not a confirmed bug) with min/max range phrasing fixed and undocumented `sound_reload` return added; (5) F2 expanded to `sound_init` void and unverified `(0=fail)` semantics removed; (6) S3 severity Medium->Low, OOB claim disproven by `sound.c:735` validation, call-site list completed; (7) S2 grep claim corrected to truthiness checks; (8) S5 evidence added sticky raw coords `sound.c:736` and `grenade.c:366`; (9) suggestions fixed (`sky.c:149-150`, const `struct Player*`); (10) cross-file/coverage updated: all 51 externs have exactly one definition, sticky validation verified.
- False positives removed/downgraded: F3->S7, F4->S8 (facts true, misclassified as confirmed bugs); S3 severity downgraded.
- Missed findings added: none (no new IDs; F2 expansion to `sound_init` counted as correction 5). Coverage fixes: finding-ID column for blocks 21-39, 40-44, 45-55, 56-120, 121-130, 131-144; ranges already tiled 1-144 contiguously.
- Remaining unverified: S1 Apple/OpenAL linkage (build files not read); S4 `sound_reload` NULL-wav and runtime NaN/Inf/vol/dt behaviour; S5 intended world-coordinate convention; `sound_reload` return semantics.
