# Audit: src/common.h
- Lines/bytes: 210 lines, 7345 bytes.
- Role: Central portability/compatibility header included across the game. It selects desktop GLEW vs. OpenGL ES headers, installs GL compatibility and colour-tracking macros, pulls in GLFW/SDL and OS headers/defines, and declares shared math/colour macros, chat/session-log globals, screen/chat constants, `ms_rand`, and the fatal allocation-check macro.
- Overall risk verdict: **Medium.** No memory-owning code lives here, but several macros are load-bearing in gameplay/network/render paths and have confirmed semantic traps: `angle3D` can produce NaN from rounding, `chebyshev` masks NaN as "in range", `rgb()` was not given the unsigned/masking fix `rgba()` got, and the generic math macros re-evaluate arguments (verified at real call sites). The ES-without-SDL build path (stubs header exists but declares no GL functions) and alpha-dropping `rgb2bgr` need build/runtime verification; `angle3D`/`chebyshev` NaN cases are Low because their sole call sites narrow the trigger (F1/F2).

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-19 | License banner | GPL header comment | OK |
| 20-24 | Include guard, `<stdint.h>` | `COMMON_H` guard; fixed-width types for `ms_seed` | OK; no `extern "C"` guard (S6) |
| 25-53 | GL backend selection | Non-ES: `GLEW_STATIC` + `<GL/glew.h>`. ES+SDL: iOS `OpenGLES/ES1+ES2` or Khronos `GLES/gl.h`+`GLES2/gl2.h`; shims `glOrtho`→`glOrthof`, `glReadBuffer`→no-op, includes `gles_immediate_stubs.h`, `glDepthRange`/`glClearDepth`→`f` variants | S1, S4 |
| 54-57 | `GLX_PROGRAMMABLE` | Auto-defined for ES or `OPENGL_CORE` | OK |
| 58-69 | Colour tracking | Declares `glx_set_color4f`; `#undef`s and redefines `glColor4f/3f/3ub/4ub` to route through it, ub variants dividing by 255.0F | F6, S6 |
| 70-73 | GLFW include | `<GLFW/glfw3.h>` under `USE_GLFW` | S1, S6 (both-backends/order) |
| 74-87 | SDL include | `TargetConditionals.h` on Apple; `SDL_MAIN_HANDLED` except iOS; `<SDL2/SDL.h>` | Mostly OK, intent documented; S6 |
| 88-110 | OS detection | `OS_WINDOWS`+`sys/stat.h`/`direct.h`; `OS_LINUX`+`sys/sysinfo.h`; `OS_APPLE`/`OS_IOS`; `OS_HAIKU` | S5 (Android ⇒ `OS_LINUX`) |
| 111-122 | `ks_mkdir` | `static inline` wrapper: `_mkdir` ignoring mode on Windows, `mkdir(path,mode)` elsewhere | OK for shown callers; NULL path unguarded (S7 note) |
| 123-140 | Math macros | `min`/`max` (guarded), `absf`, `distance2D/3D` (squared), `chebyshev`, `angle3D`, `len2D/3D` | F1, F2, F4, F7 |
| 141-151 | Colour pack/extract | `rgba` (unsigned+masked), `rgb`, `rgb2bgr`, `red/green/blue/alpha` extractors | F3, S2 |
| 152-158 | Constants | `PI`/`DOUBLEPI`/`HALFPI` (float), `EPSILON 0.005F`, `MOUSE_SENSITIVITY` | OK; see Suggestions |
| 159-180 | Chat declarations | `CHAT_*_INPUT` 0-2, `chat_input_mode`, `last_cy`, `fps`, `chat[3][128][256]` + colour/timer arrays (98,304 B chat text), popup globals, `chat_add/clear/showpopup`, `reason_disconnect` | S7 (channel bounds/type inconsistency) |
| 181-192 | Session log | `SESSION_LOG_MAX 4096`, `session_log_raw[4096][256]` (1,048,576 B) + colours (16,384 B), `session_log_count`, `session_log_version` | OK-ish; S7 |
| 193-199 | Screens, RNG | `SCREEN_NONE/TEAM_SELECT/GUN_SELECT`; `extern uint32_t ms_seed; int ms_rand(void);` | OK; range undocumented (Suggestions) |
| 200-210 | `<stdlib.h>`, `log.h`, `CHECK_ALLOCATION_ERROR`, `#endif` | Fatal-exit macro using `log_fatal` + `exit(1)` | F5 |

