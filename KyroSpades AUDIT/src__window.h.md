# Audit: src/window.h
- Lines/bytes: 224 lines, 6258 bytes.
- Role: Platform-window abstraction header shared by the GLFW and SDL backends in `window.c`. It defines internal key/action/touch/mouse enums, touch-finger state, two mutable globals, and prototypes for input, clipboard, cursor, URL/share/APK, window lifecycle, sizing, presentation/polling, time, and CPU count. It contains no executable code, so most risk is in API contracts, enum/array sizing, type safety, and whether each backend supplies every declared symbol.
- Overall risk verdict: **Medium-low.** The previously dangerous fixed-size key array is now correctly sized by `WINDOW_KEY_COUNT` (=80), but the header still exposes that array mutably, accepts unchecked plain `int` keys/modes, and leaves ownership, nullability, lifetime, and several value domains undocumented. One possible non-SDL link-stub gap needs a build check.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-16 | Blank line, licence | GPL/KyroSpades notice | OK |
| 17-22 | Include guard, includes | `WINDOW_H`; includes `common.h` (transitively SDL/GLFW/GL) and `<stddef.h>` for `size_t` | OK; S7, Suggestions |
| 23-26 | `struct window_instance` | Opaque-in-intent handle with public `void* impl` | Suggestion (not truly opaque) |
| 27-32 | Action enum | `WINDOW_PRESS=0`, `RELEASE=1`, `REPEAT=2` (anonymous) | OK; no count/type |
| 33-38 | Touch enum | `TOUCH_DOWN=0`, `MOVE=1`, `UP=2` (anonymous) | OK; no count/type |
| 39-129 | `enum window_keys` | 80 internal keys `UNKNOWN=0`..`TEAM_OVERLAY=79`, then `WINDOW_KEY_COUNT=80`; editing keys and sizing comment at 114-125 | F1, F7 |
| 130-134 | Cursor enum | `WINDOW_CURSOR_DISABLED=0`, `ENABLED=1` (anonymous) | S4 |
| 135-140 | `enum window_buttons` | `LMB=0`, `MMB=1`, `RMB=2` | F6 |
| 141-158 | `struct window_finger` | Backend finger ID (`SDL_FingerID` vs `int`), `down_time`, state ints, start/current float coords | S5, S6 |
| 159-165 | Globals and macro | `extern int window_pressed_keys[WINDOW_KEY_COUNT]`; `extern int window_gl_default_framebuffer`; `WINDOW_NOMOUSELOC -1` | F1, F4, F5 |
| 166-182 | Text/clipboard/key/modifier/cursor/URL prototypes | `window_textinput(_active)`, `window_time`, `window_keyname`, clipboard get/set, `window_key_down`, super/alt/shift, cursor hand, open URL, share file | F1, F2, S1-S4 |
| 183-188 | `window_install_apk` | Documented relative path, 0 on failure, no-op elsewhere | S1, S2 |
| 189-195 | Mouse/swap/init prototypes | `window_mousemode/mouseloc/setmouseloc/swapping/init/fromsettings/apply` | S2, S4, S6 |
| 196-207 | Windowed-size prototypes | Well-documented get/set of non-fullscreen size; setter ignores non-positive values | OK; S2 (out-params) |
| 208-219 | `window_deinit/present/poll/update` | Lifecycle plus unusually clear present-vs-poll input-latency contract | OK; S6 |
| 220-224 | `window_closed/cpucores/title`, `#endif` | Closed query, CPU count, title suffix | F3, F4 title issue is F3b below* |

\*Title is counted as F3 together with the other prototype-type defect only in the table shorthand; in the findings it is separate F3/F4 as labelled there. No lines are omitted.

