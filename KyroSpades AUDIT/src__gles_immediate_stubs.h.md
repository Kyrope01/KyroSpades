# Audit: src/gles_immediate_stubs.h

- Lines/bytes: 30 lines, 860 bytes.
- Role: Tiny compatibility header, active only under `OPENGL_ES`. It declares `extern int gles_version;` (line 14) and supplies four guarded fallback GL enum macros (`GL_QUADS`, `GL_PROGRAM_POINT_SIZE`, `GL_POINT_DISTANCE_ATTENUATION`, `GL_COMBINE`, lines 17-28) so desktop-GL-flavoured code compiles against GLES headers. It contains no functions, stubs, or state despite the filename.
- Overall risk verdict: **Low** (1 confirmed, 2 suspected). No memory/logic surface at all; all four hex values match the GL registry. The real risk is semantic: two of the enums are not valid in any GLES version, but only `GL_PROGRAM_POINT_SIZE` has reachable ES call sites, so only it currently converts a compile error into a silent runtime `GL_INVALID_ENUM`; the `GL_QUADS` define is latent (every ES draw site checked selects triangles or is preprocessed out). Its `#ifndef` guards also only work as intended if a GLES header was included first, which the header itself does not guarantee.

## Block-by-block coverage

| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-2 | Blank line, `#pragma once` | Include-once protection | OK; interacts with conditional body, see S3 |
| 3-11 | Header comment | Claims ES 1.x decls come from `<GLES/gl.h>`, extra constants are absent from GLES headers, ES 1.x functions link from `libGLESv1_CM.so`, no stubs needed | Ambiguous, see Suggestion 5 |
| 12-13 | `#ifdef OPENGL_ES` gate | Entire body is a no-op on desktop/core builds | OK; see S3 |
| 14-15 | `extern int gles_version;` | Declares the runtime GLES version flag defined in `glx.c:58` | OK; duplicates `glx.h:44`, see Suggestions |
| 16-19 | `GL_QUADS 0x0007` fallback | Desktop quad primitive enum | Value correct; not a GLES primitive, latent hazard only, see F1 |
| 20-22 | `GL_PROGRAM_POINT_SIZE 0x8642` fallback | Desktop point-size capability enum | Value correct; not a GLES capability, see F1 |
| 23-25 | `GL_POINT_DISTANCE_ATTENUATION 0x8129` fallback | Point-parameter enum | Value correct; ES 1.x enum absent from GLES2, see S2/Suggestion 5 |
| 26-28 | `GL_COMBINE 0x8570` fallback | Texture-env combine enum | Value correct; ES 1.x enum absent from GLES2, see S2/Suggestion 5 |
| 29-30 | Blank line, `#endif /* OPENGL_ES */` | Closes gate | OK |

## Confirmed bugs