## Confirmed bugs
### [F1] `angle3D` feeds unclamped dot product to `acos` — Severity: Low; Category: math/NaN
- Location: line 138. Evidence: `#define angle3D(x1, y1, z1, x2, y2, z2) acos((x1) * (x2) + (y1) * (y2) + (z1) * (z2)) // vectors should be normalized`
- Why wrong: Even perfectly normalized float vectors can give a dot product of 1.0000001 or -1.0000001 after rounding; `acos` outside [-1,1] returns NaN. The comment states the precondition but nothing enforces/clamps it, and normalization itself is the usual source of the overshoot.
- Trigger/specific case: Cross-file use at `network.c:2718-2719` compares last-sent orientation vs. current orientation with `angle3D(...)` (threshold comparison follows). Near-identical orientations → dot slightly >1 → NaN → `NaN > threshold` is false (benign, no update needed). Near-opposite orientations → dot slightly <-1 → NaN → comparison false although a large orientation change occurred.
- In-game/runtime effect: Orientation update silently skipped in the opposite-facing case until the vectors move far enough that the dot re-enters [-1,1]; remote players can see a stale facing. Any other/future caller doing arithmetic on the result propagates NaN into positions. Hence Low: requires near-exact opposite orientations and self-heals once the vectors move.
- Suggested fix: Clamp inside the macro (single-evaluation helper preferred): `static inline double angle3d_clamped(double d){ return acos(d < -1.0 ? -1.0 : (d > 1.0 ? 1.0 : d)); }` and define `angle3D(...)` in terms of it, or replace with a typed `static inline float` function taking six floats.

### [F2] `chebyshev`/`max`/`absf` mask NaN as 0 — range check fails open — Severity: Low; Category: gameplay validation/NaN
- Location: lines 124-137. Evidence: `#define absf(a) (((a) > 0) ? (a) : -(a))`, `#define max(a, b) ((a) > (b) ? (a) : (b))`, `#define chebyshev(dx, dy, dz) max(absf(dx), max(absf(dy), absf(dz)))`
- Why wrong: `absf(NaN)` = `-NaN`; `max(NaN, 0)` evaluates `NaN > 0` → false → returns 0. So `chebyshev(NaN, 0, 0) == 0`. A NaN axis is treated as zero distance instead of maximal/invalid. (Contrast `distance3D`, whose NaN result fails `<` comparisons closed.)
- Trigger/specific case: Sole call site found, `main.c:1350`: `chebyshev(pos[0] - pick_ox, pos[1] - pick_oy, pos[2] - pick_oz) < 3.0F` gates a block edit for non-local players. Correction: `pos` is `int*` (`main.c:1332`, local pick result, not packet-derived) so it cannot be NaN; only `pick_o*` (from `camera_x/y/z`, `main.c:1333`) can. Trigger therefore needs a NaN camera while the pick still returns a non-NULL cell; then the `< 3.0F` test passes.
- In-game/runtime effect: Range validation bypassed for the integer picked cell if the camera is NaN. Downstream code acts on that integer `pos`, not on NaN coordinates, so impact is a possibly out-of-range edit during an already-corrupt camera state — hence Low, not Medium.
- Suggested fix: Make it a function with explicit NaN handling, e.g. `static inline float chebyshev3(float dx,float dy,float dz){ float m=fmaxf(fabsf(dx),fmaxf(fabsf(dy),fabsf(dz))); return m; }` — `fmaxf` also discards NaN, so additionally reject non-finite input at the call site (`isfinite(pos[0]) && ...`) or return `INFINITY` if any component is NaN.

