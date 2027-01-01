# Audit: src/config.c
- Lines/bytes: 2793 lines, 163195 bytes.
- Role: Owns the global `settings`/`settings_tmp`, key-binding registry (`config_keys`), chat macros (`config_macros`), the settings-menu descriptor list (`config_settings`), and `config.ini` load (`config_reload`/`config_read_key`) and save (`config_save`). It also contains the GLFW↔SDL symbolic key-name table and legacy raw-key migration. Most of the file (1116-2784) is declarative settings-menu registration.
- Overall risk verdict: **Medium-High.** 19 confirmed findings (F1-F13, F15-F20) and 6 suspected (S2, S3, S5-S8). No hot-path/physics code, but it parses an untrusted/hand-editable file and several values flow unclamped into window/GL/recorder/chat-layout consumers. Two memory-safety defects are reachable (F2 stack overflow from a crafted float, F3 caller-buffer overflow via rebinding), F1 silently breaks persistence of three long-named settings and appends duplicate rows on every save, and save/load has data-loss and silent-rebinding behaviours (F5, F6, F10). The bulk registration table is mostly consistent; defects cluster in parsing, migration, and save.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-36 | License, includes | Standard + project headers | OK |
| 37-71 | `settings` defaults, globals, lists | Sparse designated defaults (rest zero; other defaults set by caller), `settings_tmp`, windowed size, 4 lists | S8 (no reset on reload); defaults otherwise caller-dependent |
| 72-90 | Backend tag state, `config_key_named[256]` | Tracks file backend + name-resolved bindings | OK; cap caveat in S2/F8 notes |
| 91-153 | `config_glfw_to_sdl` (SDL only) | Legacy GLFW code → SDL keysym switch | F8 incomplete vs defaults |
| 154-262 | `CONFIG_KEY_NAMES` table, `config_keyname_to_code/from_code` | Symbolic key names for both backends, linear lookup | OK (case-insensitive, NUL-safe); unknown → -1/NULL |
| 263-321 | `IMPORT_SETTING(_STR)`, `config_sets/seti/setf` | Import macros (return 0 on match); upsert into `config_file` list; int/float formatting | F2 (`config_setf`), F18 (return convention), S2 (name-only fallback) |
| 322-571 | `config_save` | Writes ~172 client keys, meta backend, macros, controls; obsolete-key drop; INI serialisation with name padding | F1 (padding), F5/F6 (stale/unknown entries), F13 (silent/non-atomic), S3 (no escaping) |
| 572-817 | `config_read_key` | INI handler: client settings import+clamps, meta, macros, controls | F4/F9/F11 (unclamped, overflow, NaN), F7 (mouse migration), F15/F16/F19 |
| 818-845 | `config_register_key` | Appends binding, copies name/display/category bounded | F20 (display-label truncation) |
| 846-896 | `config_key_translate`, `config_key`, `config_key_reset_togglestates` | Physical↔internal translation, named-binding preference, toggle reset | F3 (no capacity), S6 (pressed-keys index) |
| 897-940 | `config_key_cmp`, label callbacks | Category/order sort; pixel/vsync/msaa/percent labels | F17 (dead `config_label_pixels`, negative vsync label) |
| 941-1065 | `config_reload` part 1: list reset, binding table, register+sort | One X-macro table for both backends (~60 bindings + aliases), Android back | F20 (one display label truncated); neither-backend build registers nothing (S7) |
| 1066-1115 | `config_reload` part 2: file load, SDL migration, pie/last-tool fixup | Parse `config.ini`, convert legacy codes, force G/H swap | F8, F9, F10, F19 |
| 1116-1604 | `config_settings` registration I | Name/sensitivity/FOV/volume/window/display/Visual Effects descriptors into `settings_tmp` | Ranges mostly match import clamps; exceptions in F4 |
| 1605-2240 | Registration II | HUD/chat/spectator/UI scale/custom crosshair descriptors | OK; `&settings_tmp.chat_mention_words` vs array decay elsewhere is address-identical, not a bug |
| 2241-2370 | Registration III | ADS/muzzle/camera-shake/free-aim, corpse despawn, duplicate camera-shake pair | F12 duplicate |
| 2371-2475 | Registration IV | Gameplay-feel/network toggles; comment claiming view-bob/land-dip/camera-shake not exposed | F12 comment contradicts code |
| 2476-2784 | Registration V | Demo/blood/damage/client-key/weather/colour/ADS-FOV/recording/replay/audio descriptors | Range mismatches in F4 (recording/replay) |
| 2785-2793 | Storm mutual-exclusion, close | Snow/dust storm disables rain/snow at load | OK at load; S5 (not re-applied on UI commit) |

## Confirmed bugs

