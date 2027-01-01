# Audit: src/weapon.h
- Lines/bytes: 50 lines, 1544 bytes. Role: public interface to the local-player weapon system — declares 18 functions (update/shoot/reload state machine, per-gun damage/delay/ammo/sound/casing tables, spread/recoil) and exposes 3 mutable globals. No executable code, types, constants, or macros of its own; all risk is API-contract risk (undocumented ranges, nullability, pointer preconditions, exposed state) whose consequences land in `weapon.c` and callers.
- Overall risk verdict: **Low.** Guard and prototypes are sound and complete vs. definitions; no memory/logic bug can execute from this file. The real defects are silent contracts: out-of-range `gun` yields undocumented fallbacks including `NULL` returns, pointer parameters have unstated non-null/length preconditions, and reload timing state is globally writable.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-19 | Blank line + GPL license banner | Copyright/licence | OK |
| 20-22 | Blank, `#ifndef WEAPON_H` / `#define WEAPON_H` | Include guard | OK; generic name, see Suggestions |
| 23-26 | Blank; includes `player.h`, `sound.h`, `model.h` | Pulls in `bool`, `struct Player`, `struct Sound_wav`, `struct kv6_t` transitively/directly | Works today; over-inclusion + transitive `bool`, S3/Suggestions |
| 27-34 | Blank; `weapon_update/set/reload/reloading/can_reload/reload_abort/shoot` | Local weapon state-machine entry points | Prototypes OK; `can_reload` return semantics undocumented, F2 |
| 35-39 | `weapon_block_damage/get_damage/delay/ammo/ammo_reserved` | Per-gun numeric table lookups by `int gun` (+ `int hit_type`) | Undocumented valid range/fallback, F1, S2 |
| 40-43 | `weapon_casing/recoil_anim/sound/sound_reload` | Per-gun model/sound pointers + recoil animation scale | Nullable borrowed pointers undocumented, F1 |
| 44-45 | `weapon_spread(p,d)`, `weapon_recoil(gun,&h,&v)` | Mutates direction vector / writes recoil out-params | Unstated non-null + `d[3]` precondition, S1 |
| 46-48 | Blank; `extern float weapon_reload_start, weapon_last_shot; extern unsigned char weapon_reload_inprogress;` | Exposes reload/shot timing state | Mutable-global invariant + `float` time, S3 |
| 49-50 | Blank, `#endif` | End guard | OK |

## Confirmed bugs
### [F1] Nullable returns and invalid-`gun` fallbacks are not in the contract — Severity: Low; Category: API contract / null-deref enabler; Location: lines 35-43
- Evidence: `struct kv6_t* weapon_casing(int gun);` `struct Sound_wav* weapon_sound(int gun);` — no comment anywhere in the file stating valid `gun` values, fallback values, nullability, or ownership.
- Why wrong: Verified in implementation: valid guns are only `WEAPON_RIFLE/SMG/SHOTGUN` = 0/1/2 (`network.h:310-312`), and `weapon_sound`/`weapon_sound_reload`/`weapon_casing` return `NULL` on `default:` (`weapon.c:224,233,330`), while valid cases return addresses of shared globals (e.g. `&sound_rifle_shoot`, `&model_semi_casing`, `weapon.c:221,327`) that must not be freed or mutated. Numeric lookups likewise fall through a `switch(gun)` default. A caller reading only this header cannot know any of that.
- Trigger/specific case: any `gun` outside 0-2 reaching e.g. `weapon_casing(p->type)` (`particle.c:506`, note: a particle-type field passed as a gun) or `sound_create_sticky(weapon_sound(players[k].weapon), ...)` (`player.c:1280`) yields `NULL` into code whose null-handling this header gives no reason to write. Network entry points do reject `weapon > WEAPON_SHOTGUN` (`network.c:674,724,1376`), so the reachable path is corrupted/derived state, not a raw packet — hence Low, not higher.
- In-game/runtime effect: potential null deref in casing/sound consumers, or silently wrong damage/ammo/delay instead of a detectable error.
- Suggested fix: document at the declarations, e.g. `/* gun: WEAPON_RIFLE..WEAPON_SHOTGUN; returns borrowed global or NULL for other values; do not free */`, and likewise state numeric fallbacks. Better: type the parameter as an enum so out-of-range values are at least visible at call sites.