### [F3] `rgb()` not masked/unsigned, unlike `rgba()` — channel bleed and signed-shift UB — Severity: Low; Category: colour packing/UB
- Location: lines 142-147. Evidence: comment says packing must go through unsigned because opaque alpha "is undefined when left-shifting a signed int", and `rgba` masks `& 0xFFU`; but `#define rgb(r, g, b) (((b) << 16) | ((g) << 8) | (r))` does neither.
- Why wrong: Out-of-range components bleed into neighbouring channels: `rgb(256,0,0)` = 256 → red 0, green 1; `rgb(0,0,256)` sets alpha byte to 1. `rgb(0,0,b)` with `b >= 32768` overflows signed `int` shift (UB); negative components left-shifted are UB outright. Result type is signed `int`, while consumers (`chat_add`, `chat_color`) use `unsigned int`.
- Trigger/specific case: 57 `rgb(` hits in tree; most are literals (safe), but computed ones exist, e.g. `hud.c:388: return rgb(r, g, b);` and `hud.c:3866: rgb((int)(fog_color[0] * 255.0F + 0.5F), ...)` — fog colour >1.0 or negative (config/shader-driven) bleeds channels instead of clamping/wrapping.
- In-game/runtime effect: Wrong chat/HUD/fog colours; in the extreme, UB the optimiser may exploit. No crash expected at realistic magnitudes, hence Low.
- Suggested fix: Mirror `rgba`: `#define rgb(r,g,b) ((((unsigned int)(b) & 0xFFU) << 16) | (((unsigned int)(g) & 0xFFU) << 8) | ((unsigned int)(r) & 0xFFU))`. Note this wraps rather than clamps; clamp at computed call sites if saturation is intended.

### [F4] Generic math macros re-evaluate arguments (verified at real call sites) — Severity: Low; Category: macro semantics/performance
- Location: lines 124-140 (`min`, `max`, `absf`, `distance2D/3D`, `chebyshev`, `len2D/3D`).
- Why wrong: Each parameter appears 2+ times in the expansion; nested use multiplies evaluations (`chebyshev` expands `max`/`absf` inside `max`, so `dy`/`dz` expressions are evaluated many times). Side-effecting or expensive arguments run repeatedly; `min`/`max` also do the usual signed/unsigned conversion trap (`min(-1, 1U)` compares as unsigned).
- Trigger/specific case: Confirmed non-trivial arguments in tree: `chunk.c:178: min(max(window_cpucores() - 1, 1), CHUNK_WORKERS_MAX)` (function called repeatedly), `config.c:580/591/607-616: max(50, min(100, atoi(value)))` etc. (`atoi` re-run per comparison/branch). `distance3D`/`len3D` callers pass field accesses (`players[k].pos.x`, `hud.c:4742`) — pure, so only wasted loads today; any future `distance3D(f(), ...)` or `min(i++, n)` silently misbehaves.
- In-game/runtime effect: Minor hot-path waste (chunk/config/HUD paths); latent correctness trap for the next editor.
- Suggested fix: Replace with typed `static inline` functions (`mini/minf/maxi/maxf`, `len3df`, `dist3d_sq`, …) or statement-expression/`typeof` single-evaluation macros where GNU C is acceptable. Keep macro names as wrappers during migration.

### [F5] `CHECK_ALLOCATION_ERROR` has no `do{}while(0)` — dangling-else trap — Severity: Low; Category: macro semantics
- Location: lines 204-208. Evidence: `#define CHECK_ALLOCATION_ERROR(ret) if(!ret) { log_fatal(...); exit(1); }`
- Why wrong: Used as `if (cond) CHECK_ALLOCATION_ERROR(p); else recover();` the `else` binds to the inner `if(!ret)`, so `recover()` runs when `cond && p != NULL` and never when `!cond` — inverted logic with no warning at default levels. All 40 call sites in the tree (checked exhaustively) use it as a bare statement without semicolon (e.g. `font.c:100`, `list.c:82`, `channel.c:169` passing a `bool`), so the trap is latent, not currently triggered in the sample.
- Trigger/specific case: First future conditional use with an `else`. Also `ret` is unparenthesised in `if(!ret)`, so a compound argument would bind wrongly (all current arguments are simple lvalues). Also note `exit(1)` skips SDL/GL/network teardown and any atexit-less cleanup; acceptable for OOM fatal, but it also bypasses flushing anything not registered with `atexit`.
- In-game/runtime effect: None today; potential wrong-branch bug later. `__func__`/`__LINE__` correctly expand at the call site.
- Suggested fix: `#define CHECK_ALLOCATION_ERROR(ret) do { if(!(ret)) { log_fatal(...); exit(1); } } while(0)` and add semicolons at call sites (40 call sites, mechanical).

