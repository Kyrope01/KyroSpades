# Audit: src/color_correction.h
- Lines/bytes: 33 lines, 1517 bytes. Role: header-only macro containing a GLSL `colorCorrect(vec3)` snippet shared verbatim by the Core/GLES and legacy post-process programs (per line 8). It optionally applies a neutral lift plus headroom-limited saturation boost (`pp_cc_enabled`), then an independent "enhanced visuals" saturation + mild S-curve (`pp_enhanced_visuals`). Overall risk verdict: **Low** — no confirmed in-file bug; the math is bounded and division-safe for finite inputs. Residual risk is grade-feel side effects (clipping in the enhanced block, boost vanishing at channel extremes) and the unverified upstream NaN/Inf guarantee (S3); the two shader inclusions were verified in pass 1 to be mutually exclusive alternatives feeding the single `postproc.shader`, so the single uniform-location pair is correct.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-2 | Include guard open | `#ifndef/#define COLOR_CORRECTION_H` | OK |
| 3-6 | Intent comment | Neutral SDR grade replacing ZeroSpades S-curve; lift toward white, boost muted colors within headroom | OK; stale cross-ref in config.h, see Suggestions |
| 7-8 | Sharing comment | Snippet shared by Core/GLES and legacy GLSL | OK (alternatives, see Cross-file checks) |
| 9-11 | Macro + uniforms | `COLOR_CORRECTION_GLSL` string-concatenation macro; declares `pp_cc_enabled`, `pp_enhanced_visuals` as `float` | OK |
| 12-16 | `colorCorrect` entry, CC lift | Clamp to [0,1]; `c *= 1.0 + 0.24*(1.0-peak)` | OK (proof below); S3 |
| 17-22 | CC saturation boost | Rec.601 luma `y`; boost ≤0.12 capped by low/high headroom; final clamp | OK; S4 |
| 23-28 | CC close + Enhanced visuals | Line 23 closes the CC branch; lines 24-28: 1.16× saturation about luma, clamp; blend 0.88·c + 0.12·smoothstep-polynomial, clamp | S2, S3 |
| 29-30 | Return / macro end | `return c;` and closing brace, last string literal (no trailing backslash) | OK |
| 31-33 | Guard close | Blank lines, `#endif` | OK |

## Confirmed bugs
None found. Confidence basis, verified by hand and numerically:
- **Boundedness/monotonicity of lift (14-16):** input clamped first; peak maps as f(p)=1.24p−0.24p², derivative 1.24−0.48p ∈ [0.76,1.24] on [0,1], so monotonic, f(0)=0, f(1)=1, no channel can exceed the peak channel's ≤1 result. Scalar multiply preserves hue ratios and channel ordering.
- **Boost cap correctness (17-22):** weights 0.299+0.587+0.114=1.0, so `lo ≤ y ≤ hi`. The update `c+(c−y)·boost` is linear per channel, extremes at `lo`/`hi`; caps `lo/(y−lo)` and `(1−hi)/(hi−y)` are exactly the no-underflow/no-overflow limits. The `max(...,0.001)` denominator floor only ever *shrinks* the cap (conservative) and prevents division by zero; `boost` cannot go negative since `lo≥0`, `1−hi≥0`, `hi−lo≤1`. Final clamp (22) is a redundant safety net, not load-bearing.
- **Enhanced block bounded for finite input (24-28):** both stages clamp to [0,1]; the polynomial `c²(3−2c)` is only evaluated on clamped values, where it is the standard smoothstep in [0,1] with fixed points 0, 0.5, 1.
- **GLSL portability:** only `clamp/min/max/dot/vec3` and float literals — valid in GLSL ES 1.00, ES 3.00, and desktop GLSL; no reserved identifiers (`lo/hi/peak/boost/grey` are legal). Uniform-as-float with `>= 0.5` threshold matches the `glUniform1f(..., 1.0F/0.0F)` setters at main.c:1691-1692 (`pp_cc_enabled`) and main.c:1695 (`pp_enhanced_visuals`). Unset uniforms default to 0.0 in GL, so failure mode is "grade off", not garbage.
- **C side:** macro expands to adjacent string literals only; no declarations, so no ODR/linkage issues across TUs; include guard correct. Per-pixel cost ~20 ALU ops behind uniform-coherent branches — negligible next to the post-process texture fetch.

