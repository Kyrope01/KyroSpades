# Audit: src/flashlight_glare.c
- Lines/bytes: 314 lines, 14220 bytes. Role: screen-space additive lens-flare ("glare") for each lit remote player's flashlight: captures scene view/projection matrices, projects each lamp, modulates strength by beam cone, lens facing, distance, horizontal fog, sunlight/dark adaptation and a fade-in, raycasts for occlusion, keeps the strongest 6, and draws one full-screen shader pass per lamp (core + two ghosts toward screen centre), restoring GL/matrix state afterwards.
- Overall risk verdict: **Low–Medium.** No memory-safety bug found (bounds, NaN handling and state restore are mostly careful); the real issues are a top-6 selection that ignores on-screen contribution, avoidable per-frame raycasts/full-screen overdraw, fade-out never being drawn, permanent shader-compile failure, and a conditional queued-2D flush-order hazard (S9). Several visual/identity edge cases need runtime tests.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1–7 | Header comment | Spec summary (flare pattern, modulators) | OK; note "fade-in" only (F3) |
| 8–22 | Includes | math/string + project headers | OK; `network_connected` has no direct header (Sug.4) |
| 23–39 | Constants/state | `FLARE_SCALE 0.72`, `FLARE_MAX 6`, compile cap 3, captured matrices, fade[256], program/uniforms | OK; F4 |
| 40–53 | Shader header variants | Core 330 / ES / GLSL 120 prefixes, `FLARE_POSITION` | OK (aligns with `GLX_PROGRAMMABLE`, see Cross-file) |
| 54–83 | Vertex/fragment shader strings | Clip-space quad; core `exp(-dist*40)*0.75` + 2 ghosts, alpha 1.0 | S2, S3 |
| 84–99 | `glare_flare_shader()` | Compile-once, max 3 attempts, caches uniform locations | F4 |
| 100–104 | `flashlight_glare_reset()` | Zeroes fade, clears valid | F4 (program/attempts kept) |
| 105–110 | `flashlight_glare_capture()` | Copies view/proj matrices, sets valid | S8 |
| 111–120 | `project_point()` | World→pixel via captured matrices; rejects `w<0.001`/non-finite | OK; S4 |
| 121–126 | `smoothstep01()` | Clamped smoothstep (NaN would fall through to NaN result; callers clamp inputs) | OK |
| 127–146 | `lamp_position()` | Normalised smoothed orientation (fallback raw), eye + 0.45 fwd, head height | S1 |
| 147–157 | `lamp_visible()` | Occlusion ray camera→lamp, stops 0.08 short, owner exempt | S6 |
| 158–167 | `flashlight_glare_render()` entry | dt sanitise/clamp, negotiated/connected/transfer gate, clears fade | OK |
| 168–184 | Render setup | Sun clamp, dark-adapt 1–8, stack slot arrays sized `FLASHLIGHT_PLAYERS` | OK |
| 185–237 | Per-player scan | Lit test, beam/lens/distance/fog/colour strength, projection+margin, slot fill, fade update | F1, F2, F3, S5 |
| 238–255 | Shader gate + sort | Insertion sort by `amount*fade` desc, truncate to 6 | F1 |
| 256–281 | GL/matrix save+setup | Identity matrices, saves depth/blend/cull/scissor/blend-func/program, additive blend | S7, S9 |
| 282–301 | Draw loop | Per-lamp uniforms, screen quad (programmable) or immediate triangles (legacy) | F2, S4, S9 |
| 302–314 | Restore | Program, blend func, enables, matrices re-uploaded | OK; S7 |

## Confirmed bugs