### [F6] `glColor3ub/4ub` shims drop GLubyte wrap/clamp semantics; tracked colour stored unclamped — Severity: Low; Category: GL state/colour
- Location: lines 66-69. Evidence: `#define glColor3ub(r, g, b) glx_set_color4f((r) / 255.0F, (g) / 255.0F, (b) / 255.0F, 1.0F)` (and 4ub likewise); definition snippet `glx.c:306-309` stores `r/g/b` into `gles_current_color[]` as-is.
- Why wrong: Real `glColor3ub(GLubyte,...)` wraps modulo 256 via parameter conversion and GL clamps the resulting float to [0,1]. The macro accepts any `int`: 300 → 1.176, -10 → -0.039, and the tracked colour (used for batching/shaders per lines 59-60) retains the out-of-range value even where desktop GL would clamp its copy — tracked vs. real state diverge.
- Trigger/specific case: 115 `glColor[34]ub` hits; sampled ones pass literals, `color.r/g/b`, or config values that are clamped at parse time (`config.c:607-609` clamps chat-mention RGB to 0-255). Checked computed case `hud.c:287-288`: `flash` is `unsigned char` 0/0xFF, so it is safe; no out-of-range caller verified.
- In-game/runtime effect: Over-bright/negative colours in batched geometry if any caller exceeds 0-255; subtle mismatch between immediate-mode and batched rendering.
- Suggested fix: Clamp in `glx_set_color4f` (single choke point, also fixes `glColor4f` inputs >1) or mask in the ub macros: `((r) & 0xFF) / 255.0F` to preserve wrap semantics. Decide which semantic callers expect; clamp is safer visually.

### [F7] Math macros use `acos`/`sqrt` but header never includes `<math.h>` — Severity: Low; Category: portability/header self-containment
- Location: lines 138-140 (`angle3D` -> `acos`, `len2D/len3D` -> `sqrt`); no `<math.h>` anywhere in lines 1-210, unlike `<stdlib.h>`/`log.h` included at 201-202 for `CHECK_ALLOCATION_ERROR`.
- Why wrong: The header is not self-contained for its own macros. A TU that includes `common.h` and uses `len3D`/`angle3D` without including `<math.h>` first gets an implicit-function-declaration error (C99+/modern compilers) or, in old C modes, an assumed `int` return truncating the result.
- Trigger/specific case: No current caller triggers it — verified `angle3D`/`len*` users include `<math.h>` before `common.h` (e.g. `network.c:22` before `:32`, `bloodmarks.c:20` before `:23`, `model.c:23` before `:26`) or before the header that pulls it in (`cameracontroller.c:21`, `grenade.c:21`). First new TU that relies on `common.h` alone breaks.
- In-game/runtime effect: None today; build break / latent truncation for the next file.
- Suggested fix: Add `#include <math.h>` near the top (after `<stdint.h>`, before the math macros), accepting the usual `min/max`-macro interaction check since `min/max` are defined at 124-129 after it.