### [F2] `weapon_can_reload` name promises a boolean; it returns a count, undocumented — Severity: Low; Category: API contract / logic trap; Location: line 32 (cf. 31)
- Evidence: `int weapon_can_reload(void);` next to `int weapon_reloading(void);`, neither documented.
- Why wrong: Verified usage treats the result as a bullet count: `int bullets = weapon_can_reload(); ... case WEAPON_SHOTGUN: t = 0.5F * bullets;` (`weapon.c:70,74`). Truthiness checks still work if the value is >= 0, but the header does not state that it is a count, nor its sign/range (e.g. if magazine contents ever exceed a shrunken tier clip size, a negative count would make reload time negative in that caller).
- Trigger/specific case: a future caller writing `if (weapon_can_reload() == 1)` / storing it in a `bool`-like flag, or assuming non-negative for timing math.
- In-game/runtime effect: reload timing/ammo miscounts; shotgun reload completing instantly or never, depending on sign.
- Suggested fix: rename or comment: `/* returns number of rounds that can be loaded (>= 0), not a boolean */` and clamp in the implementation; consider `bool` for `weapon_reloading` to match `weapon_set(bool)`.

## Suspected issues / needs runtime test
### [S1] `weapon_spread`/`weapon_recoil` dereference all pointer args with no stated precondition — Severity: Low (suspected); Category: null-deref / buffer-size contract; Location: lines 44-45
- Evidence: `void weapon_spread(struct Player* p, float* d);` `void weapon_recoil(int gun, double* horiz_recoil, double* vert_recoil);`
- Why suspected: implementation unconditionally reads `p->weapon`/`p->input.buttons.rmb` and writes `d[0..2]` (`weapon.c:239-248`), and writes both recoil out-params in every branch including `default:` (`weapon.c:268-279`). Header states neither non-null nor that `d` needs 3 floats. All call sites found pass valid stack storage (`weapon.c:402,501-502`, `player.c:1284`), so no live crash is evidenced.
- How to test: grep/ASan with a deliberate `weapon_spread(NULL, d)` / short `d[2]` in a debug build; confirm crash, then encode the contract.
- Suggested fix: `void weapon_spread(const struct Player* p, float d[static 3]);` (C99 `static` length) plus a non-null comment; same comment for recoil out-params.

### [S2] No stated guarantee that `weapon_delay` is positive, yet callers divide by it — Severity: Low (suspected); Category: div-by-zero contract; Location: line 37
- Evidence: `float weapon_delay(int gun);` with no range comment.
- Why suspected: valid delays are 0.5/0.1/1.0 s (`weapon.c:212-214`, tier table guarded to `gun` 0-2 at `weapon.c:209`), but callers compute `(window_time() - last_shot) / weapon_delay(...)` (`hud.c:3611`) and `... / weapon_delay(p->weapon) * weapon_recoil_anim(...)` (`player.c:715-716`). If the invalid-gun default (not verified — see Coverage) is 0, an out-of-range weapon turns crosshair/recoil math into Inf/NaN rather than a clean fallback.
- How to test: read the `default:` arm of `weapon_delay` in the `weapon.c` audit, or call `weapon_delay(3)`/`weapon_delay(-1)` in a harness and check for 0.
- Suggested fix: document `/* > 0 for WEAPON_RIFLE..WEAPON_SHOTGUN */` and make the default a safe positive value (e.g. rifle delay) if it is currently 0.

### [S3] Exposed mutable timing globals + `float` timestamps — Severity: Low (suspected); Category: state invariant / precision; Location: lines 47-48
- Evidence: `extern float weapon_reload_start, weapon_last_shot; extern unsigned char weapon_reload_inprogress;`
- Why suspected: any TU can write these and desync the state machine that `weapon_reloading()`/`weapon_reload_abort()` also report on — and at least one TU does save/restore all three around a mode switch (`aimtrainer.c:139-141,205-207`), while HUD reads them directly for reload progress (`hud.c:1554`). `unsigned char` instead of `bool` admits values > 1 (still truthy, so benign today). `float` start times compared against `window_time()` lose resolution as session time grows (ulp ~0.008 s at 18 h, ~0.06 s at 6 days), which can quantize the 0.1 s SMG delay / 0.5 s shotgun reload step in very long sessions; whether `window_time()` is seconds-since-init (assumed, not verified) decides if this matters.
- How to test: check `window_time()` epoch/units; run a soak test or fake a large clock offset and watch reload/crosshair timing.
- Suggested fix: hide behind accessors (`weapon_reload_progress()`, `weapon_last_shot_time()`) or at minimum comment who may write them; use `bool` and `double` timestamps for consistency with `weapon_recoil`'s `double` out-params.