### [F1] Top-6 selection ignores whether the flare is actually on screen — Severity: Medium; Category: logic/gameplay + perf; Location: lines 213–216, 242–255
Evidence: `float margin_x = sw * 0.5F, margin_y = sh * 0.5F;` … `sx >= -margin_x && sx <= sw + margin_x`; sort key is only `amount[i] * glare_fade[visible[i]]`, then `if(count > FLARE_MAX) count = FLARE_MAX;`
Why wrong: a lamp up to half a screen off-screen becomes a slot, but its shader contribution there is nil: core at 0.5 uv off-edge is `exp(-(0.5/0.72)*40) ≈ 8.6e-13`, ghost ≈ 2e-64; even 0.15 uv off-edge the core is `exp(-8.3) ≈ 2.4e-4`. Sorting never factors projected position, so six strong off-screen lamps evict weaker on-screen lamps (whose glare then silently vanishes), and the retained off-screen lamps still cost full-screen passes (F2).
Trigger: >6 lit remote players at night, several just outside the frustum edges aimed at the camera.
Effect: visible lamp glare missing in busy scenes; wasted GPU.
Suggested fix: keep the wide margin for fade-in target, but rank/truncate by `amount*fade*edge_factor` where `edge_factor` decays with off-screen distance in uv (e.g. `exp(-off*40/FLARE_SCALE)`), or shrink the slot margin to ~0.12·sw/sh while keeping a separate wider fade target.

### [F2] Occlusion raycast runs before cheap culls; every retained lamp is a full-screen exp() pass — Severity: Medium; Category: hot-path performance; Location: lines 186–216, 238–239, 285–301
Evidence: `lamp_visible(i, pos, d)` at line 198 runs before `project_point(...)` at 214; `dist_term`/`fog` (206–208) are computed after the raycast; draw is `glx_draw_screen_quad()` per lamp with scissor disabled (279).
Why wrong: there is no upper bound on `d` before the raycast; lamps behind the camera, far off-screen, beyond the 128-unit fog cutoff (`fog==0` ⇒ `amount==0`, still slotted/faded/sorted), or far beyond `beam.reach` all pay a terrain-DDA + player-hitbox raycast every frame. The scan also fetches `flashlight_ext_beam(i)` for all 256 ids even when unlit (193). Each drawn lamp then runs 3 `exp()` over the whole framebuffer although the core e⁻¹ radius is `0.72/40 = 0.018` uv (≈35×19 px at 1080p) — 6 passes ≈ 50M fragment invocations/frame at 4K for a few dozen visible pixels each.
Trigger: many lit players / low-end or ES GPU / high resolution.
Effect: frame-time cost disproportionate to the effect; possible hitching in busy night maps.
Suggested fix: project first and cull behind/off-margin; early-out when horizontal distance ≥128 or `d` ≫ reach (strength below draw threshold) before `lamp_visible`; fetch beam only when `lit`; draw a lamp-sized quad or enable a scissor box around the flare instead of a full-screen pass.

### [F3] Fade-out state is tracked but never rendered — Severity: Low; Category: gameplay/feel (state machine); Location: lines 214–236, 285–288
Evidence: a slot is created only inside the visible/projected branch (218–229) with `target = 1.0F`; otherwise `glare_fade[i] -= fade_step;` (234) but no slot exists, and the draw loop iterates slots only.
Why wrong: when a lamp becomes occluded, leaves the margin, flickers dark (`flashlight_ext_dark`), dies or switches off, its glare disappears in one frame while the 0.1 s fade value decays unused. At an occlusion edge (peeking around a corner) this gives asymmetric strobing: 0.1 s fade-in, instant cut-out, partial fade retained for re-entry. The header says "fade-in", so this may be partly intended, but the decaying state strongly suggests symmetric fading was expected.
Trigger: lamp crossing a wall edge / flicker beam / toggling.
Effect: popping/shimmer instead of a smooth fade.
Suggested fix: persist last slot data (pos, amount, colour) per player and emit a slot while `glare_fade[i] > 0` even when `target==0`; or document fade-in-only and drop the decay asymmetry. Also note `dt==0` (paused/screenshot path) freezes fade at 0, so a newly visible lamp never appears until dt>0.