## Suspected issues / needs runtime test
### [S1] Suspected: `OPENGL_ES` without `USE_SDL` includes no GL headers at all — Severity: Medium (build); Category: portability/build
- Location: lines 26-53, 71-73. Evidence: ES branch only includes GL headers inside `#ifdef USE_SDL` (line 30); the shims (47-52) and `#include "gles_immediate_stubs.h"` (49) are outside it. With `OPENGL_ES`+`USE_GLFW` (a plausible ES-via-GLFW build), no ES header is included, `glOrthof/glDepthRangef` are undeclared at use, and GLFW (line 72, included after the shims) pulls desktop GL headers unless `GLFW_INCLUDE_NONE`/ES macros are set elsewhere.
- Cross-check result (corrected): `src/gles_immediate_stubs.h` EXISTS (30 lines) but contains only extra constants (`GL_QUADS` etc.) and `extern int gles_version` — no GL includes and no function declarations, so it does not rescue an ES-without-SDL build. `src/CMakeLists.txt` makes the combination structurally selectable: `ENABLE_GLFW` (397-401) and `ENABLE_SDL` (403-420) are independent options and the `ENABLE_OPENGLES` branch (539-542) defines `OPENGL_ES`; option defaults/shipped combination unverified, hence Medium not High.
- How to test: Compile one TU with `-DOPENGL_ES` (no SDL) and with `-DOPENGL_ES -DUSE_GLFW` and check for missing-header/undeclared-identifier errors.

### [S2] Suspected: `rgb2bgr` silently drops alpha; one caller compensates, map accessors don't — Severity: Medium; Category: colour/voxel data
- Location: line 147. Evidence: `#define rgb2bgr(col) rgb(blue(col), green(col), red(col))` — alpha byte always 0, and `col` is evaluated three times.
- Cross-check: `chunk.c:560` writes `rgb2bgr(blk->color) | 0xFF000000` (explicitly restoring opaque alpha), but `map.c:864` returns bare `rgb2bgr(...)` from `map_get_nolock` and `map.c:907` stores bare `rgb2bgr(color)` via `libvxl_map_set`. If any consumer treats alpha 0 as empty/air (the chunk.c compensation suggests alpha matters), map colours read back as transparent/empty.
- How to test: Check `libvxl` colour contract and `map_get` callers for alpha tests; round-trip a solid block colour through `map_set`/`map_get` and compare alpha.

### [S4] Suspected: ES1+ES2 headers co-included; `glOrtho`→`glOrthof` is ES1-only — Severity: Low; Category: portability/GL
- Location: lines 34-44, 47. Evidence: iOS includes both `OpenGLES/ES1/gl.h` and `ES2/gl.h`; other ES includes `GLES/gl.h` and `GLES2/gl2.h`; `glOrtho` maps to `glOrthof` (ES1 function).
- Why suspected: Dual-header inclusion relies on identical typedef/macro redefinitions being accepted (true for Khronos headers in practice, less certain across iOS SDK versions). If an ES2-only context is created, any `glOrtho` call would link/call an ES1 entry point. Mitigating: grep found **zero** `glOrtho(` call sites outside this header, so the shim is currently dead.
- How to test: Build the iOS target with `-Werror` on current SDK; grep the full tree (including platform dirs outside `src/`) for `glOrtho`.

### [S5] Suspected: Android is classified `OS_LINUX` — Severity: Low; Category: portability
- Location: lines 95-98. Evidence: `#ifdef __linux__` → `#define OS_LINUX` + `<sys/sysinfo.h>`; Android toolchains define `__linux__` too, and there is no `OS_ANDROID`.
- Cross-check: Other files special-case Android separately (`chunk.c:47` `__linux__ && !__ANDROID__`, `file.c:38`, `main.c:23-27`), but the OS-string case is already mitigated: `network.c:1722-1735` reports `"KyroSpades (Android)"` under `OPENGL_ES`+`USE_TOUCH` before the `OS_LINUX` branch, so a normal Android build does not send "Linux". Only 4 `OS_LINUX` uses exist outside this header: that string, `window.c:93` (`<unistd.h>`, fine on Android), `window.c:253` (Wayland/GLFW), and `window.c:1780` (`get_nprocs()`, with a `USE_TOUCH` `sysconf` alternative at 1781-1783).
- How to test: Verify the Android build defines `OPENGL_ES`+`USE_TOUCH` (OS string and `sysconf` path) and that `window.c:253`'s GLFW/Wayland branch is not compiled/linked in the SDL Android build.

