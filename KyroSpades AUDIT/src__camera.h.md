# Audit: {"rel":"src/camera.h"}
- Lines/bytes: 120 lines, 5251 bytes. Role: public interface for camera state/mode, FOV/ADS, frustum culling, ray-vs-terrain/player hit tests, terrain picking, free-aim/recoil and per-frame camera update. It is declarations/globals only; all logic lives elsewhere (chiefly `camera.c`). Overall risk: **Medium** — no executable code to crash here, but several contracts (ownership/lifetime, call ordering, units, valid fields) are unstated in ways that demonstrably invite caller bugs; the most serious is the shared-static pick result (F1).

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-19 | License header | GPL notice | OK |
| 20-22 | Include guard | `CAMERA_H` guard | OK; generic name, see Suggestions |
| 23-30 | `enum camera_mode` | Selection/FPS/spectator/bodyview/death | OK; no count/invalid value, S4 |
| 31-35 | FOV constants, `camera_mode` extern | Default 70, max 130; mode global (tag shadowed by variable) | S4, S5 |
| 36-47 | Camera globals | Frustum planes, rotation/crosshair/muzzle angles, position/velocity/size/heights/movement/speed, all writable `extern float` | F4, S3 |
| 48-58 | `struct Camera_HitType` + hit macros | Hit kind/point/distance/block coords/player id+section; NONE/BLOCK/PLAYER as macros | F3, S2 |
| 59-75 | `camera_hit_range`, hit family | Range helper; `hit_fromplayer`/`hit`/`hit_terrain`/`hit_mask` declarations, only terrain documented | F3 |
| 76-80 | `camera_fov_scaled`, `camera_viewmodel_fov` | FOV query/update and viewmodel FOV | F2 |
| 81-91 | ADS state/update, frustum API | ADS progress globals, `camera_ads_update`, extract/point/cube frustum tests | F4, F5 |
| 92-104 | Pick/block-hit/local-eye | `terrain_pick{,Ex,_local}` returning `int*`, `camera_block_hit`, `camera_local_eye` | F1, F3 |
| 105-118 | Render/vector/free-aim/update | Inside-block render, angle-to-vector, free-aim reset/muzzle/recoil, look delta, overflow adjust, apply, update | F5 |
| 119-120 | Guard close | Blank + `#endif` | OK |

## Confirmed bugs
### [F1] `camera_terrain_pick*` returns `int*` with no length, lifetime, null or `mode` contract — Severity: Medium; Category: API/lifetime; Location: lines 92-93, 103
Evidence: `int* camera_terrain_pick(unsigned char mode);` (likewise `pickEx`, `pick_local`); no comment on these three, unlike neighbouring functions. Cross-file: the shared implementation holds `static int ret[6];` (`camera.c:489`), so every call returns the same buffer; it also returns `NULL` on no-hit/invalid ray (`camera.c:494,518,533,582,588`), and `mode==0` fills `[0..2]`=pre-hit cell, `[3..5]`=0 while any nonzero mode fills `[0..2]`=hit cell, `[3..5]`=pre-hit cell (`camera.c:584-602`) — none of this is stated.
Why wrong: callers cannot tell from the header how many ints are valid, what each index means, whether no-hit is `NULL` or a sentinel in-band, what `mode` values 0/1 (the only values seen at call sites) mean, or that the pointer is aliased.
Trigger: store `int* a = camera_terrain_pick_local(1);`, call any pick again (e.g. for a readout), then use `a` — it now holds the second result. Also any caller indexing past the real length, or dereferencing the actual `NULL` no-hit return, is unguarded by the contract.
Effect: wrong block placed/removed/coloured, stale distance readout; potential OOB read, or NULL deref on no-hit if a caller assumes an in-band sentinel.
Suggested fix: return a struct by value or fill a caller buffer: `int camera_terrain_pick_local(enum camera_pick_mode mode, int out[6]);` returning hit/no-hit; document each index. Interim: document "points to shared static `int[6]`, invalidated by next pick call, do not free/store; mode 0=…, 1=…; NULL iff …".