### [F4] Shader compile failure is permanent; reset does not clear program/attempts; uniform locations unchecked — Severity: Low; Category: error handling / resource lifecycle; Location: lines 87–104
Evidence: `if(flare_compile_attempts >= FLARE_COMPILE_ATTEMPTS) return 0;` and `flashlight_glare_reset()` only memsets fade/`glare_valid`. Lines 94–97 store `glx_uniform_location(...)` results without checking for -1.
Why wrong: three transient failures (e.g. `glx_shader` returns 0 while `glx_version` is still unset on non-ES, per glx.c:659–661) disable glare for the whole session with no log and no recovery on reconnect/map change, where reset is already called. If a uniform location were -1 (renamed/optimised out), `glUniform*` is silently ignored and `flareScale` would keep its default 0 ⇒ division by zero in the fragment shader (`p = (uv-flarePos)/flareScale`) ⇒ NaN flare instead of a clean disable. The cached program is also never invalidated if the GL context were ever recreated.
Trigger: early/transient compile failure; future shader edit; context recreation.
Effect: feature silently absent (or NaN output) until restart.
Suggested fix: in `flashlight_glare_reset()` reset only the attempt count when `flare_program==0` (do not discard a valid program without deleting it, or every map/connection reset leaks/recompiles it; full program/uniform reset belongs on context init), log once on final failure, and treat any -1 uniform location as compile failure.

## Suspected issues / needs runtime test

### [S1] Lamp centre formula is a hybrid of the two lighting positions — Severity: Low; Category: visual alignment; Location: lines 142–144
Evidence: glare `pos = eye + axis*0.45` (x/z), `pos[1] = ey + player_height(p) - 0.25F + ay*0.10F - 0.05F`; lighting.c:1016–1018 uses `eye+net_offset + dir*0.10` for the shading source and lighting.c:1044–1046 adds `dir*0.35` for `remote_flashlights`. So glare matches remote x/z but not remote y (off by `0.35*ay`, up to 0.35 blocks at full pitch, ≈10° at 2 m), matches source y but not source x/z, and ignores `net_offset` (which may already be swapped into eye at render time — main.c:1771 comment). Comment at 141 claims it matches "the light source used for shading", which neither formula fully does.
Test: remote player pitching fully up/down at 1–3 m; check flare centre vs visible lamp/head and vs illuminated spot origin.

### [S2] Flare is elliptical on non-square screens (no aspect correction) — Severity: Low; Category: visual; Location: lines 71–80, 289
Evidence: shader distance is in uv space (`p=(uv-flarePos)/flareScale`) and position is `px/sw, py/sh`; core e⁻¹ radii at 1920×1080 are 34.6 px horizontally vs 19.4 px vertically; ghost axis direction is likewise skewed. The sun flare in main.c uses the same uv-space pattern, so this may be inherited aesthetics, but on ultrawide (32:9) the lamp core is 3.6× wider than tall.
Test: screenshot at 21:9/32:9 vs 4:3, compare with sun flare.

### [S3] Alpha channel is polluted by additive passes — Severity: Low; Category: GL state; Location: lines 82, 281
Evidence: `FLARE_OUT = vec4(flare * flareStrength, 1.0);` with `glBlendFunc(GL_ONE, GL_ONE)` adds 1.0 to destination alpha per pass, saturating framebuffer alpha. Harmless if alpha is never read afterwards; wrong if post-processing, screenshots-with-alpha, or later `DST_ALPHA` blending consume it. (Alpha 1.0 does help pass a legacy alpha test, cf. S7.)
Test: capture framebuffer alpha after glare; check postproc/HUD paths for alpha use. Fix would be alpha 0 plus disabling alpha test in the legacy path.

### [S4] Zero window dimension produces NaN uniform — Severity: Low; Category: edge case; Location: lines 171–172, 214–216, 289
Evidence: if `settings.window_width==0`, `sx` collapses to 0 and passes the margin test, then `px[s]/sw` is 0/0 = NaN passed as `flarePos`; NaN through `exp`/additive blending can poison the whole frame. Negative dimensions are safe (margin interval becomes empty). Upstream, window.c:1267 only assigns drawable size when both >0 and defaults are 800×600, so this needs a config/minimise path that bypasses that guard.
Test: force `window_width=0` via config, minimise/restore during a lit scene. Fix: `if(!(sw>0)||!(sh>0)) return;`