### [F1] Three setting names exceed `config_file_entry.name[32]`: truncated on save, never reload, duplicate rows appended every save — Severity: Medium; Category: logic/data loss
- Location: 434-435, 437 (save), 304-305 (`config_sets` truncation), 565-566 (padding, safe as-is), 666-669 (import names); `config.h:28-35` (`section[32]`, `name[32]`, `value[512]`)
- Evidence: `custom_crosshair_outline_thickness` (34 chars), `custom_crosshair_dynamic_splitdist` (34) and `custom_crosshair_outline_rounded` (32) are saved via `config_sets`, which truncates `e->name` to 31 chars + NUL. The padding loop at 565 therefore never underflows (stored length \u226431) \u2014 the hang branch in the original report is disproved by the header.
- Why wrong: The file gets e.g. `custom_crosshair_outline_thickne = 1`, which `config_read_key` (666-669) never matches, so these three settings revert to defaults (1/0/7) on every launch. Worse, on the next `config_save` in the same session `config_sets` compares the full 34-char name against the stored truncated name, matches neither exact nor name-only, and appends a fresh duplicate row \u2014 so each save adds 3 more duplicate truncated rows to the list and the written file.
- Trigger: change outline thickness / rounded corners / dynamic split distance, save twice, restart.
- Effect: three crosshair settings never persist; config.ini accumulates duplicate junk rows within a session.
- Suggested fix: size `name` \u2265 48 (and `section` likewise for headroom) with a compile-time assert against the longest key; defensively make the padding bound signed (`int pad = 31 - (int)strlen(e->name)`).

### [F2] `config_setf` stack buffer overflow via huge finite float — Severity: High; Category: memory
- Location: 317-320, fed by 583, 615
- Evidence: `char tmp[32]; sprintf(tmp, "%0.6f", value);` with `mouse_sensitivity` imported unclamped via `atof(value)` and `bg_tile_speed` clamped only below (`fmax(0.0F, atof(value))`).
- Why wrong: `%0.6f` of e.g. `1e30` needs ~38 chars; `3e38` needs ~46. `sprintf` overflows `tmp[32]` on the stack. (`inf`/`nan` print short, so the trigger is a large finite value.)
- Trigger: `mouse_sensitivity = 1e30` (or `bg_tile_speed = 1e30`) in config.ini, launch, then any action that calls `config_save()`.
- Effect: stack corruption/crash at save time, detached from the bad input.
- Suggested fix: `snprintf(tmp,sizeof tmp,"%0.6f",value)` plus clamp imports (F4); ideally format with `%.6g` so magnitude cannot expand.

### [F3] `config_key_translate` has no output capacity; caller buffer is 8 — Severity: High; Category: memory/API
- Location: 847-865; caller window.c:447-448 and 1009-1010 (`int results[8]; count = config_key_translate(keycode, 0, results);`)
- Evidence: `if(results) results[count] = a->internal; count++;` with no bound parameter.
- Why wrong: Nothing limits how many bindings share one physical key. The controls UI lets the user rebind arbitrary actions; binding 9+ named actions (of ~50) to the same key makes the next press/key-name lookup write past `results[8]` on the caller's stack. Two other callers use the count-then-VLA pattern (window.c:363-387, 1092-1095) and are safe; the fixed-8 callers are not, and this API gives them no way to be safe.
- Trigger: rebind ≥9 actions to e.g. Space, press Space / open a screen that names the key.
- Effect: stack buffer overflow, crash or corruption.
- Suggested fix: add `int capacity` parameter, write only `count < capacity`, still return total count; update fixed-buffer callers to clamp iteration to `min(count,8)`.

### [F4] Many imports unclamped despite UI ranges; `chat_spacing=-16` divides by zero downstream — Severity: Medium; Category: untrusted input/edge cases
- Location: 576-577 (xres/yres), 579 (multisamples), 582 (vsync), 605 (chat_spacing), 612 (bg_tile), 639-640 (ui_spacing/padding), 671/674/678/683-684 (shadow_quality/sky_gradient/water_waves/mode/tile_size), 689-693, 704-722 (many booleans), 744-751 (skins, `max(0,...)` no upper bound), 754-758 (recording_fps/bitrate, replay_duration/hotkey)
- Evidence: e.g. `IMPORT_SETTING(settings.chat_spacing, chat_spacing, atoi(value));` while its descriptor (1788-1796) declares `.min=0,.max=8`; ui_spacing descriptor min 4/max 32 (1922-1929) vs unclamped import; recording_fps descriptor 30-60 (2720-2730) vs unclamped import; water tile size descriptor 1-4 (1470-1480) vs unclamped.
- Why wrong: The descriptor ranges only constrain the menu widget, not the file. Concrete chain: hud.c:3986 computes `chat_messages = min(127, floor((window_height - 100.F*hs) / (16.F*hs + settings.chat_spacing*hs)))`; `chat_spacing=-16` makes the denominator 0. With a positive numerator the result is +inf and the `min` macro clamps it to 127 (no UB, but a nonsense chat height); with a negative numerator (short window) it is -inf and conversion to int is UB, and `chat_spacing < -16` yields a negative message count. The original report's blanket '+/-inf/NaN -> UB' overstated the common case. Negative/huge xres/yres/multisamples/vsync go to window/GL creation; skin indices have no upper bound (hud.c:8913-8915 copies them into `skins_selected_entry[]`); negative ui_spacing/padding corrupts layout arithmetic.
- Trigger: hand-edited or corrupted config.ini with out-of-range values (the file is explicitly hand-editable per comments at 281-284).
- Effect: nonsense/negative chat layout and possible UB in the short-window case, failed window creation, broken layout, possible OOB skin selection (S6).
- Suggested fix: clamp every import to its descriptor range with the existing `max/min`/`fmaxf/fminf` pattern already used for crosshair/colour keys; normalise booleans with `atoi(value) ? 1 : 0` consistently (done for some, not others).