### [F2] `camera_fov_scaled(dt)` is a stateful update disguised as a getter; viewmodel FOV depends on call count/order — Severity: Medium; Category: API/gameplay feel; Location: lines 77-80
Evidence: `float camera_fov_scaled(float dt);` plus comment "FOV for the viewmodel, **from the current camera_fov_scaled() update**" (78-79). Cross-file: `static float current_fov_offset` is smoothed by `dt` (`camera.c:136-138`) and `viewmodel_fov` is a zero-initialised static set only here (`camera.c:106,165`); sole current caller pair is `main.c:1153` then `main.c:1450`.
Why wrong: a `*_scaled(dt)` accessor that advances animation state means calling it twice per frame (world + viewmodel, HUD, screenshot) double-steps the dynamic-FOV offset smoothing (ADS progress itself is advanced separately by `camera_ads_update`), and calling `camera_viewmodel_fov()` before it yields last frame's value — 0 before the first call. Header states neither "call exactly once per frame" nor ordering vs `camera_ads_update`/`camera_update`.
Trigger: a second consumer queries FOV for scope overlay in the same frame.
Effect: dynamic-FOV smoothing consumer-count-dependent, viewmodel/world FOV mismatch (hands not matching sights — the exact thing lines 78-79 aim to prevent).
Suggested fix: split `void camera_fov_update(float dt); float camera_fov(void);` or document once-per-frame + required ordering explicitly.

### [F3] Hit-family contracts inconsistent/unstated: ray normalisation, range/distance units, valid fields, sentinels, null — Severity: Low; Category: API/documentation; Location: lines 49-58, 67-75, 94-98
Evidence: only `camera_hit_terrain` (70-73) and `camera_block_hit` (94-96) state world-unit range / non-unit direction; `camera_hit`, `camera_hit_mask`, `camera_hit_fromplayer` (67-69, 74-75) say nothing, and `hit` vs `hit_mask` difference is never explained ("mask" of what?). Nothing states which `Camera_HitType` fields are valid for NONE vs BLOCK vs PLAYER, what `player_id`/`player_section` hold on a block/no hit, that `exclude_player` accepts a negative sentinel (a caller passes `-1`, `tracer.c:100`), or that `hit` must be non-null.
Why wrong: two callers can reasonably assume opposite normalisation (distance then scaled by ray length) or read stale `xb/yb/zb`/`player_id` from a previous hit reusing the same struct.
Effect: mis-ranged shots/occlusion probes, acting on stale block/player. Cross-file shows `hit→hit_mask→hit_terrain` (`camera.c:383,437`), so behaviour likely is uniform — but that is invisible from the interface.
Suggested fix: one contract comment for the family: direction need not be unit, `range`/`distance` in world units, field-validity table per `type`, `exclude_player<0` = exclude none, `hit` non-null, what the mask variant masks.

### [F4] Frustum API exposes raw planes with no layout/sign/ordering or return-code contract — Severity: Low; Category: API/culling; Location: lines 37, 89-91
Evidence: `extern float frustum[6][4];` (writable by any TU), `unsigned char camera_PointInFrustum(...)` vs `int camera_CubeInFrustum(..., float size, float size_y);`. Cross-file, Cube actually tests `[x-size,x+size] x [y,y+size_y] x [z-size,z+size]` (`camera.c:859`) — x/z centred but y is the bottom, exactly the asymmetry the header omits.
Why wrong: plane order, sign convention, normalisation, whether `size` is half/full extent and `x,y,z` centre or corner, whether Cube returns 0/1 or also a "fully inside" code (the `int` vs `unsigned char` mismatch suggests it might), and that `camera_ExtractFrustum()` must run after projection/modelview are set and before tests, are all unstated.
Effect: inverted/partial culling (geometry popping or never culled), a caller writing `frustum` corrupting culling globally.
Suggested fix: document plane order/sign, centre+half-extent (or whatever is true), return enum `{OUT, PARTIAL, IN}`; make planes `extern const` behind an accessor if feasible.

### [F5] `dt`/angle units and valid ranges unstated for all update/look functions — Severity: Low; Category: API/documentation; Location: lines 77, 82-88, 109, 111, 114-115, 118
Evidence: ADS comment says "over 150 ms" (83) while `camera_ads_update(float dt)` never states dt is seconds; likewise `camera_update`, `camera_freeaim_update_muzzle`, `camera_fov_scaled`, and yaw/pitch units/range for `camera_vector_from_angles`, `camera_freeaim_recoil`, `camera_look_delta`, plus out-pointer nullability (104, 109).
Why wrong: ms-vs-s is a 1000x error; negative/huge/NaN `dt` (tab-out, first frame) and pitch beyond poles have no stated precondition or clamping guarantee.
Effect: ADS snap/never-aim, camera spin/flip after a hitch, where implementation trusts input (verified exception: `camera_fov_scaled` guards non-finite/non-positive `dt` for its blend, `camera.c:137`; other `dt` consumers not verified here).
Suggested fix: header-level note "dt in seconds, clamped internally to [0, X]; angles in radians, pitch clamped to …; out-pointers must be non-null".