### [S5] Body-view spectating mostly self-cancels; only steep up-pitch (and server id 255 hygiene) remain — Severity: Low; Category: gameplay; Location: lines 186–190, 196–210
Evidence: only `i != local_player_id` is excluded; loop runs all 256 ids (`FLASHLIGHT_PLAYERS 256`, `PLAYERS_MAX = PLAYER_ID_SERVER(255)+1`). Body-view camera sits at the spectated player's eye+height (cameracontroller.c:785–786) while the lamp is 0.45 ahead in x/z and `0.3-0.1*ay` below camera level, so for a unit axis `axis·(camera-lamp) = -0.45 + 0.3*ay + 0.35*ay*ay`: negative for `ay` below ~0.78, hence `beam_term = lens = 0` and `amount = 0` in normal body view — no central blob. Only steep up-pitch (`ay > ~0.78`, ≳52°) makes the dot positive; at `ay=1` the lamp is 0.2 above the camera on the view axis with `cos_theta=1`, so capped strength is possible. Id 255 (server dummy) is excluded only indirectly via connected/alive/team/`flashlight_ext_on(255)`.
Test: body-view spectate a lit player pitching >52° up; send flashlight state for id 255. Fix if reproduced: also exclude the body-view player and `PLAYER_ID_SERVER` explicitly.

### [S6] Single-point occlusion semantics unverified for transparent blocks — Severity: Low; Category: gameplay; Location: lines 148–157
Evidence: any `CAMERA_HITTYPE_BLOCK` hit before `distance-0.08` fully occludes; whether `camera_hit_terrain` treats glass/leaves/water as blocking was not verified. A lamp behind glass would lose glare while remaining visible; a lamp half-covered by a corner pops binary (compounded by F3). The 0.08 short-stop also means cover within 8 cm of the lamp point never occludes.
Test: lamp behind glass pane, leaves, and at a wall corner at several distances.

### [S7] GL state save/restore is incomplete in principle — Severity: Low; Category: GL state; Location: lines 267–307
Evidence: depth/blend/cull/scissor enables, blend func, program and matrices are saved/restored, but blend *equation*, alpha test (legacy), colour mask, depth mask, polygon mode and stencil are neither saved nor set; the pass assumes `GL_FUNC_ADD` and unmasked colour. Cross-file search found `glBlendEquationSeparate` only as a restore in main.c:1732 (equation apparently always default) and no stencil enable anywhere; alpha test is toggled by a glx helper (glx.c:1464–1470) with `GL_GREATER`, which alpha=1.0 passes. So probably safe today, fragile if callers change. Identity-matrix upload (261–265) is also unnecessary for this shader (no matrix uniforms); worse, it and the blend/depth changes happen *before* `glx_use_program` flushes queued 2D work (glx.c:94–99) — see S9.
Test: enable alpha test / non-add equation / colour mask before render in a debug build.

### [S8] Captured matrices are never consumed; camera globals may diverge from capture — Severity: Low; Category: temporal consistency; Location: lines 106–110, 149, 196, 214
Evidence: `glare_valid` stays true after render; a frame that renders without a fresh capture (mode change, skipped capture) reuses stale matrices, while distance/visibility use live `camera_x/y/z` and live player positions. Normal flow is capture main.c:1206 → render main.c:1770 same frame, per flashlight_glare.h contract.
Test: pause/step, map transfer, and viewmodel-heavy frames; look for one-frame flare swimming. Fix: clear `glare_valid` at end of render (consume-once).