## Gameplay / physics / feel risks
No physics code here. Feel-relevant exposure is indirect: spread/recoil/delay are the gun-feel knobs, and their contracts (S1, S2) plus float timing state (S3) are where jank would enter — e.g. NaN crosshair scale from S2 or quantized reload steps from S3. `weapon_spread` also lacks `const` on `p` although the implementation only reads it, so the header does not promise callers their player state is untouched.

## Suggestions (not bugs)
- Include only what's needed: the declarations need `bool` plus forward declarations `struct Player; struct kv6_t; struct Sound_wav;`. Currently `player.h`/`sound.h`/`model.h` drag in network, OpenAL (under `USE_SOUND`), GL/tesselator headers into every includer, and `bool` at line 29 works only transitively (`player.h:24` includes `<stdbool.h>`; `model.h:25` too). Add `<stdbool.h>` directly and forward-declare: faster builds, no include-cycle fragility. Low risk; some includers may secretly rely on the transitive includes, so fix fallout per-file.
- Add `const` where true: `weapon_spread(const struct Player*, ...)`; consider `const struct Sound_wav*`/`const struct kv6_t*` returns if sound/model consumers allow — prevents accidental mutation of shared globals. Medium churn in consumers.
- Group/order declarations (state machine / table lookups / pointers) and move `weapon_casing` next to the sound getters; add one-line contract comments per F1/F2/S1/S2. Zero runtime risk.
- Add `extern "C"` guards if any C++ TU may include this; currently pure C, so this is portability insurance only. Note definitions in `weapon.c` use `()` instead of `(void)` (e.g. `weapon.c:53`) — header is correct; align the .c for pre-C23 prototype checking.
- More specific guard name (e.g. `KYROSPADES_WEAPON_H`) to avoid collision with other `WEAPON_H` headers on the include path. Trivial.

## Cross-file checks
- `weapon.c` (550 lines; signatures/defaults only, not read whole): all 18 header declarations have matching definitions (`weapon.c:53,125,134,161,207,219,228,237,261,301,313,325,334,342,361,370,374,379`); tier-table indexing is guarded `gun >= 0 && gun <= 2` (`weapon.c:163,209,264,303,315`), so no OOB via this API; `NULL` defaults at `weapon.c:224,233,330` ground F1; `weapon.c:70,74` ground F2; `weapon.c:239-248,268-279` ground S1; globals defined `weapon.c:39-40` match lines 47-48 exactly.
- `network.h:310-312`: `WEAPON_RIFLE/SMG/SHOTGUN` = 0/1/2 — the valid `gun` range the header fails to state.
- `network.c:674,724,1376`: packet weapon values > `WEAPON_SHOTGUN` rejected — bounds F1/S2 reachability.
- Call sites sampled: `hud.c:1547,3611,3648,3667,5410`, `player.c:714-716,1280,1284`, `particle.c:506`, `main.c:1302`, `aimtrainer.c:139-141,205-207` — used for S1/S2/S3 reachability.
- `player.h:24`, `model.h:25,44`, `sound.h:41,52`: `bool` provenance and that `struct kv6_t`/`struct Sound_wav` are complete types via the includes.

## Coverage statement
Read all 50 lines of `src/weapon.h` (1-50) with line numbers; block table tiles 1-EOF with no gaps. Cross-file evidence came from one batched grep pass (signatures, call sites, defaults, enum values) — other files were not read whole. Not verified: the `default:` return values of `weapon_delay/ammo/ammo_reserved/block_damage/get_damage/recoil_anim` (hence S2 is suspected, and F1's numeric-fallback wording is generic), bodies of `weapon_reloading/can_reload`, `window_time()` epoch/units (S3), null-handling inside `sound_create*`/particle casing consumer, and whether any C++ TU includes this header.