### [S6] Suspected: Macro namespace pollution / include-order fragility — Severity: Low; Category: portability
- Location: lines 47-52, 62-69, 124-151, 201-202. Evidence: function-like macros named `min`, `max`, `red`, `green`, `blue`, `alpha`, `rgb`, `glColor*`, `glOrtho`, `glReadBuffer`, `glDepthRange`, `glClearDepth` remain defined for the rest of every TU; `<stdlib.h>` and `"log.h"` are included *after* them (lines 201-202), so any same-named declaration inside those headers would be mangled. Taking `&glColor4f`, declaring a function/variable-call named `red(...)`/`alpha(...)`, or including another GL header after `common.h` breaks. `GLEW_STATIC` (line 27) is forced even if the build links shared GLEW (Windows dllimport mismatch). `SDL_MAIN_HANDLED` (line 84) only works if `SDL.h` wasn't already included earlier in the TU. No `extern "C"` guards — currently harmless: no `.cpp/.cxx/.cc/.hpp` files exist under `src/` (182 files, all `.c/.h/.md/.txt`).
- How to test: Compile a TU that includes `common.h` then `<math.h>`/a second GL header; check the Windows build's GLEW linkage mode; confirm no TU includes SDL before `common.h`.

### [S7] Suspected: Chat channel/session-log index contract undocumented and unchecked at entry — Severity: Low; Category: memory safety (contract)
- Location: lines 160-192. Evidence: `chat[3][128][256]` etc. with `void chat_add(int channel, ...); void chat_clear(int channel);` — no channel constants (the `CHAT_*_INPUT` 0-2 macros are input modes, easily confused with channels) and no documented precondition. `chat_popup_color`/`chat_showpopup` use signed `int` while `chat_color`/`chat_add` use `unsigned int`, so an `rgba()` value with opaque alpha converts to a negative `int` in the popup path (extraction macros still work, comparisons would not).
- Cross-check: `chat_clear` definition snippet `main.c:316-319` begins immediately with `memset(chat[channel][1], 0, ... * 127)` — no bounds check visible before first use of `channel`; `chat_add`/`chat_push_one` (`main.c:234-314`) likewise index `chat[channel]` with no bounds check anywhere (only `channel == 0` tests) — but all 54 `chat_add/chat_clear` hits including definitions pass literal channels 0/1/2, so no current caller reaches OOB; latent contract only, hence Low. `msg` NULL is also unchecked (`strlen(msg)` at `main.c:251`, `strncpy` in `chat_showpopup`). Session-log writer caps count (`main.c:263-268`), but `session_log_count` is a signed `int` read as a loop bound over `session_log_raw[k]` (`chatlog.c:1080`); a negative count is in fact safe at readers (`chatlog.c:1071` `> 0` guard; the `k < session_log_count` loop at 1080 does not run), and writers cap at `SESSION_LOG_MAX` (`main.c:263-268, 299-304`).
- How to test: Add a bounds/NULL guard or assert at entry; ASan-confirm `chat_clear(3)` OOB only if hardening the contract (no non-literal caller exists today). Also `ks_mkdir(NULL, ...)` (lines 118/121) similarly relies on caller contract — sampled callers (`demo.c:129`, `main.c:2393`) pass real buffers and ignore the return value, so directory-creation failure is silent there.

## Gameplay / physics / feel risks
- F1 (orientation-sync NaN) and F2 (NaN range-check bypass) are the gameplay-relevant items; both are fail-silent rather than crashy.
- `distance2D/3D` return **squared** distance despite the name (lines 133-135). Sampled callers know this (`chunk.c:317` names it `distance_sq`; `cameracontroller.c:966` wraps in `sqrt`), and verification resolved the rest: `hud.c:4742-4745` compares/assigns squared vs. squared `nearest_dist`, `hud.c:6071-6072` compares squared vs. a squared threshold, and `map.c:526-527` subtracts two squared distances for sorting (monotonic). No linear-threshold misuse found.
- `len2D/3D` (139-140) square in the argument type: `float` inputs above ~1.8e19 overflow to Inf before `sqrt`; integer inputs overflow signed. World-scale coordinates make this unlikely; direction vectors are fine.
- `PI` as `float` (153) and `EPSILON 0.005F` (156) are coarse but consistent with a float32 voxel game; `MOUSE_SENSITIVITY` (158) is a compile-time constant — feel tuning requires rebuild if settings don't override it (not verified).