### [S9] Queued 2D batch, if any, is flushed under glare's matrices/blend state; entry program 0 is not restored — Severity: Low; Category: GL state / ordering; Location: lines 257–283, 302
Evidence: identity matrices are uploaded (261–265) and depth/cull/scissor disabled with additive blend set (277–281) *before* `glx_use_program(flare_program)` (283); `glx_use_program` flushes the batch2d queue before switching (glx.c:94–99), and `glx_draw_screen_quad` flushes again (glx.c:1425–1427). The batch flush binds the default shader but uploads no MVP (glx.c:1698–1749), so queued programmable quads draw additive/depth-off, and with an identity MVP if the entry program was the default shader (264 overwrote its `u_MVP`); legacy fixed-function queued quads additionally get identity modelview/projection. Exception: entry program 0 makes `matrix_upload` auto-bind the default shader (matrix.c:130–135), flushing the queue safely before the blend changes — but `previous_program` is only captured afterwards (276), so the restore at 302 then binds the default shader, not 0.
Why suspected, not confirmed: queue occupancy at the sole caller is not established — main.c:1767–1773 sets a full-window viewport (so no viewport mismatch there) and calls glare before HUD `render_3D`, after world/postproc program switches that themselves flush.
Test/fix: instrument `batch2d_verts` at glare entry / queue a solid 2D quad immediately before glare in a debug build; fix by flushing the batch and capturing `previous_program` before the identity/state changes (or dropping the identity upload in the programmable path).

## Gameplay / physics / feel risks
- Strength saturation: `dark_adapt` reaches 8 at night (177) and `amount=fmin(sqrt(glow)*peak,1)` (227–228); an in-beam lamp stays at full strength out to ~2.6×`reach` at night (fog permitting), compressing distance cues and risking white-out at close range. Daytime close lamps also cap. Deliberate-looking, but verify against design intent.
- Lens term: `0.05*lens` (210) gives glare even when the cone misses the camera; with a narrow cone aimed ~20° away at night, `glow≈0.4`, strength ≈0.63·peak — a lamp not shining at you still glares strongly. Continuous at the cone edge (no pop), but check intent.
- Fog is horizontal-distance only (207–208): a lamp far above/below with small horizontal offset gets `fog≈1`; only `dist_term` attenuates. Matches a horizontal fog model if that is what the world shader does (not verified).
- Occlusion strobe and top-6 eviction popping: F1/F3. Fade rate itself is frame-rate independent (linear 10/s, dt clamped 0–0.25 s, lines 160–169) — good.
- No physics/collision code in this file; projection y-axis is consistent (bottom-origin pixels ↔ uv), verified by construction at 117–118/289.

## Suggestions (not bugs)
1. Aspect-correct the shader (pass `aspect=sw/sh`, scale `p.x` and ghost axis) if S2 is judged a defect — small uniform + 2 lines; risk: diverges from sun-flare look.
2. Replace full insertion sort of up to 256 slots (each swap moves 7 arrays) with partial selection of top 6, and skip slotting when `amount` is below the 0.001 draw threshold (black/fogged lamps), while still setting `target=1` so fade-in is not delayed when amount later rises — trivial cost saving, low risk.
3. Consume-once capture (`glare_valid=false` on every render exit path) and reset only failed-compile attempts in `flashlight_glare_reset()` — see S8/F4; low effort.
4. Include the header that declares `network_connected`/`network_map_transfer` directly instead of relying on transitive includes (no network header in lines 11–22); check whether `demo.h`/`daytime_weather.h`/`<stdint.h>` are actually needed here before removing anything.
5. Log once when flare shader compilation finally fails, and consider a softer strength curve (e.g. `amount = 1-exp(-strength)`) to reduce the night saturation plateau without changing daytime look much.