### [F1] `GL_PROGRAM_POINT_SIZE` define lets an invalid GLES call compile into silent `GL_INVALID_ENUM` (`GL_QUADS` define is latent) — Severity: Low; Category: GL state / silently-not-working feature
- Location: lines 17-22.
- Evidence: `#define GL_QUADS 0x0007` and `#define GL_PROGRAM_POINT_SIZE 0x8642` under `#ifdef OPENGL_ES`.
- Why wrong: Neither enum exists in GLES 1.x or 2.0. GLES primitives are only POINTS/LINES/LINE_LOOP/LINE_STRIP/TRIANGLES/TRIANGLE_STRIP/TRIANGLE_FAN (no QUADS), and GLES has no `GL_PROGRAM_POINT_SIZE` capability (`gl_PointSize` is always shader-controlled in ES 2.0; ES 1.x uses `glPointSize`/point parameters). The values are the correct desktop values, so this is not a typo — the header deliberately lets desktop code compile, but an unguarded use fails silently at runtime instead of failing the build. For `GL_PROGRAM_POINT_SIZE` that use exists (below); for `GL_QUADS` no ES-reachable use was found, so that half is latent, not a current runtime failure.
- Trigger/specific case: Cross-file grep shows the sibling call sites know this: `model.c:999` and `model.c:1117` wrap `glEnable/glDisable(GL_PROGRAM_POINT_SIZE)` in `#ifdef OPENGL_CORE`, but `model.c:1053` (`glEnable`) and `model.c:1132` (`glDisable`) are guarded only by runtime `if(glx_version)`, and on ES `glx_version` is set from `gles_version >= 2` (`glx.c:401`), so the ES 2.0 path takes that branch whenever it is reached. Similarly `glx.c:1231/1256` correctly select `GL_TRIANGLES` under `GLX_PROGRAMMABLE` (defined for ES in `common.h:55-57`) and only use `GL_QUADS` in the `#else` branch — proof the codebase treats these enums as desktop-only, with this header as the thing that lets the unguarded sites compile. By contrast every `GL_QUADS` site is preprocessed out on ES: `glx.c:919` is inside `#ifndef GLX_PROGRAMMABLE` (`glx.c:887-933`), `glx.c:1231/1256` are `#else` branches, `tesselator.c:234` requires `TESSELATE_QUADS`, which `tesselator.h:28-31` defines only when neither `OPENGL_ES` nor `OPENGL_CORE` is set (ES gets `TESSELATE_TRIANGLES`), `main.c:1622/1711` are `#else` branches of `GLX_PROGRAMMABLE`, `glx.c:1904/2001` are in `#else` branches (`glx.c:1898-1912`, `1994-2013`), and `stb_truetype.h:307` is inside an `#if 0` example.
- In-game/runtime effect: `GL_INVALID_ENUM` generated and the enable/disable ignored. For point size the visual result is probably still correct on ES 2.0 (shader writes `gl_PointSize` unconditionally), so impact is error-state pollution: a later `glGetError()` check anywhere will report this stale error and may misattribute it / take a wrong fallback. No current `GL_QUADS` draw reaches ES (see Trigger); a future unguarded one would draw nothing at all.
- Suggested fix: Guard the two desktop-only defines so ES TUs cannot use them accidentally, e.g. only define them when a legacy-compat macro is requested, and fix the two `model.c` sites with `#ifdef OPENGL_CORE` like their siblings. Longer term, delete the `GL_QUADS` define once callers are converted, so regressions become build errors.



## Suspected issues / needs runtime test


### [S2] `#ifndef` guards depend on include order the header does not enforce — Severity: Low; Category: portability/build (suspected)
- Location: lines 17, 20, 23, 26; header includes no GLES header itself.
- Evidence: The normal path is fine — `common.h:42-43` includes `<GLES/gl.h>`/`<GLES2/gl2.h>` before `common.h:49` includes this header (and only `#ifdef USE_SDL`, line 30). But `hud.c:2` includes `gles_immediate_stubs.h` as its very first include, before any GL header, so there the guards see nothing defined and all four macros are defined unconditionally; when `hud.c:57` later includes `common.h`, pulling in `<GLES/gl.h>`/`<GLES2/gl2.h>` (`common.h:42-43`), those headers redefine `GL_COMBINE`/`GL_POINT_DISTANCE_ATTENUATION`.
- Why suspected: Identical macro redefinition is benign in ISO C, and Khronos headers spell these as the same hex literals, so this is most likely warning-free in practice. It becomes a build break only with a vendor header that spells the value differently (e.g. `0x00008570`) combined with `-Werror`, or a future value change.
- How to test: Compile `hud.c` for the Android/iOS ES target with `-Werror` and check for macro-redefinition diagnostics.
- Suggested fix: Have this header include the GLES headers itself (mirroring `common.h:37-44` platform split), or document/enforce "include after GLES headers" and drop the direct include from `hud.c:2`.