### [F5] `config_file` is never populated from disk: unknown keys/comments lost, obsolete-drop dead — Severity: Medium; Category: data loss/logic
- Location: 942-945 (clear), 1070-1077 (parse does not add entries), 538-570 (write), 543-559 (obsolete drop)
- Evidence: `config_read_key` never calls `config_sets`; a cross-file grep found no other user of `config_file`. Comments at 281-284 and 543 assume existing file rows are present ("hand-edited file", "when rewriting existing configs").
- Why wrong: On the first `config_save()` in a session the list contains only keys this function itself set. Any unknown/future/other-section keys, comments, and ordering in the user's config.ini are silently deleted; the obsolete-key filter can only fire on entries added earlier in the same session, i.e. never for the legacy keys it lists.
- Trigger: put `my_custom_key = 1` (or a comment) in config.ini, change any setting in-game.
- Effect: silent config data loss; downgrade/upgrade round-trips lose settings.
- Suggested fix: in `config_read_key`, also `config_sets(section,name,value)` for every pair (then F1/S3 must be fixed first), or explicitly document save as canonicalising and delete the dead filter/fallback.

### [F6] Deleted macro resurrects within a session — Severity: Medium; Category: logic/state
- Location: 514-525 vs 538-568; deletion caller hud.c:9627-9629 (`list_remove(&config_macros,k); config_save();`)
- Evidence: Save upserts `macro_%d_key/text` for current macros but never removes `config_file` rows for indices that no longer exist.
- Why wrong: If macros were saved earlier in the session, `config_file` still holds e.g. `macro_2_key/text`; after deleting macro 2 (list shrinks), the stale rows are written back out verbatim.
- Trigger: create 3 macros (saves), delete the last, restart.
- Effect: deleted macro returns on next launch. Same pattern applies to any shrinking/renamed entry set.
- Suggested fix: rebuild `config_file` from scratch in `config_save` (clear before upserting) if F5's preservation is not implemented; or prune `macros` rows ≥ list size before writing.

### [F7] Mouse-sensitivity migration unreachable for its own key — Severity: Medium; Category: logic
- Location: 583-588
- Evidence: `IMPORT_SETTING(settings.mouse_sensitivity, mouse_sensitivity, atof(value));` expands to `if(!strcmp(name,"mouse_sensitivity")){...; return 0;}`; the migration `if(settings.mouse_sensitivity > 0.0F && settings.mouse_sensitivity < 0.01F) settings.mouse_sensitivity = 5.0F;` sits after it.
- Why wrong: The check never runs when the sensitivity key itself is processed; it only runs incidentally before the *next* client key. Files written by `config_save` happen to have many keys after it, so it usually works, but a minimal/hand-edited file with `mouse_sensitivity` last (or alone) keeps the legacy 0.002 value and the camera is effectively frozen — exactly what the comment says it prevents. Conversely, on a re-reload with no sensitivity key, the check can reset a legitimately small in-memory value when any client key appears.
- Trigger: config.ini containing only `[client] mouse_sensitivity = 0.002`.
- Effect: near-zero sensitivity, looks like broken mouse.
- Suggested fix: move the migration inside the match (handle `mouse_sensitivity` explicitly like `vol` at 591, but return like other imports), or run it once after parsing in `config_reload`.