## Cross-file checks
- flashlight_ext.h:10,14–15,19–29 — `FLASHLIGHT_PLAYERS 256`; beam fields are `uint8_t reach/cone/red/green/blue/flicker`, so no negative/NaN beam data is possible and peak channel min nonzero is 1/255 (validates lines 195, 203, 206, 221–227).
- player.h:32–37,199 — `PLAYER_ID_SERVER 255`, `PLAYERS_MAX 256`, `TEAM_SPECTATOR 255`: loop bound matches `players[]` size exactly (no OOB); basis for S5.
- flashlight_ext.c:31–33,79–83 — beam lookup bounds-checked; flicker-dark is time-slot based (relevant to F3 popping).
- lighting.c:759,986–993,1002–1046,1023–1030 — same orientation fallback and cone conversion `cone*(PI/512)` as lines 130–137/203 (consistent); lamp position formulas differ (S1).
- camera.c:391–398,426–454,491; camera.h:56–58,74–75; player.c:239–246 — `camera_hit_mask` convention is unnormalised direction + world-unit range (existing caller passes identical form), negative range is guarded inside (so `distance-0.08<0` at lines 150–153 is safe); hit types are only NONE/BLOCK/PLAYER.
- glx.h:27–31,107–188; common.h:55–57 — `GLX_PROGRAMMABLE` is defined exactly when `OPENGL_ES||OPENGL_CORE`, so shader-header branch (41–53) and draw branch (292–300) cannot mismatch in-tree.
- glx.c:94–109,658–666,748–751,1107–1110,1425–1433,1464–1470 — program tracking/flush on switch, `glx_shader` returns 0 when `glx_version` unset (F4), `a_Position` bound to location 0 (ES attribute safe), quad draw invalidates client state, alpha-test helper (S7).
- matrix.c:42–44 — `matrix_load(dst,src)` copies src→dst; capture/save/restore directions (107–108, 258–260, 309–311) are correct.
- main.c:97,1011–1075,1206,1730–1736,1767–1773,1992–1993,2575–2576,2921 — capture/render call sites and once-per-frame contract, sun-flare uv pattern (S2), blend-equation restore before glare (S7), window-size defaults, `dt_float` source.
- window.c:1265–1270 — drawable size assigned to settings only when >0 (mitigates S4). config.c:576–577 — config `xres/yres` via `atoi` (S4 trigger path).
- flashlight_glare.h:6–12 — documented capture/render/reset contract (S8). demo.c:648, network.c:832/2186/2312/2434/2615 — reset called on seek/connect/map changes (F4 recovery point).
- glx.c:94–99,1425–1427,1698–1749; matrix.c:120–155; main.c:1767–1773; cameracontroller.c:785–786 — batch2d flush order and no MVP upload in flush, `matrix_upload` auto-binding the default shader, full-window viewport and glare-before-HUD-3D caller order, body-view camera position (S5, S9).
- Arithmetic checks: core/ghost uv radii and off-screen contributions (F1/F2), 1080p pixel radii (S2), dark-adapt/glow saturation (feel risks), fade duration 0.1 s.

## Coverage statement
Read every line of the file (1–314 of 314, numbered output) and audited each block above. Cross-file verification was limited to the snippets listed; whole other files were not read. Not verified: runtime/visual behaviour (S1–S9 tests), `camera_hit_terrain` block-transparency rules, batch2d queue occupancy at glare entry, framebuffer-alpha consumers, world fog model, `net_offset` swap timing, and performance on real GPUs (F2 magnitudes are analytical). No claim is made about code outside the consulted snippets.

## Verification pass 1
- Source lines re-read: 314; findings checked: 12 (F1–F4, S1–S8); corrections: 5 — (1) S5 body-view central-blob claim disproved by the axis·(camera−lamp) dot product and rewritten to the steep-up-pitch-only case; (2) S7 flush-order sentence corrected (identity/blend changes precede the `glx_use_program` batch flush, not vice versa); (3) F4/Suggestion 3 reset fix corrected to reset only failed-compile attempts when no program exists, not discard a valid program; (4) Suggestion 2 caveat to keep `target=1` when skipping sub-threshold slots; (5) F2 evidence clarified that `d` has no upper bound before the occlusion raycast. Header/coverage/cross-file/coverage-statement references updated consequentially for S5/S9.
- False positives removed/downgraded: S5 original claim (downgraded/narrowed, retained as suspected for ay>~0.78 and id 255).
- Missed findings added: S9 (queued-2D batch flushed under glare matrices/blend state; entry program 0 not restored due to capture after `matrix_upload` auto-bind).
- Coverage fixes: none — coverage table verified to tile 1–314 contiguously with matching block ranges; S9 cross-references added to the 256–281 and 282–301 rows.
- Remaining unverified: runtime/visual behaviour for S1–S9, batch2d queue occupancy at the main.c caller, `camera_hit_terrain` transparency rules, framebuffer-alpha consumers, world fog model, `net_offset`/interpolation swap timing, and real-GPU performance magnitudes for F2.