## Suggestions (not bugs)
1. Convert math/colour macros to `static inline` typed functions (fixes F1/F2/F4 classes at once). Benefit: single evaluation, type checking, debugger visibility. Risk/effort: medium — many call sites, but signatures can keep the same names.
2. Rename or alias `distance2D/3D` → `distance2D_sq/3D_sq` to prevent threshold-unit mistakes. Benefit: removes a silent gameplay bug class. Effort: 23 hits, mechanical.
3. Document contracts in-header: `ms_rand` range (definition `main.c:104-107` returns 0..32767, seed 0 is not stuck since increment is odd — worth stating), `reason_disconnect` string lifetime, chat channel range 0-2 with named constants distinct from `CHAT_*_INPUT`, `ks_mkdir` return/NULL contract. Effort: minutes; prevents S7-class misuse.
4. Note the ~1.15 MB combined BSS for chat+session log on memory-tight targets. Changing `session_log_count` to unsigned is optional only — the signed type is safely capped/guarded (S7), so do not churn it without checking every comparison. Effort: low.
5. Guard backend selection: `#error`/`#warning` for `OPENGL_ES` with neither SDL nor an ES-capable GLFW setup (S1); do NOT blanket-`#error` both `USE_GLFW`+`USE_SDL` — CMake enables them independently (`CMakeLists.txt:397-420`) and `config.c:1047-1054` already gives SDL precedence, so document/warn on precedence instead. Only define `GLEW_STATIC` when the build requests it. Benefit: S1/S6 become build-time errors instead of silent misconfiguration. Effort: low, may surface existing broken configs.
6. Add `extern "C"` guards for future C++ TUs. Effort: trivial.

## Cross-file checks
Single batched grep pass over `src/` (182 files), capped samples; snippets consulted:
- `glx.c:306-309`, `glx.h:44-52` — `glx_set_color4f` definition/declaration; colour stored unclamped (F6). Desktop branch `glx.c:323-325` calls real `(glColor4f)(r, g, b, a)` (parenthesised to avoid the macro); stored colour remains unclamped.
- `gles_immediate_stubs.h` — exists in `src/` (30 lines): constants + `extern int gles_version` only, no GL includes/declarations (S1). `CMakeLists.txt:346-349, 397-420, 528-543` — backend option combinations (S1, Suggestion 5).
- `main.c:2205-2208, 2241-2243`; `recorder.c:1905-1908` — `glReadBuffer(GL_BACK)` callers, ES no-op intended. `shadow.c:161-162` `glDrawBuffer/glReadBuffer(GL_NONE)` is in the strict OpenGL 3.3 Core path (`shadow.c:2`, stub implementations at 437+), not ES — former S3 removed as false positive. `glOrtho(`: 0 callers found (S4).
- `chunk.c:559-561`, `map.c:863-865, 906-908` — `rgb2bgr` alpha handling (S2). `rgb(`: 57 hits, 14 sampled incl. `hud.c:388, 3866` (F3).
- `main.c:1349-1351` — sole `chebyshev` caller (F2). `network.c:2717-2719` — sole `angle3D` caller (F1). `distance[23]D`: 23 hits, 10 sampled; `len/absf`: 23 hits, 10 sampled (F4, gameplay section).
- `glColor[34]ub`: 115 hits, 12 sampled incl. `hud.c:288, 1311, 1694-1738` (F6); `config.c:607-616` clamping.
- `main.c:234-324, 331-339` — `chat_push_one/chat_add/chat_clear/chat_showpopup`, no channel/NULL check; all callers literal 0/1/2 (S7); `main.c:263-310`, `chatlog.c:1070-1081` — session log writer caps/reader guards (S7).
- `main.c:103-107` — `ms_seed`/`ms_rand` definition (Suggestions).
- `CHECK_ALLOCATION_ERROR`: 40 call sites, all bare-statement without semicolon, simple-lvalue arguments (full list checked) (F5). `log.h:32-33` — `log_fatal` is a macro to `log_log`.
- `network.c:1722-1735`, `window.c:93, 253, 1780-1786` — all 4 `OS_LINUX` uses outside `common.h`; Android mitigations (S5).
- `demo.c:129`, `main.c:2393` — only `ks_mkdir` callers; return values ignored (S7 note).
- `min/max` with function-call arguments: 148 hits, 12 sampled incl. `chunk.c:178`, `config.c:580, 591, 607-616` (F4). No C++ sources including `common.h` (S6).
- Arithmetic verified: chat text 3×128×256 = 98,304 B; session raw 4096×256 = 1,048,576 B; `rgb(256,0,0)` bleeds to green=1; `rgb(0,0,256)` sets alpha=1.