### [F8] Legacy GLFW→SDL migration incomplete; macros/hotkey not migrated — Severity: Medium; Category: migration/logic
- Location: 93-152, 1079-1096, 781-786, 508/758
- Evidence: comment claims the switch "Covers every key bound by default in config_reload()", but defaults include F7 recording (1044), F8 replay-save (1045), Home/End/Delete aliases (984-986), X map-zoom/alias (988, 998) — GLFW codes 296, 297, 268, 269, 261, 88 have no case and are returned unchanged. The post-parse pass only converts `config_keys`; macro keys read as raw integers (786) and `replay_save_hotkey` (758) are never converted.
- Why wrong: A legacy GLFW config with explicit `recording = 296` yields SDL keysym 296 (not F7) in an SDL build; likewise legacy macro key `87` (GLFW W) stays 87 ≠ SDLK_w (119). A warning is logged only for `config_keys` entries that differ from their default.
- Trigger: move a pre-symbolic-names GLFW config.ini to an SDL build.
- Effect: recording/replay/map-zoom/macro bindings silently dead or bound to wrong keys.
- Suggested fix: add the missing cases (261,268,269,88,296,297 and, for completeness, the rest of the name table's GLFW codes); apply the same conversion to macro keys and `replay_save_hotkey`, tracking named-vs-raw for macros as done for controls.

### [F9] No reverse (SDL→GLFW) or unknown-backend handling — Severity: Medium; Category: migration/portability
- Location: 73-82, 762-767, 1079-1097 (`#ifdef USE_SDL` only)
- Evidence: In a GLFW build, `config_file_backend="sdl"` is recorded but never acted on; raw integer bindings/macros/hotkey written by an SDL build are used as GLFW codes verbatim. In an SDL build, any backend string ≠ `"sdl"` (typo, future backend, truncated >7 chars at 764) is treated as GLFW and raw codes are converted.
- Why wrong: Symbolic names round-trip (the common case, and a genuinely good design), but exotic raw codes — the very ones saved as integers because they have no name (534) — break silently in the SDL→GLFW direction, with no warning.
- Trigger: bind an unnamed/exotic key or macro in SDL build, open same config.ini in GLFW build.
- Effect: wrong/dead bindings, no diagnostic.
- Suggested fix: mirror migration for GLFW builds (SDL→GLFW table), and only convert when backend is exactly the known other backend; warn otherwise.

### [F10] Pie-menu/last-tool fixup forcibly rewrites intentional bindings every load — Severity: Medium; Category: logic/gameplay feel
- Location: 1099-1114
- Evidence: `if(pie_key && pie_key->def == old_pie_key) pie_key->def = requested_pie_key; if(last_key && pie_key && pie_key->def == requested_pie_key && last_key->def == requested_pie_key) last_key->def = old_pie_key;`
- Why wrong: This is an upgrade migration with no "already migrated" marker, so it runs forever: a user who deliberately binds pie menu to H gets G; a user who binds last-tool to G (pie at default G, or pie elsewhere but then… only when pie==G) gets H. Last-tool can never share/be G while pie is G, and pie can never be H. The second rule also fires when pie was absent from the file (default G) and last-tool was explicitly set to G.
- Trigger: set `pie_menu = h` or `last_tool = g` in controls, restart (or rebind in UI, save, restart).
- Effect: bindings silently revert; looks like rebinding is broken.
- Suggested fix: gate on a persisted migration flag (e.g. `[meta] pie_migrated=1` written by save), or only apply when the old pair is present verbatim in the file (both keys explicit), not from defaults.

### [F11] Numeric parsing overflow/NaN: `atoi`/`sscanf %d` UB, `strtol` truncation, NaN sensitivity — Severity: Medium; Category: untrusted input/memory
- Location: passim 576-760 (`atoi`/`atof`), 771 (`sscanf(name,"macro_%d_%c",...)`), 808 (`key->def = strtol(value,NULL,0);`), 583/631-633
- Evidence/why: `atoi("99999999999999999999")` and `macro_99999999999_key` overflow `int` inside libc conversion — UB per C standard, in practice wraps/clamps unpredictably. `strtol` result (long) is implicitly truncated to `int` for control codes (implementation-defined). `atof("nan")` for mouse_sensitivity passes the 587 migration (comparisons false) and poisons aim maths; spectator speed/accel/fog use ternary `max/min` macros (common.h:125-128) which propagate NaN (`min(4,nan)=nan`), unlike the `fmaxf/fminf` clamps used elsewhere which discard NaN. `atof("inf")` sensitivity/bg_tile_speed likewise survive (and feed F2's formatter on save, printing `inf` and re-loading it forever).
- Trigger: crafted/corrupt config values as above.
- Effect: UB/wrapped resolutions or key codes, NaN camera/spectator movement.
- Suggested fix: parse with `strtol/strtof` + `errno`/endptr/range checks in one helper used by the import macros; reject non-finite floats (`isfinite`) before clamping.

### [F12] Camera-shake settings registered twice; "not exposed" comment false — Severity: Low; Category: logic/UI
- Location: 2261-2282 and 2348-2369 (duplicate `camera_shake` + `camera_shake_intensity`, categories "Weapon Settings" vs "General"); 2472-2474 comment; imports at 737-742
- Evidence: Both pairs point at the same `settings_tmp` fields with identical name/help. The comment at 2472 claims view bob/land dip/camera shake are "intentionally NOT exposed here… (config defaults = 1, no import)", yet camera shake is exposed twice and all three are imported (737-742) and saved (488-492).
- Why wrong: Duplicate rows in the settings menu (two categories), and maintainers reading the comment will reason wrongly about whether users can disable these.
- Trigger: open settings, search "Camera shake".
- Effect: confusing duplicate controls; possible double-apply/remesh logic keyed on category in hud (not verified).
- Suggested fix: delete one pair; fix the comment to match reality (or remove imports/registration if always-on is truly intended).

### [F13] Save failure silent, non-atomic, unchecked writes — Severity: Low; Category: ignored errors
- Location: 323-324, 538-570
- Evidence: `void* f = file_open("config.ini","w"); if(f){ ... file_printf(...); file_close(f); }` — no log on failure, no check of `file_printf` results, truncates the existing file in place. `kv6_rebuild_complete()` runs unconditionally before writing, even if the write then fails.
- Why wrong: Read-only directory/full disk → settings appear saved in UI but revert next launch with zero diagnostics; crash/power loss mid-write leaves a truncated config (which F4/F11 then parse).
- Suggested fix: log on open/write failure; write to `config.ini.tmp` and rename over the original.

### [F15] Macro name parsing accepts junk, silently ignores variants — Severity: Low; Category: parsing
- Location: 768-792
- Evidence: `sscanf(name, "macro_%d_%c", &idx, &type)` — `macro_1_keyboard` and `macro_1_texttt` match (type `k`/`t`, trailing junk ignored); `macro_1_K`/`macro_1_T` are silently dropped; `idx == CONFIG_MACROS_MAX` passes the 774 check then is rejected by 778 (off-by-one in the guard, harmless but misleading). Return is 0 for every macros-section line including unrecognised ones (F18). Note `idx == CONFIG_MACROS_MAX` (64, config.h:224) is ultimately rejected at 778, so at most 64 macros (indices 0-63) reload; whether the HUD lets users create a 65th (which would then be lost on restart) was not verified.
- Effect: hand-edited macro lines may partially apply or vanish without a warning.
- Suggested fix: `sscanf(name,"macro_%d_%15s",...)` and compare full `key`/`text`; log unrecognised macro keys.

### [F16] Garbage control value silently binds key 0 — Severity: Low; Category: parsing
- Location: 794-814 (esp. 798-808), 781-786
- Evidence: If the value is not a known symbolic name, it is fed to `strtol`/`atoi` with no endptr check: `move_forward = banana` → `def = 0`; `move_forward = 12abc` → 12. No warning (the debug log at 810 prints it as a legacy code).
- Effect: a typo unbinds the action (key 0 never fires) instead of keeping the default, with no user-visible error.
- Suggested fix: if `strtol` consumes nothing, log a warning and keep the existing/default binding.

### [F17] Dead/misleading label callbacks — Severity: Low; Category: logic/UI
- Location: 910-926
- Evidence: `config_label_pixels` is `static` and referenced nowhere in the file (width/height descriptors at 1165-1184 set no label callback) → dead code / unused-function warning. It also labels both 800 and 600 as "default" regardless of axis, while help text says defaults are 960×540. `config_label_vsync` renders negative values (reachable via F4) as "max -5 fps".
- Suggested fix: wire it to width/height with per-axis defaults or delete; clamp vsync import (F4) and label negatives as disabled.

### [F18] INI handler return values inverted vs inih convention; parse result ignored — Severity: Low; Category: parsing/ignored errors (promoted from S1)
- Location: 264-275 (imports `return 0`), 591 (`vol` falls through to `return 1`), 792 (macros `return 0`), 816 (`return 1`), 1073 (`ini_parse_string(...)` result discarded)
- Evidence: Recognised client/macros lines return 0; unknown lines, meta, controls, and `vol` return 1. inih's convention is nonzero = success, 0 = error (`ini.c:221-222` records `error = lineno` when the handler returns 0).
- Why wrong: Verified during pass 1: `ini.h:148-150` defaults `INI_STOP_ON_FIRST_ERROR` to 0, so parsing does NOT halt at the first recognised key (the catastrophic branch is disproved, absent a build-system `-D` override, which was not checked). Instead the first recognised line is recorded as the parse error, genuine syntax errors later in the file are masked by it, and the result is discarded at 1073 anyway.
- Trigger: any config.ini with a recognised key followed by a malformed line.
- Effect: no user-visible failure today, but real parse errors can never be diagnosed and the inverted convention is a trap if stop-on-first-error is ever enabled.
- Suggested fix: return 1 on recognised and unknown-but-tolerated lines alike (0 only for genuinely rejected input), and log a nonzero `ini_parse_string` result at 1073.

### [F19] Duplicate control lines: named-then-raw leaves stale `config_key_named` flag, raw code never migrated — Severity: Low; Category: migration/logic (missed in original audit)
- Location: 794-814 (esp. 799-808), 1068, 1084-1096
- Evidence: A symbolic-name value sets `config_key_named[k] = 1` (803-804); a later duplicate line for the same control with a raw integer overwrites `key->def` via `strtol` (808) but never clears the flag. The migration pass skips flagged entries (1086-1087).
- Why wrong: In an SDL build loading a legacy GLFW config containing e.g. `move_forward = w` followed by `move_forward = 87`, the final raw GLFW code 87 is treated as already-SDL and kept, instead of converting to SDLK_w (119). The reverse order (raw then named) works, so behaviour depends on line order in a hand-edited/merged file.
- Trigger: duplicate `[controls]` lines for one action, named first and raw second, in a cross-backend config.
- Effect: that one binding is dead/wrong after migration, with no warning (the warning at 1090 is inside the skipped branch).
- Suggested fix: clear `config_key_named[k]` in the raw-integer branch (805-808), mirroring the set in the named branch.

### [F20] Binding display label truncated by `display[24]` — Severity: Low; Category: logic/UI (missed in original audit)
- Location: 1035 (`"Toggle 1st/3rd person view"`, 26 chars), 827-831 (bounded copy), `config.h:239-241` (`name[24]`, `display[24]`, `category[24]`)
- Evidence: `config_register_key` copies display into `char display[24]`, i.e. 23 chars + NUL. All binding names (longest `cube_color_sample`, 17) and categories (longest `Tools & Weapons`, 15) fit; this one label does not.
- Why wrong: The controls menu shows `Toggle 1st/3rd person v` for switch-camera.
- Trigger: open Controls, Spectator category.
- Effect: cosmetic truncated label.
- Suggested fix: widen `display` to 32+ or shorten the label to fit 23 chars.

## Suspected issues / needs runtime test

### [S2] Name-only fallback in `config_sets` can overwrite another section's row — Severity: Low (suspected/latent); Category: logic
- Location: 277-299
- Evidence: If no exact (section,name) row exists but the name exists under a different section, that row is overwritten instead of creating the correct section's row — the opposite of the comment's stated intent. Currently reachable only if a name collides across sections in the save-populated list (no current client/controls/macros/meta collision was found), or if F5 is fixed by loading file rows (then e.g. `[foo] xres=` would absorb the client xres).
- How to test: after any F5 fix, seed config.ini with `[foo]\nxres = 1` and no client xres, save, inspect which section changed. Fix by deleting the fallback.

### [S3] No escaping on save: newline/`;`/`[` in string values injects INI structure — Severity: Medium (suspected); Category: untrusted input
- Location: 326-328, 397, 509-510, 524, 564-567 (`file_printf(f, "= %s\r\n", e->value)`)
- Evidence: `settings.name`, macro text, chat mention words, last address, audio source, UI language are written raw. If any UI path lets these contain CR/LF (macro text is user-typed chat text; name is user-typed), the saved file gains attacker/user-controlled lines, e.g. a macro text containing `\r\n[controls]\r\nquit_game = space`, which then parses as real bindings next launch. Whether the HUD filters CR/LF/`;` on entry was not verified.
- How to test: set macro text / player name with embedded newline via UI or by editing memory; save; inspect/reload config.ini. Fix by stripping CR/LF (and leading `[`/`;`) in `config_sets` or at input.

### [S5] Storm/weather mutual exclusion only enforced at load — Severity: Low (suspected); Category: gameplay feel
- Location: 2785-2792; descriptors 2571-2622
- Evidence: Normalisation runs on `settings` at end of reload, but the menu edits `settings_tmp` (hud.c:8201 copies settings→tmp; commit path not fully consulted). Enabling snow storm in the menu while rain is on may leave both active in-session (comment at 2785 says never overlap), then save persists the overlapping combination until next load silently turns rain/snow off.
- How to test: enable Rain, then Snow storm in menu without restarting; observe renderers; restart and check Rain checkbox. Fix by normalising in the commit path or in `config_save`.

### [S6] Unverified consumer/contract risks: skin indices, recorder, list OOM, uninitialised key-pair fields, pressed-keys index — Severity: Medium (suspected); Category: memory
- Location: 744-751, 754-758, 819-845, 890-896; all `list_add` calls
- Evidence: (a) Skin values only lower-clamped; hud.c:8913-8915 stores them as selected-entry indices — whether every consumer bounds-checks was not verified. (b) `recording_fps=0`/negative/huge and `replay_duration` huge flow to `recorder_set_fps` (hud.c:9645) — division/allocation behaviour unverified. (c) Resolved during verification: config.h:233-242 shows `config_key_pair` has exactly the 8 fields `config_register_key` initialises; NULL name/display/category leave only tail bytes past the NUL uninitialised, which no string consumer reads. Skin consumer hud.c:8974 does bounds-check `selected` before one use, though not every consumer was checked. (d) `config_key_reset_togglestates` indexes `window_pressed_keys[a->internal]` unchecked; safe for the built-in enum registrations, unsafe if any other registrant passes a large internal id (array size not consulted). (e) Every `list_add` return is ignored; list.c:76-80 shows growth logic but its OOM behaviour was beyond the snippet cap — if it can fail silently, bindings/settings rows vanish.
- How to test: read `window.h` array size + `list.c` OOM path; set `skin_rifle=9999`, `recording_fps=0`, `replay_duration=100000` and exercise skins menu/recorder under ASan.

### [S7] Neither-backend build silently registers no keys — Severity: Low (suspected); Category: portability
- Location: 1047-1063, 222-226
- Evidence: With neither `USE_SDL` nor `USE_GLFW`, `CONFIG_BINDING_ROW` expands to nothing (no bindings, `config_key()` returns NULL, handled at 1110) while the key-name table falls back to the GLFW column (225), likely failing to compile without GLFW headers. Inconsistent failure modes; presumably the build system always defines one backend (not verified).
- How to test: grep build files for backend defines; add `#else #error` if exactly one is required.

### [S8] `config_reload` never resets `settings` to defaults (demoted from F14: only caller is startup) — Severity: Low (suspected/latent); Category: state
- Location: 941-1077 (lists cleared/rebuilt; `settings` untouched before parse), 2787-2792
- Evidence: Absent keys keep whatever value is currently in memory. Verified during pass 1: the only call site in `src/` is startup (main.c:2787), where caller-set defaults make the overlay semantics work, so no current trigger exists. If a second reload were ever added, deleted keys would not revert, storm normalisation mutations (2787-2792) would persist into the next save, and the F7 migration could act on stale values.
- How to test: add a second `config_reload()` call after deleting a key from config.ini and observe the value not reverting. Fix by factoring defaults into a function applied at the top of `config_reload`, or rename/document as load-once.

## Gameplay / physics / feel risks
No physics/integration code in this file. Feel-relevant cross-references: F7 (frozen camera from legacy sensitivity), F10 (bindings reverting), F8/F9 (dead recording/macro keys after backend switch), F16 (typo unbinds movement), F11 (NaN sensitivity/spectator), S5 (double weather). Descriptor/import range mismatches (F4) also mean hand-edited values the menu cannot represent (e.g. chat_spacing 100) persist invisibly until the menu widget clamps them. Mouse sensitivity descriptor allows 0 (1133-1134: min 0, max INT_MAX as float) — a menu-reachable frozen camera with no warning.

## Suggestions (not bugs)
1. **Single source of truth for settings** (benefit: kills F4/F12-class drift; effort: medium, risk: medium): one X-macro table generating save, load-with-clamp, and menu descriptor per setting, as already done successfully for key bindings (971-1063) and key names (163-220). The file proves the pattern works; settings are the remaining hand-triplicated list (~172 keys × 3 places).
2. **Table-driven legacy key migration** (benefit: F8 cannot recur; effort: low): generate `config_glfw_to_sdl` from `CONFIG_KEY_NAMES` instead of a hand-maintained switch.
3. **Warn on unknown client keys** (benefit: typos in hand-edited configs become visible; effort: low): log once per unknown name in `config_read_key` (currently silently returns 1). Careful with intentionally-ignored legacy keys (iron_sight) — allowlist those.
4. **`snprintf` everywhere + `%.6g` for floats** (benefit: removes F2 class and shrinks files; effort: trivial): also replaces `sprintf` at 313.
5. **Document/rename reload semantics** (benefit: S8 confusion; effort: trivial): if load-once is intended, assert/log on second call.
6. **Performance**: no action needed. `config_sets` is O(n) per key (~250 rows × ~230 upserts ≈ 60k strcmp per save) and `config_read_key` scans ~172 strcmp per line; both are load/save-only. `config_key_translate` is O(bindings) per key event — trivial. The only heavyweight save side-effect is `kv6_rebuild_complete()` (324), called even for macro/control-only saves; consider moving it to the settings-commit caller (hud.c:8268 area) — benefit: cheaper macro/key saves; risk: low if rebuild is only needed for model-affecting settings.

## Cross-file checks
One batched grep script over `src/` (≤8 context lines/hit) consulted:
- `common.h:124-128` — `min`/`max` are ternary macros (NaN propagation, F11).
- `ini.c:221-222,237-240`, `ini.h:148-150` — handler returning 0 records an error line; `INI_STOP_ON_FIRST_ERROR` defaults to 0, so parsing continues (F18, promoted from S1 in verification pass 1).
- `list.c:15-19,64-80,114-118`, `list.h:15-24` — list API; `list_get` asserts bounds, `list_add` grows; OOM path not captured (S6).
- `window.c:363-390,447-451,1009-1013,1092-1099` — `config_key_translate` callers: two VLA-safe, two fixed `results[8]` (F3).
- `hud.c:8201-8234` — `settings_tmp` synced from `settings` on menu open (so zero-initialised tmp is not itself a bug); `hud.c:6856,8268,9035,9203,9461,9514,9566,9586,9629,9663,9693-9804` — many `config_save` callers incl. macro deletion (F6); `hud.c:3986` chat-spacing division (F4); `hud.c:8913-8915` skin indices (S6); `hud.c:9645-9646` recorder setters (S6).
- `main.c:2497,2574-2608` — caller-side defaults (FOV, window size, sensitivity 5.0, volume 10) applied around first load (S8).
- `config.h:28-35` — `config_file_entry` is `section[32]`, `name[32]`, `value[512]` (resolves F1's branch and disproves S4 for mention-words[256]/audio[64]/macro-text[256]); `config.h:224-242` — `CONFIG_MACROS_MAX 64`, `config_macro` (key + text[256]), `config_key_pair` exactly the 8 fields register_key initialises, with name/display/category[24] (F20). Verified in pass 1.
- `camera.h:32-33` — FOV clamp bounds 70/130. `config_file` grep outside config.c: no hits (F5).
- Save/load key-set diff was attempted in the same script but its regex was flawed (matched only 8 load keys); asymmetry was instead checked manually — save and load key lists match (including renamed `iron_sight_opt_in`, `vol`, `inverty`, `show_player_arms`, `recording_bitrate`), no confirmed asymmetry.

## Coverage statement
Read in full: lines 1-1600 and 1601-2793 (entire file, 2793 lines), in two sequential numbered chunks. Cross-file: one batched grep call as listed above; no other file read in full. Could NOT verify: `window_pressed_keys` size and `list_add` OOM behaviour (S6), HUD input filtering for string settings (S3), settings-commit normalisation (S5), recorder/skin consumer bounds beyond hud.c:8974 (S6), build-system backend/`INI_STOP_ON_FIRST_ERROR` defines (S7/F18), sizes of `settings.name`/`last_address`/`towerdefense_dir` (residual S4 tail), and whether the HUD caps macro creation at 64 (F15). No runtime/ASan testing was performed.

## Verification pass 1
- Source lines re-read: 2793; findings checked: 24 (17 confirmed F1-F17, 7 suspected S1-S7).
- Corrections: 11 — (1) header verdict/counts updated (19 confirmed, 6 suspected); (2) coverage-table ID fixes (S1/S3/S4 references corrected to F18/S2/S3, F14->S8, F19/F20 added to their blocks; ranges already tiled 1-2793 contiguously, no range changes needed); (3) F1 rewritten/downgraded (see below); (4) F4 downgraded High->Medium and chat-spacing chain corrected (`min` clamps +inf to 127; UB only with negative numerator, negative count below -16); (5) F12 downgraded Medium->Low (duplicate UI rows, no functional harm shown); (6) F14 demoted to S8; (7) S1 promoted to F18; (8) S4 removed as disproved; (9) S6 narrowed (config_key_pair fields and one skin bounds-check verified); (10) F15 extended with the 64-macro reload cap; (11) cross-file/coverage statements updated for items resolved by the pass-1 grep (config.h struct sizes, ini error mode, sole config_reload caller).
- False positives removed/downgraded: F1's hang/disk-fill branch disproved by `name[32]` (config.h:30) — real defect is truncation + duplicate-row appends, severity High->Medium; F14 as a confirmed bug (no reachable second reload; now S8); S4 removed (`value[512]` fits mention-words[256], audio_monitor_source[64], macro text[256]).
- Missed findings added: F19 (duplicate named-then-raw control line leaves stale config_key_named flag, raw code unmigrated), F20 (`display[24]` truncates "Toggle 1st/3rd person view").
- Coverage fixes: ID references only, listed in (2) above; block ranges verified contiguous 1-2793.
- Remaining unverified: window.c `results[8]` declarations and hud.c macro-deletion/chat/skin line citations taken from the original audit (call sites re-grepped, declarations not re-shown); list_add OOM path; window_pressed_keys size; HUD string-input filtering (S3); settings-commit storm normalisation (S5); recorder/skin consumers beyond hud.c:8974 (S6); build-system defines for backend selection and INI_STOP_ON_FIRST_ERROR (S7/F18); settings.name/last_address/towerdefense_dir field sizes; HUD macro-count cap (F15).