## Suspected issues / needs runtime test
### [S2] Enhanced saturation clips channels, shifting hue — Severity: Low (suspected); Category: visual correctness
Location: line 26. Evidence: `c = clamp(vec3(grey) + (c - vec3(grey)) * 1.16, 0.0, 1.0);`
Why suspect: unlike lines 20-21, no headroom cap, so saturated colors clip one channel and change hue/saturation ratio. Numerically, CC+enhanced maps (0.9,0.2,0.2) → (1.0,0.151,0.151): red clips at the saturation stage (~1.022 pre-clamp) while greens keep falling. May be intended "punch", but it contradicts the headroom care documented at lines 4-6.
Trigger/test: saturated team/block colors with enhanced on (it defaults on, config.c:44); screenshot-compare hue of pure-ish red/blue blocks.
Suggested fix: reuse the line-21 headroom cap with 0.16 in place of the flat 1.16, if hue preservation is desired.

### [S3] NaN/Inf not sanitized; enhanced-only path has no pre-clamp — Severity: Low (suspected); Category: edge case / malformed input
Location: lines 14, 24-27. Evidence: clamp only inside the CC branch; enhanced branch computes `grey` from raw `c`.
Why suspect: for finite out-of-range input the enhanced block still ends clamped (safe), but `c=Inf` gives `grey=Inf`, `c-grey=NaN`; GLSL `clamp/min/max` with NaN is undefined behavior territory — result may be NaN/black pixels depending on driver. Same for NaN input in either branch, and both-off pass-through forwards NaN untouched. Only reachable if an upstream pass (bloom/HDR composite) can emit Inf/NaN into this shader.
Trigger/test: feed a debug framebuffer with Inf/NaN texels through post-process with enhanced on, CC off, on GLES and desktop drivers.
Suggested fix: hoist `c = clamp(c, 0.0, 1.0);` above both branches if input is guaranteed SDR (also makes both-off a defined clamp); NaN still needs an upstream guarantee.

### [S4] CC saturation boost is exactly zero whenever any channel is 0 or peak is 1 — Severity: Low (suspected); Category: feature effectiveness / feel
Location: line 21. Evidence: `boost = min(boost, min(lo / max(y - lo, 0.001), (1.0 - hi) / max(hi - y, 0.001)));`
Why suspect: `lo=0` or `hi=1` forces `boost=0`, e.g. (0,0.5,0.5) and (0.2,0,0) get lift only, while muted (0.2,0.18,0.16) gets boost 0.114. This is continuous (cap →0 smoothly as `lo→0`/`hi→1`, so no banding step) and matches "within channel headroom", but in a voxel scene many shaded faces have a near-zero channel, so the advertised muted-color boost may rarely engage. Also, with both toggles on, saturation compounds: up to 1.12× (CC) then 1.16× (enhanced) ≈ +30% for muted colors before the S-curve.
Trigger/test: instrument or screenshot typical terrain palette; check fraction of pixels with `lo==0` and perceived saturation with CC only vs CC+enhanced.
Suggested fix: none if intended; otherwise allow slight clipping (cap at, say, 2× headroom) and rely on line 22's clamp.

## Gameplay / physics / feel risks
No gameplay/physics impact (pure post-process grade). Feel risks: S2 (hue shift on saturated blocks — could affect team-color readability at a glance), S4 (boost rarely engaging; double-saturation when both toggles on). Additionally the enhanced S-curve (line 27) darkens shadows — 0.10→0.091, 0.25→0.239, max ≈0.012 absolute — partially reintroducing the shadow darkening lines 4-6 say was removed, and enhanced defaults on (config.c:44) while `color_correction` has no `.color_correction` initializer in the config.c designated-initializer defaults (no such hit anywhere in src/), so it defaults to 0; net default grade is therefore shadow-darkening without the compensating lift (grey 0.25 → 0.285 only when both are on). The lift's 1.24× slope near black can exaggerate 8-bit banding in dark gradients (no dither). Rec.601 weights applied in gamma space preserve that luma exactly but not perceived brightness for saturated blues/greens — a design choice, not a bug.

## Suggestions (not bugs)
- Fix stale comment at config.h:175 (`1 = ZeroSpades grade`) — lines 4-6 here say that grade was replaced; misleading for anyone tuning settings. Zero risk.
- Add golden-pixel shader tests (grey ramp, (0.9,0.2,0.2), (0,0.5,0.5), black/white fixed points) so future constant tweaks are reviewed against numbers. Low effort.
- Programmable-path prologue (main.c:826-830) is `highp` when `GL_FRAGMENT_PRECISION_HIGH` is defined, else `mediump`; the legacy path has no precision statement. On mediump devices the 0.001 denominator floor is near mediump resolution; final clamp prevents visible overshoot, but verify no banding on low-end GLES. Test-only.
- Consider documenting that the two toggles compound (S4) in the settings UI strings, or making presets mutually exclusive. Low effort, UI text only.