### [S3] `#pragma once` + fully conditional body can permanently suppress the header in a TU — Severity: Low; Category: build/logic (suspected)
- Location: lines 2, 12, 30.
- Evidence: If a TU first includes this header before `OPENGL_ES` is defined and defines it later, `#pragma once` prevents re-inclusion, so `gles_version` and the constants silently stay undeclared.
- Why suspected: No TU under `src/` defines `OPENGL_ES` itself (grep: zero `#define OPENGL_ES` hits), consistent with it being a build-system compile definition set before any include, so this cannot bite from in-source ordering today. It only bites a TU that defines `OPENGL_ES` mid-file.
- How to test: Grep for in-source `#define OPENGL_ES` (done in verification pass 1: zero hits under `src/`); no runtime test needed.
- Suggested fix: None required; optionally move the `#ifdef` inside so the extern declaration is unconditional (it is harmless on desktop and already duplicated in `glx.h:44`).

## Gameplay / physics / feel risks

No gameplay/physics logic in this file. The only player-visible risk is rendering via stale GL error state from F1 potentially triggering wrong fallbacks elsewhere; no ES-reachable `GL_QUADS` draw was found. Point-size visuals on ES 2.0 should be unaffected (see F1).

## Suggestions (not bugs)

1. **Single declaration of `gles_version`** — it is declared both here (line 14) and in `glx.h:44`, defined in `glx.c:58`, assigned in `window.c:1254`. Keeping one declaration (in `glx.h`) removes drift risk if the type ever changes. Benefit: consistency. Risk/effort: trivial, but check TUs that include this header without `glx.h` (e.g. `hud.c`).
2. **Fix stale naming/comments** — the filename and `common.h:49`'s comment ("immediate-mode no-ops + ES 2.0 stubs") describe stubs that do not exist in this file. Rename to e.g. `gles_compat_consts.h` or correct the comments. Benefit: maintainers stop looking here for `glBegin` shims. Risk/effort: rename touches 2 include sites.
3. **Type the constants** — `#define GL_QUADS ((GLenum)0x0007)` etc. would catch accidental arithmetic/signedness misuse, but requires `GLenum` to be declared, which conflicts with the include-order issue in S2; only do together with that fix; a cast also breaks use in `#if` expressions and (in strict C) case labels, so the benefit is likely negative — prefer leaving plain literals. Benefit: marginal. Risk/effort: low.
4. **Drop the two ES 1.x duplicate defines** (`GL_COMBINE`, `GL_POINT_DISTANCE_ATTENUATION`) once S2's include order is guaranteed, since `<GLES/gl.h>` provides them — but not for a TU including only `<GLES2/gl2.h>`, where these defines are the sole source, so verify no such TU exists first. Benefit: smaller, honest header. Risk/effort: low; verify no TU relies on getting them from here without GLES headers (the `USE_SDL`-less ES path in `common.h:30` is the one to check).