## Suspected issues / needs runtime test
### [S2] `player_section` width / no spare `player_id` sentinel — Severity: Low (suspected); Category: type safety; Location: lines 50, 53
Evidence: `char type;` … `unsigned char player_id, player_section;` while parameters are `int player_id/exclude_player`; cross-file `hit->player_id = i; hit->player_section = type;` (`camera.c:459-460`), `type` from `player_intersection_choose` (`camera.c:452`). Verified: `PLAYER_ID_SERVER 255` (`player.h:32`), `PLAYERS_MAX (PLAYER_ID_SERVER+1)` (`player.h:34`), and the hit loop runs `i < PLAYERS_MAX` (`camera.c:444`), so current player ids (max 255) fit `unsigned char` exactly — no truncation there.
Why suspected: 255 is the server slot included in that loop, so the field has no spare value for a none sentinel; and the player-section value range is still unverified — if `type` can exceed 255 it truncates. `char` signedness is implementation-defined (harmless for 0-2). Test: check the section/hitbox enum maximum returned by `player_intersection_choose`; if it can reach 256+, widen `player_section` to `int`/`uint16_t` and use an enum for `type`.

### [S3] Writable global camera state: NaN/ordering poisoning, no ownership — Severity: Low (suspected); Category: state management; Location: lines 35-47, 86-87
Evidence: ~20 mutable `extern float` plus `frustum`; lines 99-104 already warn rendered camera ≠ physics eye due to bob/lag/dip.
Why suspected: any TU can write position/rotation (including NaN from a bad packet/physics step), after which frustum/hit/FOV math silently propagates NaN (comparisons false → typically "visible"/"no hit") with no stated writer/frame-phase ownership. Test: grep writers of `camera_x/rot_*` for validation; inject NaN rotation and observe culling/shooting. Fix direction: documented owner + setters with finite checks on untrusted inputs.

### [S4] Portability: enum tag shadowed, no `extern "C"`, definitions use `()` vs `(void)` — Severity: Low (suspected); Category: portability; Location: lines 24, 35, 89, 116-117
Evidence: `enum camera_mode {…}; extern enum camera_mode camera_mode;` — variable hides the type name (breaks bare `camera_mode x;` in C++, forces `enum` in C). Cross-file definitions are `camera_overflow_adjust()`, `camera_apply()`, `camera_ExtractFrustum()` (`camera.c:303,327,755`) against `(void)` prototypes here; `window.c:84-85` also re-declares two prototypes instead of including this header, so drift would not be caught there.
Test: compile with `-Wstrict-prototypes -Wmissing-prototypes` and as C++ if any C++ TU may include it; align definitions to `(void)`, add `extern "C"` guards if needed, drop the `window.c` duplicates.

### [S5] `CAMERA_DEFAULT_FOV` doubles as the minimum FOV — Severity: Low (suspected); Category: naming/config; Location: lines 32-33
Evidence: only DEFAULT/MAX defined; cross-file `config.c:599` clamps `fmax(fmin(atof(value), CAMERA_MAX_FOV), CAMERA_DEFAULT_FOV)` and `config.c:1141-1142` uses DEFAULT as `.min`.
Why suspected: anyone reading the header expects users may go below default; a future "lower FOV" feature or accessibility option would silently clamp at 70. Test/fix: confirm intent; if intended, add `CAMERA_MIN_FOV 70.0F` and use it in clamps, keeping DEFAULT for initial value.

## Gameplay / physics / feel risks
Cross-references only: F1 (placing/removing the wrong block after a second pick), F2 (ADS/viewmodel zoom mismatch, consumer-count-dependent zoom speed), F3 (range/distance mis-scaling if a caller normalises differently), F5 (dt hitch → ADS/free-aim jump). No physics integration, collision or interpolation code exists in this header itself, so no tunneling/dt-integration verdict is possible here.