## Confirmed bugs
### [F1] Unchecked internal-key indexing through a public mutable array — Severity: Medium; Category: memory safety / API contract; Location: lines 160, 176 (enum 40-129)
- Evidence: `extern int window_pressed_keys[WINDOW_KEY_COUNT];` and `int window_key_down(int key);` — plain `int`, not `enum window_keys`, with no documented valid range.
- Why wrong: Cross-file, both backend definitions are a bare index (`window.c:472-473` and `1050-1051`: `return window_pressed_keys[key];`, no check between brace and return), and many callers write the array directly, including with variables (`main.c:2127,2130,2136 window_pressed_keys[key]=...`; `config.c:894 window_pressed_keys[a->internal]=0;`). The header makes the unsafe path the easy path and gives no bounds contract. Sizing itself is now correct: both definitions use `[WINDOW_KEY_COUNT]` (`window.c:461,1036`), so the historical 64-entry overflow described at lines 122-125 is fixed for valid enum values.
- Trigger/specific case: A stale/corrupt binding or config entry, a future key added to a table but not the enum, or any caller passing `WINDOW_KEY_COUNT`, a negative raw keycode, or a platform scancode to `window_key_down`/the array.
- In-game/runtime effect: Out-of-bounds read (phantom/stuck input) or write (adjacent-global corruption; the header comment itself notes this previously could corrupt `button_map` and fire the weapon).
- Suggested fix: `int window_key_down(enum window_keys key);` plus in both backends `if(key<=WINDOW_KEY_UNKNOWN||key>=WINDOW_KEY_COUNT) return 0;` (decide explicitly whether UNKNOWN is queryable). Longer term make the array private with a checked setter; at minimum document `0<=key<WINDOW_KEY_COUNT` and audit direct writers.

### [F2] Clipboard return lifetime and NULL case are unspecified, but the SDL backend invalidates the pointer — Severity: Medium; Category: UAF-prone contract / ignored error; Location: line 174
- Evidence: `const char* window_clipboard(void);` with no ownership/lifetime/NULL comment.
- Why wrong: Cross-file SDL implementation caches and frees on the next call (`window.c:1038-1042`: frees `window_clipboard_cache`, then `SDL_HasClipboardText() ? SDL_GetClipboardText() : NULL`), and `window_deinit` also frees it (`window.c:1366-1367`). So the pointer can be NULL and is invalidated by the next `window_clipboard()` or deinit — neither fact is visible to header consumers (`hud.c:5634`, `chatlog.c:1430`, and the microui callback assignment `hud.c:563`).
- Trigger/specific case: Caller stores the pointer, later clipboard read/deinit occurs, then stored pointer is read; or empty clipboard returns NULL into a `strlen/strcpy`-style consumer.
- In-game/runtime effect: Use-after-free/garbage paste text or null deref when pasting with an empty clipboard.
- Suggested fix: Document at line 174: “May return NULL; borrowed pointer, valid only until next `window_clipboard()`/`window_deinit()`; copy if retaining.” Verify both callers and the microui callback honour it; consider a copy-out API `int window_clipboard_copy(char*,size_t)`.

### [F3] `window_cpucores()` is not a prototype — Severity: Low; Category: portability / type safety; Location: line 221
- Evidence: `int window_cpucores();` — the only parameterless declaration without `(void)` (compare lines 171-220).
- Why wrong: In pre-C23 C, `()` means unspecified parameters, so callers may pass arguments without a diagnostic; the definition at `window.c:1775` repeats the form. It also documents no lower bound on failure, though the one caller found defensively clamps (`chunk.c:178`).
- Trigger/specific case: `window_cpucores(4)` compiles in older C modes; a backend returning 0/-1 surprises a future unclamped caller.
- In-game/runtime effect: No current effect found; latent ABI/type-checking hole in worker-count sizing.
- Suggested fix: `int window_cpucores(void);` in header and definition; document “>=1” or the failure value.

### [F4] `window_title(char*)` rejects const-correctness while callers pass literals and NULL — Severity: Low; Category: const/NULL contract; Location: line 222
- Evidence: `void window_title(char* suffix);` with no comment.
- Why wrong: Callers pass a string literal (`hud.c:6529 window_title("Aim Trainer")`), NULL (`hud.c:6540,7875`), and buffers (`hud.c:6821,6824`). A non-const parameter advertises that the callee may modify the suffix — modifying a literal would be UB — and fails to state NULL is the accepted “clear suffix” value. In C++ inclusion the literal call would not compile at all.
- Trigger/specific case: Future backend edits/truncates `suffix` in place, or a new caller assumes NULL is invalid / non-NULL is required.
- In-game/runtime effect: Potential crash/corruption in title handling; currently contract-by-folklore.
- Suggested fix: `void window_title(const char* suffix); /* NULL clears suffix */` and match both definitions (`window.c:503,1713`).