## Coverage statement
Read in full: lines 1-210 of `src/common.h` (210 lines, 7345 bytes), every block. Cross-file verification was one batched, capped grep pass as listed above — large hit sets (`rgb(`, `glColor*ub`, `CHECK_ALLOCATION_ERROR`, `min/max`, `OS_LINUX/__ANDROID__`) were sampled, not exhaustively audited, so caller-side claims are limited to the snippets shown. Could NOT verify: platform header behaviour (iOS/Android/Windows) — no compilation or runtime test was performed; CMake option defaults/shipped combinations and GLEW linkage mode (`CMakeLists.txt` is in `src/` and was spot-checked, defaults not audited); libvxl colour contract (no libvxl files in `src/`). Verified in pass 1: stubs-header contents, `glx_set_color4f` through `glx.c:327`, chat channel handling `main.c:234-324`.

## Verification pass 1
- Source lines re-read: 210; findings checked: 13 (F1-F6, S1-S7); corrections: (1) F1 severity Medium->Low (near-exact-opposite trigger, self-healing); (2) F2 severity Medium->Low and trigger/effect corrected — `pos` is `int*` local pick, only camera `pick_o*` can be NaN, downstream acts on integer cell; (3) F5 call-site count 41->40, all checked, plus unparenthesised `ret` note; (4) F6 `hud.c:288` flash verified safe (`unsigned char` 0/0xFF); (5) S1 stubs header exists (constants only, no GL declarations), CMake backend options are independent/selectable, severity High->Medium; (6) S3 removed (see false positives); (7) S5 Android OS-string/`get_nprocs` mitigations and only 4 `OS_LINUX` uses; (8) S7 severity Medium->Low — all chat callers literal 0/1/2, no bounds check in definitions, NULL `msg` note, negative `session_log_count` shown safe; (9) squared-distance uncertainty resolved — hud/map comparisons are squared-consistent, no misuse; (10) Suggestions 4/5 corrected (unsigned count optional; do not `#error` GLFW+SDL together) and cross-file/coverage statements updated (stubs, CMake in `src/`, glx/chat bodies now inspected).
- False positives removed/downgraded: S3 removed — `shadow.c:161-162` `glReadBuffer(GL_NONE)` is OpenGL 3.3 Core-only (stub impls at `shadow.c:437+`), remaining `GL_BACK` callers intend the ES no-op; severity downgrades F1, F2, S1, S7.
- Missed findings added: F7 (`<math.h>` never included for `acos`/`sqrt` macros, Low).
- Coverage fixes: none to ranges — table verified tiling 1-210 contiguously with matching block names; only finding-ID cells updated (S3 removed, F7 added).
- Remaining unverified: S2 libvxl alpha contract (libvxl not in `src/`); shipped CMake option defaults and GLEW linkage mode; ES-without-SDL and iOS/Android/Windows compilation; fog/accent `rgb()` component ranges and unsampled `glColor*ub` callers.