## Suggestions (not bugs)
- Rename include guard to a project-specific `KYROSPADES_CAMERA_H` and prefix macros consistently; generic `CAMERA_H` can collide with another header and silently empty this one. Low effort.
- Replace magic `unsigned char mode` and macro hit types with enums (`enum camera_pick_mode`, `enum camera_hittype`), and add `CAMERAMODE_COUNT`; catches invalid values at compile time. Low-medium effort, touches call sites.
- Reorder `Camera_HitType` (`type, player_id, player_section` together) to shrink padding (est. 36→32 bytes) and add a comment that it is not a wire/file format and must not be serialised raw. Low effort; verify no ABI/serialisation dependence first.
- Document coordinate/angle conventions once at top of file (axis directions, yaw/pitch zero and sign, eye vs rendered camera) — several comments (99-114) already assume this knowledge. Low effort, high onboarding value.
- Consider `const`-correct accessors or a `struct CameraState` to replace loose globals (S3) incrementally; benefit is ownership/validation, risk is wide churn — do only alongside other camera work.

## Cross-file checks
One batched grep over `src/` (capped samples, not whole files): definitions of all declared `camera_*` functions in `camera.c` (lines 77-854, confirming each declaration has a definition and exposing the `()` vs `(void)` mismatch, S4); `static int ret[6]` at `camera.c:489` (F1); hit call chain `camera.c:383,437` and `hit->player_id = i` at `camera.c:459` (F3, S2); `players[player_id]` at `camera.c:365,375` guarded by the `player_id < 0 || player_id >= PLAYERS_MAX` early return at `camera.c:359-363` (former S1, removed as disproved); `PLAYER_ID_SERVER`/`PLAYERS_MAX` at `player.h:32,34` (S2); pick NULL/mode fills `camera.c:494,584-602` (F1); FOV state `camera.c:106,136-138,165`, caller pair `main.c:1153,1450` (F2); Cube AABB `camera.c:859` (F4); pick call sites `hud.c:3946`, `main.c:1340`, `pie_menu.c:138`, `player.c:378` using modes 0/1 (F1); `tracer.c:100` passing `exclude=-1` (F3); FOV clamp uses `config.c:599,1141-1142` (S5); global definitions `camera.c:36-53` matching the externs; duplicate prototypes `window.c:84-85` (S4). No other files were read in full.

## Coverage statement
Read all 120 lines (1-120) of `src/camera.h` from numbered output; block table tiles 1-EOF with no gaps. Could NOT verify: bodies in `camera.c` (only grep snippets above, so the player-section range in S2 and internal clamping in most of F5 remain suspected; former S1 was disproved by the guard at `camera.c:359-363` and removed), exhaustiveness of caller behaviour (grep output was capped/sampled), player-section range, build flags/C standard/C++ inclusion, and runtime behaviour. Vendored/derived: header carries a 2017-2020 ByteBit/KyroSpades GPL notice (lines 2-19); audited as integrated project code regardless.

## Verification pass 1
- Source lines re-read: 120; findings checked: 10 (F1-F5, S1-S5); corrections: (1) S1 removed — `camera_hit_fromplayer` guards `player_id` at `camera.c:359-363` before `players[player_id]`; (2) F1 strengthened with proven NULL no-hit return and mode/index fill semantics (`camera.c:494,584-602`), trigger/effect updated from possible to actual NULL; (3) F2 narrowed — double-call double-steps dynamic-FOV offset smoothing, not ADS progress — and added proven static offset (`camera.c:136-138`) plus zero-initialised `viewmodel_fov` returning 0 before first update (`camera.c:106,165`); (4) F4 added proven Cube AABB asymmetry, x/z centred vs y=bottom (`camera.c:859`); (5) F5 noted verified finite/positive-dt guard in `camera_fov_scaled` (`camera.c:137`); (6) S2 narrowed — player-id truncation disproved (`PLAYER_ID_SERVER 255`, `PLAYERS_MAX 256`, `player.h:32,34`), leaving section width/no-sentinel; (7) coverage-table, cross-file and coverage-statement S1 references synced.
- False positives removed/downgraded: S1 removed; S2 partially disproved and narrowed (severity unchanged).
- Missed findings added: none as new IDs (viewmodel-FOV-zero folded into F2, Cube AABB asymmetry into F4).
- Coverage fixes: removed stale S1 tag from lines 59-75 row; tiling itself already contiguous 1-120, no range fixes.
- Remaining unverified: player-section/hitbox value range, dt clamping in `camera_ads_update`/`camera_update`/free-aim, exhaustiveness of pick callers' NULL checks, Cube return-code range, build flags/C standard/C++ inclusion, runtime behaviour.