### [F5] Default-framebuffer global is a public signed `int` for a `GLuint` name — Severity: Low; Category: GL state / type safety; Location: lines 162-163
- Evidence: `extern int window_gl_default_framebuffer;`
- Why wrong: GL framebuffer names are unsigned; every use must cast (`main.c:157,2241`, `recorder.c:1905`: `(GLuint)window_gl_default_framebuffer`), and any TU can assign it (`main.c:676` does, legitimately). A negative assignment becomes a huge framebuffer name at bind time. The comment says “SDL's”, yet the variable is defined unconditionally (`window.c:32 =0`) and used on the desktop path too, so the comment understates its role.
- Trigger/specific case: Sign error or stale value after context recreation; value >INT_MAX is not realistic, so this is robustness, not a likely overflow.
- In-game/runtime effect: Binding a nonexistent FBO → black screen / GL errors, hard to trace because ownership is diffuse.
- Suggested fix: `extern unsigned int ...` (or `GLuint` if GL types are already pulled in via `common.h`), document who may write it and when it is refreshed, and fix the comment to cover non-SDL (=0).

### [F6] Mouse-button enum order does not match `button_map[]` indices — Severity: Low; Category: logic trap / input; Location: lines 136-140
- Evidence: `WINDOW_MOUSE_LMB, WINDOW_MOUSE_MMB, WINDOW_MOUSE_RMB` (=0,1,2), and no `WINDOW_MOUSE_COUNT`.
- Why wrong: The game's `button_map[3]` uses LMB=0, RMB=1, MMB=2 (cross-file: `hud.c:4770 idx = button==LMB?0:1`, `hud.c:4812/4870/4873` assign indices 0/1/2 for LMB/RMB/MMB). Current code maps manually and correctly, and backend translation is explicit (`window.c:224-226,1439-1441`), but the enum invites the natural `button_map[button]` which would swap right- and middle-click. There is also no count sentinel to size/validate button arrays.
- Trigger/specific case: New input code indexes an array by `enum window_buttons`, or validates `button<3` and stores by value.
- In-game/runtime effect: Aim (RMB) and middle-click actions swapped — a feel-breaking input bug that would look like a controls regression.
- Suggested fix: Do not silently reorder (values may be persisted/compared elsewhere); add `WINDOW_MOUSE_COUNT` and a comment “values are NOT button_map indices (RMB/MMB swapped there)”, or provide one shared mapping helper.

### [F7] Stale “keep this last” comment and implicit enum renumbering — Severity: Low; Category: maintainability / persistence risk; Location: lines 114-129
- Evidence: Comment at 122-125 says “Keep this last: window_pressed_keys must cover every internal key”, but `WINDOW_KEY_PIE_MENU` and `WINDOW_KEY_TEAM_OVERLAY` (126-127) follow it, before `WINDOW_KEY_COUNT` (128). All values are implicit.
- Why wrong: The antecedent of “this” is now ambiguous (it presumably meant `WINDOW_KEY_COUNT`, which is no longer adjacent to the comment). Separately, inserting a key mid-enum silently renumbers every later key; the header does not state append-only, even though the editing-keys comment (114-116) shows keys are still being added. Whether renumbering is harmful depends on persistence of internal indices, which the header does not address (see S7).
- Trigger/specific case: Editor inserts a key above the comment believing that is required, or inserts alphabetically mid-list.
- In-game/runtime effect: None today (COUNT is still last, array sized correctly); future binding/demo/config mismatch if indices are stored anywhere.
- Suggested fix: Move the comment directly above `WINDOW_KEY_COUNT`, state “append new keys only above COUNT; never insert/reorder (values may be persisted)”, and consider explicit values for the tail.