5. **Clarify the header comment (ex-F2, downgraded)** — Lines 7-8 can be read as claiming all four constants are absent from both GLES headers; in fact `GL_COMBINE`/`GL_POINT_DISTANCE_ATTENUATION` are ES 1.x enums present in `<GLES/gl.h>` but absent from GLES2, and the line 16 heading ("Constants not in GLES2 headers") is accurate for all four. This is ambiguous documentation, not a confirmed bug. Rewrite to state which constants are ES 1.x duplicates and which are desktop-only enums that must never reach a GLES call. (Whether `model.c:776`'s `glTexEnvi(GL_COMBINE)` is valid on an ES 2.0 context is a `model.c` call-site question, not caused by this define, since `common.h` includes the ES 1.x header anyway.) Benefit: maintainers stop misreading which defines are load-bearing. Risk/effort: trivial.

## Cross-file checks

- Grep over `src/` for `gles_immediate_stubs`, `gles_version`, all four constants, and `OPENGL_ES` (hit counts and locations): includers are `common.h:49` and `hud.c:2`; `gles_version` defined `glx.c:58`, also declared `glx.h:44`, assigned `window.c:1254`, read in ~15 files; `GL_QUADS` at `glx.c:919/1231/1256/1904/2001`, `tesselator.c:234`, `main.c:1622/1711`, `stb_truetype.h:307` (`#if 0` example), `chunk.c:1007` (comment only) — all preprocessed out / non-ES as detailed in F1; `GL_PROGRAM_POINT_SIZE` at `model.c:999/1053/1117/1132`; `GL_POINT_DISTANCE_ATTENUATION` at `model.c:1037`; `GL_COMBINE` at `model.c:776`.
- `common.h:1-60` — GLES header inclusion (`USE_SDL` gate, iOS vs Khronos paths), shim macros, include of this header at line 49, `GLX_PROGRAMMABLE` definition for ES at lines 55-57. Needed to judge guard ordering (S2) and which `GL_QUADS` sites compile on ES (F1).
- `glx.c:895-930`, `glx.c:1205-1270` — the three `GL_QUADS` draw sites and their `GLX_PROGRAMMABLE` guards (F1).
- `tesselator.h:28-31` (`TESSELATE_TRIANGLES` on ES, `TESSELATE_QUADS` only otherwise), `glx.c:887-933` directive scan, `main.c:1617-1628/1706-1717`, `hud.c` include list (`common.h` at line 57), src-wide `#define OPENGL_ES` grep (zero hits) — disproved S1 and pinned S2/S3 evidence (verification pass 1).
- `model.c:765-790`, `model.c:985-1060`, `model.c:1105-1145` — `GL_COMBINE`, point-attenuation, and guarded vs unguarded `GL_PROGRAM_POINT_SIZE` sites (F1).
- Header grep for `#define glDrawArrays/glBegin/glEnable` — no macro interception of these calls exists, so the enums reach real GL entry points.

## Coverage statement

Read all 30 lines / 860 bytes of `src/gles_immediate_stubs.h` in full; block table tiles lines 1-30 with no gaps. Cross-file verification was limited to the greps/directive scans listed above; no other file was read in full. Enclosing guards for `glx.c:919`, the `TESSELATE_*` definition site, and `hud.c`'s later `common.h` include were verified in pass 1, resolving S1 and pinning S2. Not verified: vendor GLES header macro spellings on Android/iOS, on-device GL error behaviour, and the build-system definition site of `OPENGL_ES` — hence S2/S3 remain suspected. Enum validity/value claims are from the GL/GLES specifications, not from headers present in the repo.

## Verification pass 1
- Source lines re-read: 30; findings checked: 5 (F1, F2, S1, S2, S3) plus 4 suggestions; corrections: (1) verdict/coverage-row references narrowed to match reachable evidence; (2) F1 narrowed — `GL_PROGRAM_POINT_SIZE` confirmed reachable via `model.c:1053/1132`, `GL_QUADS` half reclassified latent with guard evidence (`glx.c:887-933`, `tesselator.h:28-31`, `main.c`/`glx.c` `#else` branches, `stb_truetype.h` `#if 0`); (3) F2 downgraded from confirmed bug to Suggestion 5 (comment is ambiguous, line 16 heading is accurate, defines are absent from GLES2); (4) S1 removed as disproved (ES defines `TESSELATE_TRIANGLES`, not `TESSELATE_QUADS`; `glx.c:919` is inside `#ifndef GLX_PROGRAMMABLE`); (5) S2 evidence pinned to `hud.c:57` `common.h` include and S3's unverified CMake line numbers replaced with verified zero `#define OPENGL_ES` hits under `src/`; (6) gameplay/cross-file/coverage references to S1/F2 removed and `GL_QUADS` inventory completed (`glx.c:1904/2001`, `main.c:1622/1711`, `stb_truetype.h:307`, `chunk.c:1007` comment); (7) Suggestions 3/4 caveats added (cast breaks `#if`/case-label use; dropping ES 1.x duplicates breaks a GLES2-only TU); (8) header verdict counts made consistent (1 confirmed, 2 suspected).
- False positives removed/downgraded: F2 (downgraded to Suggestion 5), S1 (removed, disproved).
- Missed findings added: none — block-by-block re-scan found no other memory/OOB/overflow/GL-state issue in these 30 lines; all four values correct.
- Coverage fixes: none to ranges (table already tiled 1-30 contiguously); only finding references in rows updated per corrections (1)/(3)/(4).
- Remaining unverified: vendor GLES header macro spellings, on-device `GL_INVALID_ENUM` behaviour, build-system definition site of `OPENGL_ES`.