## Cross-file checks
Grep hit lines only (no whole files read), searching src/ recursively for `COLOR_CORRECTION`, `colorCorrect`, `pp_cc_enabled`, `pp_enhanced_visuals`, `enhanced_visuals`, `cc_enabled`, `color_correction`:
- main.c:36 include; 849/914 the two inclusions, 863/926 the two call sites. Verified mutually exclusive alternatives: creation is guarded by `!postproc.shader && !postproc.shader_attempted` (813), the programmable branch (`#if GLX_PROGRAMMABLE`, `if(glx_version)`, 815-816) assigns `postproc.shader` at 894, the `else` legacy branch (895-941) assigns the same `postproc.shader` at 941, and locations are fetched afterwards from whichever program was created (945-952). Hence one location pair is correct; former S1 removed in pass 1.
- main.c:126-127, 951-952 uniform location storage/fetch; 962-973: if any required location (incl. 964-965 `pp_cc_enabled`/`pp_enhanced_visuals`) is <0, it logs an error, deletes `postproc.shader` and sets it to 0 (post-processing disabled, not silently ungraded); 1691-1692/1695 `glUniform1f` setters (both `? 1.0F : 0.0F`) — setter type/threshold contract OK.
- main.c:652-653 post-process pass gated on `settings.color_correction || settings.enhanced_visuals` (among others); 1681 `use_cc` derived from settings; 2476/2483 clear both settings in one block, while 2565 sets only `enhanced_visuals = 1` at that line and 2635 sets only `color_correction = 1` at that line — toggles are independent, supporting S4 compounding.
- config.c:44 `enhanced_visuals = 1` default and no `.color_correction` default initializer anywhere in src/ (defaults to 0); 448-449/696-697 persistence of both settings; 1541/2662 UI bindings for the two settings; config.h:175-176 setting comments (175 stale, see Suggestions).
- No other definition of `colorCorrect` or the `pp_*` uniforms anywhere in src/ — no duplicate-declaration collision.
- Arithmetic spot-checks (lift derivative, boost caps, example pixels quoted above) computed numerically in the same pass.

## Coverage statement
Read all 33 lines of src/color_correction.h (1517 bytes) in full; block table tiles lines 1-33 contiguously. Pass 1 additionally read ±4-line grep context around the hits in main.c/config.c/config.h, verifying program selection (main.c:813-941), location fetch/failure handling (945-973), setters (1691-1695), precision prologue (826-830) and defaults; former S1 was disproved by that context and removed. Still NOT verified: upstream framebuffer format/range/NaN guarantees (S3 hinges on that) and runtime/GPU behaviour. No runtime/GPU testing performed.

## Verification pass 1
- Source lines re-read: 33; findings checked: 4 (0 confirmed, suspected S1-S4, plus suggestions/cross-file claims); corrections: 7 — (1) removed S1 and consequential header/coverage-table/cross-file/coverage-statement claims, since main.c:813-941 shows the programmable (849) and legacy (914) inclusions are mutually exclusive alternatives both assigning `postproc.shader` (894/941) with locations fetched afterwards (945-952); (2) coverage row 23-28 relabelled to note line 23 closes the CC branch; (3) setter attribution corrected to main.c:1691-1692 (cc) and 1695 (enhanced); (4) preset description corrected (2476/2483 clear both; 2565/2635 each set one setting); (5) mediump suggestion updated with verified prologue main.c:826-830 (highp if available, else mediump; legacy has none); (6) default grade strengthened: no `.color_correction` initializer in src/, so it defaults to 0 while `enhanced_visuals=1` (config.c:44), and config.c:1541/2662 UI bindings added; (7) main.c:962-973 consequence clarified: a <0 location deletes `postproc.shader` and disables post-processing.
- False positives removed/downgraded: S1 removed (disproved, see correction 1); S2/S4 kept as Low suspected feel issues (arithmetic re-verified: (0.9,0.2,0.2)->(1.0,0.151,0.151) with ~1.022 pre-clamp red; boost exactly 0 when lo=0/hi=1, 0.114 for (0.2,0.18,0.16)); S3 kept as Low suspected (input is texture2D .rgb at main.c:863/926, upstream format/NaN guarantee unverified).
- Missed findings added: none (lift monotonic/bounded, boost caps and denominator floor conservative, enhanced stages clamped for finite input, GLSL ES 1.00-compatible constructs, macro concatenation valid in both call sites re-checked block by block).
- Coverage fixes: row 23-28 label only; table already tiled 1-33 contiguously with correct ranges.
- Remaining unverified: upstream framebuffer format/range and NaN/Inf possibility (S3), runtime/GPU and mediump banding behaviour, and whether S2 clipping / S4 boost-vanishing are intended feel.