## Suspected issues / needs runtime test
### [S1] Possible missing non-SDL stubs for declared functions — Severity: Medium (suspected); Category: link contract; Location: lines 171, 182, 188
- Evidence: `window_textinput_active` is documented “Returns 0 on platforms without a soft keyboard” (168-171) and `window_install_apk` “does nothing on the other platforms” (184-188), implying stubs exist everywhere.
- Why suspected: The anchored-definition search found `window_textinput_active` only at `window.c:859` (SDL section), `window_share_file` only at `window.c:890`, and `window_install_apk` only at `window.c:912`, while the GLFW section does stub `window_textinput`/`window_setmouseloc` (`window.c:217,219`). Callers exist (`hud.c:1293,1295,9278`; `updater.c:1618`). Those callers/definitions may be preprocessor-guarded, or stubs may be formatted so the search missed them — not verified.
- Trigger/test: Build/link the GLFW (non-`USE_SDL`) configuration and run `nm` on the objects for the three symbols; also build SDL desktop (share/APK present but platform-inapplicable).
- Effect if real: Link failure on desktop, or a forced `#ifdef` at every call site defeating the abstraction.
- Suggested fix: Add unconditional stubs (`return 0;` / no-op) in the non-SDL section, matching the documented contract.

### [S2] Nullability of pointer parameters is undocumented throughout — Severity: Low (suspected); Category: null deref contract; Location: lines 173, 175, 181-182, 188, 190, 202
- Evidence: `window_keyname(int,char*,size_t)`, `window_setclipboard(const char*)`, `window_open_url/share_file/install_apk(const char*)`, `window_mouseloc(double*,double*)`, `window_windowed_size(int*,int*)` — no NULL/empty/length-0 rules. Only `window_set_windowed_size` (203-207) and `window_install_apk` (184-188) document edge behaviour.
- Why suspected: Implementations were not read beyond grep lines; out-param functions commonly dereference unconditionally, and `window_keyname` with `length==0` or a too-small buffer may or may not NUL-terminate (callers pass `sizeof` buffers: `hud.c:3781,9465,9607,9709,9812`). `window_open_url` does refuse unsafe URLs (`window.c:1745`), but the header does not state the scheme policy or NULL handling, so callers cannot rely on it.
- Trigger/test: Unit-call each with NULL/empty/`length` 0/1 under ASan on both backends; check `window_keyname` always NUL-terminates when `length>0`.
- Effect if real: Crash on empty clipboard text set, NULL URL from updater, or unterminated key label read by UI.
- Suggested fix: One-line contract per prototype (NULL accepted? always NUL-terminated? truncation?) and defensive checks where cheap.

### [S3] `window_keyname` key domain is ambiguous — Severity: Low (suspected); Category: logic / UI; Location: line 173 vs 176
- Evidence: `void window_keyname(int keycode, ...)` vs `int window_key_down(int key)`.
- Why suspected: “keycode” suggests a raw platform code, “key” an internal `window_keys` value; callers pass binding-table fields (`ck->def`, `a->def`, `m->key`), not `WINDOW_KEY_*` constants, supporting the raw-code reading — but the header never says so. Passing an internal enum would silently produce a wrong/empty label.
- Trigger/test: Compare `window_keyname(WINDOW_KEY_SPACE,...)` with the binding-table value for space on each backend; read the two definitions (`window.c:414,995`) for domain/range handling of negative/huge codes.
- Effect if real: Wrong key names in the rebinding UI, users bind the wrong key.
- Suggested fix: Rename/document: `/* keycode: raw platform code as stored in bindings, NOT enum window_keys */`, ideally a typedef distinguishing the domains.

### [S4] Mode/boolean/value parameters are untyped `int` with no valid range — Severity: Low (suspected); Category: input state; Location: lines 167, 180, 189, 192
- Evidence: `window_textinput(int allow)`, `window_cursor_hand(int on)`, `window_mousemode(int mode)` (despite the cursor enum at 131-134 being anonymous, so it cannot be named as a parameter type), `window_swapping(int value)` with no statement of whether value is boolean, vsync interval, or frame-cap.
- Why suspected: Callers pass `settings.vsync` and `0` (`main.c:1999-2001,2875-2877`) and a comment elsewhere implies `vsync<=1` means no cap, suggesting values >1 are meaningful somewhere; invalid/negative values' behaviour (clamp, ignore, pass to GLFW/SDL swap interval) is invisible here. Likewise any non-zero textinput/cursor value.
- Trigger/test: Set vsync to -1/2/99 in config and observe swap behaviour/frame pacing on both backends; pass `window_mousemode(2)`.
- Effect if real: Cursor stuck visible/hidden in-game, soft keyboard stuck, or uncapped/tearing presentation from a config value.
- Suggested fix: Name the cursor enum (`enum window_cursor_mode`) and use it; document swapping semantics and clamping; document non-zero=true for the booleans.

### [S5] `float` time and finger timestamps lose precision in long sessions — Severity: Low (suspected); Category: timing / touch feel; Location: lines 148, 172
- Evidence: `float window_time(void);` and `float down_time;` in `window_finger`; epoch/monotonicity/wrap are undocumented.
- Why suspected: If time is seconds since start (the usual pattern; not verified), float32 resolution is ~2ms at 4.5h, ~8ms at 18h, ~31ms at 3 days. Tap/long-press/drag thresholds computed as differences of such floats will quantise and eventually misclassify. Coordinate units for `start/cur` (pixels vs normalised) and the meanings of `full/dragged/long_pressed` are likewise undocumented, though only `hud.c:5825` (cast from `void*`) and `window.c` consume the struct.
- Trigger/test: Leave the game running (or stub the clock) past 65536s and test tap vs long-press thresholds; confirm epoch in both `window_time` definitions (`window.c:457,1019`).
- Effect if real: Touch taps intermittently treated as holds (or vice versa) in long mobile sessions.
- Suggested fix: Return `double` seconds or `int64_t` milliseconds; store `down_time` in the same type; document epoch, monotonicity, and finger coordinate space.

### [S6] Lifecycle failure and ordering are unreportable/undocumented — Severity: Low (suspected); Category: ignored errors / state machine; Location: lines 193-195, 208-220
- Evidence: `void window_init(void); void window_fromsettings(void); void window_apply(void); void window_deinit(void);` — no return values, no ordering/double-call rules, and the distinction between `fromsettings` and `apply` is unstated (contrast the excellent present/poll comments at 209-219).
- Why suspected: If window/GL-context creation can fail inside `window_init`, callers can only discover it via `window_closed()` polling, which the header does not instruct. Double-init/double-deinit and poll/present-before-init behaviour are unknown from the header.
- Trigger/test: Force context-creation failure (bad resolution/fullscreen mode via settings) and trace whether the process exits cleanly, loops on a dead window, or crashes in first present; call deinit twice in a test harness.
- Effect if real: Black-screen hang or crash on unsupported display modes instead of a clean error.
- Suggested fix: Document lifecycle order and idempotence; consider `int window_init(void)` or a documented fatal-exit guarantee.

### [S7] Transitive SDL dependency, layout divergence, and persistence of enum values — Severity: Low (suspected); Category: portability/ABI; Location: lines 21, 40-129, 142-147
- Evidence: Header includes only `common.h` yet uses `SDL_FingerID` under `USE_SDL` (143-144); `window_finger.finger` is `SDL_FingerID` (64-bit in SDL2) vs `int` otherwise. No `extern "C"` guards.
- Why suspected: Cross-file, `common.h:75-86` does include `<SDL2/SDL.h>` under `USE_SDL`, so it compiles today, but the dependency is invisible and breaks if `common.h` is slimmed or include order changes. Struct layout differs by backend — safe only if every TU (notably `hud.c:5825`, which casts `void*` to `window_finger*`) is compiled with identical flags. Similarly, whether `window_keys` values are persisted (config/demos/replays) was not verified; if they are, F7's renumbering risk is real. Inclusion from C++/Objective-C++ would also mangle every prototype.
- Trigger/test: Compile a TU including only `window.h` with/without `USE_SDL`; grep config/demo serialisation for internal-key indices; try including from a `.cpp`.
- Effect if real: Build breakage, finger-state corruption across mismatched objects, or broken saved bindings after adding a key.
- Suggested fix: Include SDL explicitly under `USE_SDL` (or use a fixed `int64_t` finger ID), add `extern "C"` guards, and state the append-only rule (F7).

## Gameplay / physics / feel risks
No physics in this header. Input-feel risks are F1 (stuck/phantom keys, weapon-firing corruption class), F6 (RMB/MMB swap trap affecting aim), S4 (cursor/text-input/vsync mode ambiguity), and S5 (touch tap/long-press timing quantisation). Positively, the present/poll split is documented with its input-latency rationale (209-219), and the windowed-size contract (196-207) correctly prevents persisting fullscreen resolution as the window size. `WINDOW_KEY_UNKNOWN=0` being a writable/queryable slot (line 41) is part of F1: unmapped keys landing in slot 0 could make `window_key_down(WINDOW_KEY_UNKNOWN)` read as held.

## Suggestions (not bugs)
- Make `window_instance` truly opaque (forward-declare only; define in `window.c`): all found uses are pointers (`hud.h:90`, `main.h:26-31`, `window.c:514,1128`), so this is low-risk and stops `impl` tampering.
- Name the anonymous enums (action, touch, cursor) and add `*_COUNT` sentinels, enabling typed parameters and range checks; benefit is compile-time catching of action/button confusion, effort is mechanical.
- Remove or document `WINDOW_NOMOUSELOC` (line 165): grep found no user outside this header, and `window_mouseloc` never states when -1 is returned; a legitimate -1 coordinate would be indistinguishable from “no location”. If kept, parenthesise/document which component(s) carry it.
- Add `_Static_assert(WINDOW_KEY_COUNT==80, ...)`-style tripwire or a config-table size assert so adding a key forces reviewing binding tables; cheap, catches the F1/F7 class at build time.
- Reduce include coupling: `common.h` pulls GL/SDL/GLFW into every consumer of this header; forward-declaring what is needed would cut rebuild times, at the cost of touching many TUs — do opportunistically, not as a big bang.
- Document `window_super/alt/shift_down` vs `WINDOW_KEY_SHIFT` (lines 92, 177-179): two sources of modifier truth can desync (e.g. focus loss); state which is authoritative and whether focus loss clears `window_pressed_keys`.

## Cross-file checks
- `src/window.c:461,1036` both `window_pressed_keys[WINDOW_KEY_COUNT]` definitions; `472-473,1050-1051` unchecked `window_key_down`; `32` framebuffer definition, `1298-1402` updates; `217,219` GLFW stubs vs `852-859,890,912` SDL-only textinput-active/share/install (S1); `414,995` keyname, `457,1019` time, `463-467,1038-1045` clipboard (F2), `503,1713` title, `1743-1759` open-url refusal, `1775` cpucores — definition inventory for every prototype.
- `src/main.c:2127-2136` variable-index writes to `window_pressed_keys`; `157,676,2241` framebuffer cast/assignment; `1999-2001,2875-2877` swapping values.
- `src/config.c:894` `window_pressed_keys[a->internal]=0`; `341` windowed-size use.
- `src/hud.c:563-564` clipboard callbacks, `1218-1228` synthetic mouse clicks, `1293-1295` textinput-active caller, `4770,4812,4870-4873` button_map index mapping (F6), `5825` finger cast, `6529,6540,6821,7875` title literal/NULL, `9278` share caller.
- `src/player.h:56` `extern int button_map[3]`; `src/chunk.c:178` clamped cpucores use; `src/updater.c:1618` install-apk caller; `src/chatlog.c:1430` clipboard caller.
- `src/common.h:75-86` SDL inclusion under `USE_SDL` (S7). Arithmetic: enum entries 41-127 excluding 7 comment lines = 80 keys, so `WINDOW_KEY_COUNT=80`, `TEAM_OVERLAY=79`.

## Coverage statement
Read all 224 lines (1-224) of `src/window.h` from numbered output; block table tiles 1-EOF contiguously. Cross-file evidence is grep-level only (one batched search over `src/`), not full reads of `window.c` or callers, so implementation behaviour inside function bodies, preprocessor guards around S1 callers/definitions, persistence of key indices, and `window_time` epoch could NOT be verified and are labelled suspected where relevant. No build or runtime test was performed.
