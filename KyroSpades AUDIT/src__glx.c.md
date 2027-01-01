# Audit: src/glx.c

- Lines/bytes: 2215 lines, 95962 bytes.
- Role: The renderer's OpenGL abstraction layer across desktop compatibility GL, OpenGL Core, GLES 1.1 and GLES 2.0 (selected by preprocessor). It owns tracked program/uniform state, a programmable default shader with fog/lighting, display-list/VBO mesh upload and draw, client-array state shadowing, streamed 2D helpers, a batched solid-quad path, shader compilation (including GLSL 1.20→3.30 Core source rewriting), and spherical-fog setup/teardown.
- Overall risk verdict: **Moderate-low. No Critical/High CPU-memory bug found** — bounds, caps and validation are unusually thorough in the newer paths. The real risk is GL *state tracking* divergence: remembered default-shader values that are not re-applied on every bind path, legacy client arrays left enabled after a draw, several helpers that stomp caller state without restoring it, and `glx_fog` set even when no fog mode was installed (F11). Almost everything is preprocessor-dependent, so some findings only exist in one build flavour (noted per finding).

## Block-by-block coverage

| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1–38 | Licence, includes | GPL header; stdlib/limits/math/stdio/string, `dlfcn.h` under ES; project headers | OK |
| 39–60 | Globals, frame stats | `glx_version`, `glx_stats` + reset/get, fog/context-version globals, current colour, requested line width | OK; reset flushes batch into new frame (45–49) |
| 61–146 | Program + uniform-location tracking | Direct-mapped 512-entry uniform cache (FNV hash, name ≤47 chars cached), `glx_use_program` (flushes batch on switch), `glx_delete_program` (unbinds + purges cache) | F1 (no setter re-apply on direct bind) |
| 147–302 | Default-shader state + GLSL | Setter statics, uniform locations, quad/line VBO + Core VAO handles, vertex/fragment shader strings (fog, sun/point/spot/flashlight lighting, emissive-alpha marker) | S3, S5 |
| 303–372 | Colour / line width / team colour | Tracked `gles_current_color`, ES1 `dlsym` `glColor4f`, line-width request, team-colour upload to bound program | F1 (team colour), F9 (width), S6 |
| 373–499 | Version detection + `glx_init` | Parses `GL_VERSION`, Core ≥3.3 + profile check (fatal exit), default VAO, compiles default shader, uploads initial uniforms, unbinds | S2 |
| 500–551 | Batch storage + `glx_deinit` | 8192-vert batch arrays; teardown deletes VBOs/program/VAOs, resets trackers | S2 |
| 552–656 | Core shader-source preparation | `glx_replace_all/owned`, `#version` detection, precision stripping, `attribute/varying/texture2D/gl_FragColor` rewriting, prepends `#version 330 core` | F7 |
| 657–777 | `glx_shader` | Compiles vertex/fragment, binds attribs 0–3, links, returns 0 on compile/link failure, deletes shader objects | F7; otherwise careful |
| 778–816 | Explicit-attrib flag, displaylist create | Destroys live object before re-create, legacy list vs VBO allocation, failure leaves inert object | OK (null/uninitialised `x` not checked — Suggestions) |
| 817–838 | Displaylist destroy | Deletes list/VBO, zeroes size/valid | OK |
| 839–992 | Displaylist update | Validates type, `INT_MAX` vertex cap, missing pointers, stride-overflow guard; legacy list recording or VBO orphan + per-attribute `glBufferSubData` | F8 |
| 993–1110 | Client-array shadow | `cs_trusted/cs_synced/cs_arrays`, enable/disable diffing, `cs_bind`, begin/end/invalidate scope API | F3, S4 |
| 1111–1267 | Displaylist draw | Batch flush, type check; legacy `glCallList`, explicit-attrib programmable path (uniforms forced per mesh), client-array path | F2, F3, S5 |
| 1268–1342 | Default-shader setters | `glx_use_default_shader` + pending texcoord-scale/alpha-cutoff/light-scale setters and draw-state setter | F1, F2 |
| 1343–1453 | Quad/line VBOs, screen quad | Lazy fullscreen-quad VBO (+own VAO in Core with binding restore), line-quad VBO, `glx_draw_screen_quad` | S7 |
| 1454–1475 | Alpha test | Programmable: remembered cutoff; fixed: `GL_ALPHA_TEST`; Core without shader: no-op | S8 |
| 1476–1521 | `glx_draw_vertices_3d` | Streamed VBO on default shader, else client-array draw with `INT_MAX` check | F4, F8, F10 |
| 1522–1601 | `glx_draw_line_2d` | Streamed line; Core expands wide lines to triangles; fixed path saves/restores texture enable | F2, F9, F10 |
| 1602–1688 | `glx_draw_ring_segment_2d` | Finite/range validation, steps capped at 1024, static vertex buffer, triangle strip | F9 |
| 1689–1808 | Batch2D flush/enable | Programmable: uploads pos+colour, forces white team tint, restores program/tint; fixed: neutralises current colour, desktop `glPush/PopClientAttrib` | F10, S4, S8 |
| 1809–1841 | Colour byte + `batch2d_add_quad` | NaN-safe clamped colour conversion, flush-on-full, two triangles per quad | OK |
| 1842–1913 | `glx_draw_quad_2d` | Batched append or immediate streamed/fixed/immediate-mode quad | F2, F10 |
| 1914–2014 | `glx_draw_gradient_quad_2d` | 4-vertex strip with per-vertex colour; ES1 fixed fallback; desktop immediate quad | F5, F10 |
| 2015–2215 | Spherical fog enable/disable | Mode tracking (texgen / lighting-spot / ES-fixed / shader), render-distance guard, per-flavour setup and teardown | F6, F9, F11, S1 |

## Confirmed bugs

### [F1] Pending default-shader values are lost when the default program is bound directly, and team colour is never re-applied — Severity: Medium; Category: GL state tracking / silently-not-working feature; Location: 94–101, 350–372, 1273–1342

Evidence:
```c
void glx_use_program(unsigned int program) {          /* 94 */
        if(glx_bound_program == (GLuint)program) return;
        glx_batch2d_flush();
        glUseProgram((GLuint)program);               /* no setter re-apply */
        glx_bound_program = (GLuint)program;
}
static void glx_shader_setters_apply(void) { ... }   /* 1273: only texcoord/alpha/light */
void glx_use_default_shader(void) {                  /* 1282: the only apply site */
        ...
        if(glx_shader_setters_applied_to != (GLuint)default_shader)
                glx_shader_setters_apply();
}
```
Why wrong: the design at 153–166 remembers setter values requested while another program is bound and re-applies them "the next time the default shader is bound" — but that only happens via `glx_use_default_shader()`. Binding the same program through the equally public `glx_use_program(glx_default_shader_program())`, or restoring a saved previous program that happens to be the default (a pattern used by camera/lighting/post-process code), skips the apply entirely. Worse, each individual setter marks *all* values applied: at 1311–1313 (and twins 1323–1325, 1335–1337) a setter called while the default is bound uploads only its own uniform yet sets `glx_shader_setters_applied_to = default_shader`, so other still-pending values are now considered applied and will never be pushed. Finally `default_team_color` (354–368) is only uploaded if a program is bound at call time and is absent from `glx_shader_setters_apply()`, so a team colour set while program 0 or a custom program is bound never reaches the default shader on the next bind (the batch flush at 1742 restores it, but mesh draws do not).

Trigger: bind custom program → `glx_default_shader_set_alpha_cutoff(0.5)` (pending) → restore default via `glx_use_program(previous)` → draw. Or: pending texcoord+alpha while custom bound → direct-bind default → call only `glx_default_shader_set_light_scale()` → texcoord/alpha permanently stale.

Effect: alpha-tested foliage/particles drawn without cutoff (halos), wrong texcoord scaling, wrong light scale, or wrong team tint, depending on bind order — order-dependent visual bugs that disappear when a different code path happens to call `glx_use_default_shader()`.

Suggested fix: apply pending state inside `glx_use_program()` whenever the target is `default_shader` (needs a forward declaration, since `default_shader` is declared at 151, after `glx_use_program`), include team colour in the apply set, and replace the single `applied_to` flag with a per-value dirty mask that setters only clear for the value they actually uploaded.

### [F2] Draw paths force `u_TexCoordScale = 1` without updating the remembered value — Severity: Low; Category: GL state tracking; Location: 1201–1203, 1303–1304, 1565, 1656, 1869 vs 1308–1318

Evidence: `glUniform1f(loc_u_TexCoordScale, 1.0F);` in displaylist draw (1202, comment "Font rendering can change this"), in `glx_default_shader_set_draw_state` (1304), line (1565), ring (1656) and quad (1869) helpers — none updates `glx_shader_texcoord_scale` or clears `glx_shader_setters_applied_to`.

Why wrong: after any of these, the uniform (1.0) and the remembered request (say 0.5) disagree, and because `applied_to == default_shader`, `glx_use_default_shader()` will not re-apply the remembered value. The setter API therefore does not have the "remembered across switches" semantics its own comment promises. (Cross-check: the one in-tree setter caller found, font.c:389, sets 1.0 explicitly, so current in-game impact may be nil — hence Low — but the mechanism is broken for any non-1.0 user.)

Trigger: set texcoord scale 0.5 → draw one mesh/line/quad → draw textured geometry expecting 0.5.

Effect: wrong texture sub-rectangle (atlas bleeding / stretched glyphs) until the setter is called again.

Suggested fix: route the forced 1.0 through the remembered state (set `glx_shader_texcoord_scale = 1.0F` too), or save/restore the uniform around the draw, or clear `applied_to` so the next `glx_use_default_shader()` re-applies.

### [F3] Legacy display-list draw leaves client arrays enabled, and the scope API cannot release them — Severity: Medium; Category: GL state not restored; Location: 1120–1133, 1093–1105 (legacy path: non-`GLX_PROGRAMMABLE` desktop / forced display lists)

Evidence:
```c
glx_client_state_invalidate();
if(x->has_texcoord) {
        glEnableClientState(GL_TEXTURE_COORD_ARRAY);
        glx_stats_draw(); glCallList(x->legacy);
        glDisableClientState(GL_TEXTURE_COORD_ARRAY);   /* only texcoord released */
} else { glx_stats_draw(); glCallList(x->legacy); }
```
Why wrong: the compiled list itself issues `glEnableClientState` for vertex and (per flags) colour/normal/texcoord (896–902). Replaying it therefore leaves vertex/colour/normal arrays enabled with the pointers recorded at compile time; the draw path only releases texcoord. The update path's comment at 922–923 shows the authors knew "glCallList re-issues the pointer/enable commands but not the disables" — but the matching release was only implemented on the compile side. It also cannot be cleaned up by the scope API: `glx_client_state_begin()` zeroes `cs_arrays` (1096) without disabling anything, the legacy draw never sets `cs_arrays` bits, so `glx_client_state_end()`'s `cs_release()` disables nothing. If `has_texcoord` is false, a texcoord array enabled by an earlier draw also stays enabled *during* this draw.

Trigger: legacy/forced-displaylist build → draw a chunk mesh inside `glx_client_state_begin/end` → draw HUD/texture geometry that enables only some arrays.

Effect: stale colour/normal/texcoord arrays (pointing at tesselator client memory that may be freed/reused) are read by later `glDrawArrays` calls — wrong colours, garbage texturing, or driver-side faults. In the programmable builds this path is compiled out, hence Medium not High.

Suggested fix: after `glCallList`, disable exactly the arrays the list enabled (vertex always; colour/normal/texcoord per flags), and disable texcoord before the call when `!has_texcoord`. Alternatively record the enabled set in `cs_arrays` so `cs_release()` can release it.

### [F4] `glx_draw_vertices_3d` fixed-function path does not disable texturing — Severity: Low; Category: GL state / visual; Location: 1500–1515

Evidence: the fixed path disables texcoord/colour/normal client arrays (1503–1505) and draws, but unlike line (1579–1590), quad (1885–1895), ring (1667–1677), gradient and batch flush, it never touches `GL_TEXTURE_2D` enable.

Why wrong: with texturing left enabled and the texcoord array disabled, fixed-function sampling uses the constant current texcoord, so the "solid colour" outline geometry is multiplied by whatever texel that hits. The programmable path explicitly sets texture-enabled 0 (1485), so behaviour differs by build.

Trigger: legacy/ES1 build, texture unit 0 enabled (normal after terrain/HUD textured draws), then draw block-outline cubes (callers main.c:1413, player.c:1460/1472/1821).

Effect: outline/selection boxes tinted or darkened by an arbitrary texel instead of the current colour.

Suggested fix: mirror the line helper: save `glIsEnabled(GL_TEXTURE_2D)`, disable, restore after the draw.

### [F5] Gradient quad mutates current colour only on desktop — Severity: Low; Category: cross-build inconsistency / visual; Location: 1939–1973, 1976–1992, 1994–2013

Evidence: Desktop immediate path calls `glColor3f` (2002–2008), which via the common.h macro (`common.h:67`) updates tracked `gles_current_color`, ending on the top colour (r1,g1,b1) at 2008; programmable and ES1 paths leave the tracked colour untouched. (Correction: the ES1 colour array at 1985–1988 does *not* multiply the current colour — an enabled colour array replaces it per-vertex — so the gradient itself is colour-absolute on ES1; the batch-flush comment at 1755–1756 claiming multiplication is wrong, though its save/neutralise/restore is harmless.)

Why wrong: the same API leaves different current-colour state per build — preserved on programmable/ES1, overwritten with the gradient's top colour on desktop compat. Sole caller found is the sky gradient (main.c:1267).

Trigger: desktop-compat build, draw the sky gradient, then draw geometry that assumes the pre-gradient current colour is still set.

Effect: colour leak into the next draw on desktop only, if a caller assumed colour preservation (as the other builds provide).

Suggested fix: decide one current-colour contract and apply it in all branches — e.g. save/restore the tracked colour around the desktop immediate path.

### [F6] Spherical-fog teardown does not restore what setup changed — Severity: Low; Category: GL state not restored; Location: 2072–2120, 2123–2155 vs 2182–2212

Evidence: texgen setup changes texture-unit-1 env colour/mode, binds `texture_gradient` and permanently sets its wrap modes to `GL_CLAMP_TO_EDGE` (2082–2084), and sets light-model ambient from sunlight scale (2075–2077); teardown (2182–2191) restores ambient to a hardcoded `0.2`, env mode to modulate, unbinds and disables — but not env colour, wrap modes, the previous unit-1 binding, or the previous active texture (forces unit 0). Lighting/ES setup sets `GL_LIGHT1` position/direction/diffuse/ambient/spot params, colour-material mode and `glNormal3f(0,1,0)` (2105–2119, 2132–2149); teardown only disables the enables and hardcodes ambient `0.2` (2192–2197, 2200–2207), leaving light params, colour-material mode and current normal behind.

Why wrong: any later fixed-function lighting/texgen user inherits fog's parameters; the gradient texture's wrap mode is mutated for the rest of the session. The hardcoded ambient also overrides whatever the rest of the renderer had set (setup itself used a sunlight-scaled value).

Trigger: legacy/ES1 build, fog on for terrain, then any other lit/textured pass.

Effect: subtle lighting/ambient shifts and texture-edge differences outside the fog pass; hard to attribute.

Suggested fix: snapshot and restore ambient, env colour/mode, unit-1 binding/active texture and colour-material mode; don't rewrite the shared gradient texture's wrap state per enable (set it once at texture creation, or restore it).

### [F7] Core shader-source rewriting is naive substring replacement — Severity: Low; Category: portability / silently-disabled feature; Location: 556–655

Evidence: `glx_replace_owned(&prepared, "attribute", "in")`, `"varying"`, `"texture2D" → "texture"`, `"gl_FragColor" → "core_FragColor"` (632–635) replace every substring occurrence, including inside comments, string literals and longer identifiers. `glx_starts_with_version_directive` (603–610) only recognises `#` as the very first byte.

Why wrong / triggers: substring renames are not uniformly invalid — `texture2DProj`→`textureProj` is actually the correct Core name and renames inside comments are harmless — but an identifier containing `varying` (e.g. `my_varying_thing`) is renamed to `my_out_thing` in the vertex shader and `my_in_thing` in the fragment shader, so the stages no longer link, and a uniform/attribute name containing `attribute`/`varying`/`texture2D` is renamed in the shader only, so host-side location lookups by the original name silently fail; a shader with leading whitespace/comment before `#version 330 core` is not recognised, gets a second `#version` prepended (639–652) and fails to compile; a `#version 100` ES-style shader is passed through unchanged and also fails in Core. Precision stripping only matches the exact strings `precision {mediump,highp,lowp} float;` (624–626) — other spacing or `precision mediump int;` survives into Core. Since `glx_shader` returns 0 on failure, the affected feature (post-process, lighting, flare…) silently disables/falls back rather than crashing — hence Low — but the failure mode is invisible except in the log.

Suggested fix: token-boundary-aware replacement (word characters on both sides), skip `//` and `/* */` comments, detect a version directive after leading whitespace/comments, and log which transformation path was taken on compile failure.

### [F8] GL allocation failure is ignored and recorded as success; programmable vertex-count path lacks the fixed path's cap — Severity: Low; Category: ignored errors / overflow; Location: 946–986, 1490–1494 vs 1506–1509

Evidence:
```c
glBufferData(GL_ARRAY_BUFFER, required_bytes, NULL, GL_DYNAMIC_DRAW);
x->buffer_size = required_bytes;                 /* 955-956: set unconditionally */
...
glBufferSubData(GL_ARRAY_BUFFER, 0, x->size * len_vertex, vertex);
```
and `glBufferData(..., count * 3 * sizeof(float), ...)` / `glDrawArrays(mode, 0, (GLsizei)count)` (1490/1494) with no `count > INT_MAX` check, while the fixed branch of the same function has one (1506).

Why wrong: if `glBufferData` fails with `GL_OUT_OF_MEMORY`/`GL_INVALID_VALUE` (including `required_bytes` exceeding `GLsizeiptr` range on 32-bit, which the `SIZE_MAX/stride` guard at 940 does not prevent), `buffer_size` still claims the space exists and subsequent `glBufferSubData`/draws operate on a smaller or empty store — undefined rendering, and the object never retries growth because `grow_buffer` is now false. A huge `count` in the programmable path wraps the byte size and truncates to a negative `GLsizei`. In-tree callers use tiny counts (24/36/6) and chunk-sized meshes, so this needs OOM or a hostile/future caller — hence Low.

Suggested fix: check `glGetError()` (or at least cap `required_bytes` at `PTRDIFF_MAX`) after allocation and only then update `buffer_size`, zeroing `size` on failure; apply the same `INT_MAX` cap before the programmable branch.

### [F9] Finite-but-extreme inputs still produce Inf/NaN in ring, fog and line-width math — Severity: Low; Category: edge cases; Location: 1633/1682, 2040–2055/2088–2092, 338–347/1538–1541

Evidence: ring validates `isfinite` on all inputs (1604–1609) but then computes `start_angle + (end_angle - start_angle) * i / steps` — with `start=-1e38, end=1e38` the difference is Inf, and even same-sign large angles overflow when multiplied by `i`, giving `sinf(Inf)=NaN` vertices. Fog accepts any finite positive `render_distance` (2040) and uploads `1.0F / settings.render_distance` — a subnormal-tiny distance yields Inf fog density (and `0 * Inf = NaN` fog factor at the camera XZ in the shader, line 220). `glx_set_line_width` stores `fmaxf(width,1)` with no upper clamp: `Inf` is stored verbatim, `glLineWidth(Inf)` is invalid on non-Core, and Core wide-line expansion computes Inf `px/py` from it (NaN where the dx/dy component is zero). (The comment at 1536–1538 is also backwards: `hypotf` is precisely the overflow-avoiding form; `sqrtf(dx*dx+dy*dy)` is the one that overflows. The code is right, the comment is wrong.)

Effect: NaN vertices (geometry vanishes), full-screen NaN/white fog, or vanished wide lines, from config/caller values that pass the file's own validation.

Suggested fix: compute ring angle as `start + (end-start) * (i/(float)steps)` with the ratio first and/or clamp angle span; require `render_distance` above a sane floor (e.g. `>= 1.0F`) before reciprocating; clamp line width to a finite maximum (ideally `GL_ALIASED_LINE_WIDTH_RANGE`).

### [F10] 2D/streamed helpers stomp caller GL state without restoring it — Severity: Low; Category: GL state not restored; Location: 1483–1497, 1552–1572, 1642–1662, 1698–1801, 1851–1876, 1939–1973

Evidence (representative): programmable line/quad/ring/gradient/vertices helpers force-bind the default shader and never restore the previous program (contrast batch flush, which restores at 1708/1749), bind their VBO then bind 0 rather than the previous `GL_ARRAY_BUFFER`, and disable attrib 0 (batch/gradient also 1, screen quad 2) without regard to prior enable state, while leaving attribs they don't use (2/3) as found. Fixed-function branches disable texcoord/colour/normal client arrays and clobber pointers/buffer binding, restoring only texture enable; the ES batch-flush path (1771–1789) likewise doesn't restore tex/normal enables, pointers or binding (desktop is protected by `glPushClientAttrib`).

Why wrong: correctness currently depends on every caller re-establishing program/buffer/attrib state after each helper — an undocumented contract that the batch path itself doesn't follow. A custom-shader pass that draws a helper mid-pass, or relies on a bound VBO/attrib layout, breaks silently.

Effect: wrong-program draws, missing attributes, or geometry read from the wrong buffer, appearing only when call order changes.

Suggested fix: pick one contract — either document "helpers own program/buffer/attrib state" in glx.h, or save/restore program + array-buffer binding (and attrib enables in Core) like batch flush and the screen-quad VAO path already do.

### [F11] `glx_fog` is set even when no fog was installed, and other consumers reciprocate the unguarded distance — Severity: Low; Category: GL state tracking / NaN-Inf; Location: 2040–2049, 2050–2060, 2166 vs 2214

Evidence: `glx_enable_sphericalfog()` guards its own uploads with `have_distance = isfinite(settings.render_distance) && settings.render_distance > 0.0F` (2040) and only records `GLX_FOG_MODE_SHADER` when `have_distance` (2058–2059, 2068–2069, 2162–2163); with an invalid distance, or no `default_shader` in the Core branch (2051), no fog mode is installed at all. Yet line 2166 unconditionally sets `glx_fog = 1`. Cross-file grep: `model.c:1002` and `model.c:1056` compute `glx_fog ? 1.0F / settings.render_distance : 0.0F` with no validity guard (lighting.c:1369/1484 and water.c:1443 guard only `> 0.0F`).

Why wrong: the flag therefore does not mean "fog is installed" — exactly the case the in-file guard was written to neutralise (bogus Inf uniform, comment 2037–2039) is reintroduced in model-shader fog density: render_distance 0 → Inf, negative → negative density, NaN → NaN, while the default shader correctly got fog distance 0.

Trigger: config/spectator fog distance set to 0, negative or NaN (or Core default shader missing), then `glx_enable_sphericalfog()` followed by a model draw.

Effect: model fog factor Inf/NaN/negative (models fully fog-coloured or NaN-shaded) while terrain is unfogged — inconsistent fog between passes. Needs an invalid config value, hence Low (cf. F9 for tiny-positive distances).

Suggested fix: set `glx_fog = 1` only when a mode was actually installed (`glx_fog_mode_installed != GLX_FOG_MODE_NONE`), and apply the same finite-positive guard at the model.c reciprocal sites.

## Suspected issues / needs runtime test

### [S1] Fog enable overwrites the installed-mode record before teardown — Severity: Low (suspected); Location: 2032–2033, 2169–2214
`glx_enable_sphericalfog()` sets `glx_fog_mode_installed = NONE` first. If enable is called twice without disable and `settings.smooth_fog` (or render-distance validity) changed between calls, the first mode's texgen/lighting state is orphaned and disable only undoes the second. In-tree callers appear paired (main.c:1282/1458, 1463/1490; player.c:1688/1748), so this needs a settings-toggle-mid-pass test: flip smooth fog while fog is installed, disable, and check texture-gen/lighting enables. Fix: if a mode is already installed, disable it first or early-return.

### [S2] Init/deinit are not safely repeatable; several statics survive deinit — Severity: Low (suspected); Location: 394–499, 510–551
A second `glx_init()` without deinit leaks/overwrites `default_shader`, `default_vao` (and leaves `quad_vbo/line_quad_vbo/batch2d_vbo/quad_vao` pointing at the old context's objects, so `glx_ensure_quad_vbo` early-returns with stale IDs). `glx_deinit()` does not reset `loc_u_*`, `default_team_color`, texcoord/light-scale statics, `glx_fog`/fog mode/warned flag, current colour, version globals or `cs_arrays` (invalidate only clears trusted/synced), and does not release enabled client/attrib arrays before deleting their buffers. Callers found call init once (main.c:1963) and deinit once at shutdown (main.c:2361), so this matters only for context recreation / renderer restart. Test: init→deinit→init in one process and draw HUD + mesh + fog. Fix: make init idempotent (deinit first) and reset the full static set in deinit.

### [S3] Default-shader GLSL has undefined-behaviour corners — Severity: Low (suspected); Location: 219, 251–252, 268–270, 285–292, 296–297
`normalize()` of a zero normal (mesh normal bytes 0,0,0, or degenerate model matrix) or zero sun/flashlight direction yields NaN light that propagates to `gl_FragColor`, even multiplied by a zero intensity (`0 * NaN`). `smoothstep(edge, mix(edge,1,0.15), x)` is undefined when the cone cosine `edge >= 1`. Normal transform uses `u_Model` directly, so non-uniform model scale skews lighting. Fragment `mediump` varying world position may band fog/light on large maps on mobile GPUs. Test: zero-normal mesh, cone cosine exactly 1, flashlight direction zero with `w>=0`, large-coordinate map on an ES2 device. Fix: guard lengths with `max(len, epsilon)`-style safe normalize, clamp cone edge below 1.

### [S4] Programmable batch flush doesn't invalidate the client-array shadow — Severity: Low (suspected, possibly unreachable); Location: 1706–1751 vs 1799–1801
The fixed flush path calls `glx_client_state_invalidate()`; the programmable path returns early without it, yet disables attribs 0/1 and unbinds the buffer. In a single configuration this looks unreachable (client-array draw and programmable flush require opposite `programmable_active && default_shader` outcomes), but a mid-scope change of that condition (shader deleted, version globals changed) would make `cs_bind` skip enables it believes are already on. Test only if such a transition is ever introduced. Fix: invalidate in both paths for symmetry.

### [S5] Core displaylist draw ignores `settings.dynamic_lights` — Severity: Low (suspected); Location: 1217–1225
Non-Core: `u_LightingEnabled = has_normal && settings.dynamic_lights`. Core: `has_normal` alone, so sun/ambient shading (initialised at 464–466) stays on for normal-bearing meshes even with dynamic lights off. May be intentional (Core has no fixed-function fallback shading), but it makes the setting's effect build-dependent. Test: toggle dynamic lights in Core vs compat and compare model/terrain shading. 

### [S6] ES1 `glColor4f` dlsym failure is cached forever — Severity: Low (suspected); Location: 311–322
`resolved = 1` is set even when `dlsym(RTLD_DEFAULT, "glColor4f")` returns NULL (e.g. first call before the GLES library is loaded/interposed), after which real colour is never applied for the session while tracked colour updates normally — everything draws in the initial colour. Test on the ES1 target by logging the resolved pointer on first call. Fix: only cache success, or resolve in `glx_init`.

### [S7] Core helpers assume the renderer's VAO is current; quad-VAO recreation can restore a deleted binding — Severity: Low (suspected); Location: 1344–1399, 1412–1451, and all attrib-setting draws
Displaylist/helper draws write attrib pointers/enables into whatever VAO is bound; only the screen quad saves/restores VAO + array buffer. If any other subsystem binds its own VAO and then a mesh/helper draws, that VAO is corrupted. Separately, `glx_ensure_quad_vbo` deletes `quad_vao/quad_vbo` when only one exists and then restores `previous_vao/previous_array_buffer` — if the previous binding was the just-deleted object, restoring binds a deleted VAO name (invalid) or resurrects a buffer name. Test: bind a foreign VAO, draw a mesh, check the foreign VAO's attribs. Fix: explicitly bind `default_vao` in Core draws (or save/restore), and don't restore bindings that were just deleted.

### [S8] 2D batch/helpers inherit alpha-cutoff and fog from the world pass — Severity: Low (suspected); Location: 1698–1751, 1522–2014
Batch flush sets vertex-colour/no-texture/no-lighting and white team tint, but not alpha cutoff or fog distance; line/quad/ring/gradient likewise. If a caller leaves alpha test on (particle.c:578, player.c:2148 set it, but also clear it) or fog installed, HUD quads can be discarded or fogged by their screen-space XZ distance from the camera. Current call order (fog disabled before HUD in main) likely masks this. Test: enable alpha cutoff 0.5, draw a translucent batched quad without clearing. Fix: batch/HUD helpers save, zero and restore `u_AlphaCutoff`/`u_FogDist`, or document the precondition.

## Gameplay / physics / feel risks

No gameplay/physics simulation lives in this file. Visual-feel risks are the state bugs above: F1/F2 (order-dependent alpha cutoff, texcoord scale, team tint), F3 (legacy-build chunk/HUD colour corruption), F4 (outline tinting), F5 (desktop colour leak), F6/F11/S1 (fog state/flag leaking into other passes), S5 (build-dependent lighting toggle), S8 (HUD discarded/fogged if pass order changes). By design, shader/texgen fog distance uses horizontal XZ distance only (220, 2087–2092), so looking straight up/down or at tall structures fogs less than true spherical distance — consistent across modes, noted as feel, not a bug. The emissive marker (vertex alpha in (0.995, 0.9995), line 296) means a legitimately near-opaque vertex colour of alpha 254/255 renders unlit at 1.25× — intentional per comment, but any other producer of alpha-254 vertices will glow.

## Suggestions (not bugs)

1. **Per-value dirty mask for default-shader setters** (with F1 fix): removes the whole class of "applied" bookkeeping errors; low effort, low risk.
2. **Cache forced uniforms in displaylist draw**: it uploads up to 5 uniforms + 8 attrib calls per mesh every draw (1150–1241) even when unchanged; a small last-value cache (invalidated on program switch) cuts hot-path driver calls for chunk rendering. Medium effort, needs care with F1 state.
3. **Interleave batch2D pos+colour** into one array so flush is one `glBufferData` instead of alloc + 2 `glBufferSubData` (1727–1730); similarly consider batching line/quad helpers, which currently upload a VBO per primitive. Medium effort.
4. **Shrink/orphan displaylist buffers at required size when much smaller** than `buffer_size` (957–967 always orphans at full old size): avoids retaining peak chunk allocations. Low effort.
5. **Count stats only when a draw is actually issued**: ring/quad/gradient increment `draw_calls` before VBO/program failure returns (1625, 1849, 1923), inflating frame stats. Low effort.
6. **Assert/guard null displaylist pointers** in create/destroy/update/draw and document that `x` must be zero-initialised before first create (793 dereferences `x->valid`). Low effort.
7. **Dynamic shader info-log size** via `GL_INFO_LOG_LENGTH` instead of fixed 1024 (699–702 etc.), and include the prepared source on Core compile failure to make F7 diagnosable. Low effort.
8. **Clamp/validate setter inputs**: texcoord scale, team colour and current colour accept NaN/Inf verbatim (306–310, 350–356, 1309); a finite-check at the API boundary prevents NaN poisoning of later draws. Low effort. Also fix the inverted `hypotf` comment (1536–1538).

## Cross-file checks

One batched grep over `src/` (hits capped per pattern) consulted:
- `glx.h` key lines (27–29, 47–52, 61–83, 104–125, 135–161, 177–192): `GLX_PROGRAMMABLE` is auto-defined for ES/Core; batch contract ("every other draw entry point flushes first"); client-state scope contract; stats inline counters. Full struct definition of `glx_displaylist` was not printed by the capped grep — field types inferred from use in glx.c only.
- `common.h` 55–69: `glColor4f/3f/3ub/4ub` macros route to `glx_set_color4f` (relevant to F5, batch fixed path).
- No direct `glUseProgram`/`glDeleteProgram` outside glx.c — program tracker cannot be bypassed that way; but `glx_use_program(previous_program)` restore patterns exist (camera.c:751, lighting.c:660/1340/1505, main.c:982), supporting F1.
- `chunk.c` 368–414: client-state begin/end scopes around chunk draws (F3/S4); `tesselator.c` 258–276: displaylist updates with `quad_count*4` and `quad_count*6` variants (quad vs triangle emission is compile-time consistent with draw mode).
- `hud.c` 1775–2420, `font.c` 385–389/527–540: batch enable/flush usage, font sets texcoord scale 1.0 explicitly (F2 impact), font flushes batch.
- `main.c` 1267 (sole gradient caller, F5), 1282/1458/1463/1490 (paired fog enable/disable, S1), 1413 + `player.c` 1460/1472/1821 (vertices_3d counts 24/36/6, F8), 1963/2361 (single init/deinit, S2); `particle.c` 578/584, `player.c` 2148/2150 (paired alpha test, S8).
- `lighting.c` 1369/1484: other programs read `glx_fog` + `1/render_distance` (fog flag semantics); `config.h:45` render_distance is float, `map.h:30`/`map.c:51` map_size_y is int (default 64); no clamp on render_distance seen in capped hits (F9).
- `duststorm.c` 636/780: team colour set to white under `GLX_PROGRAMMABLE` (F1).

## Coverage statement

Read every line of `src/glx.c`: lines 1–1600 and 1601–2215 in two numbered chunks (2215 lines total), plus the single batched cross-file grep described above. Not verified: behaviour under each preprocessor combination at runtime (desktop compat / Core / GLES1 / GLES2 — findings are labelled by flavour from code inspection only); the full text of `glx.h`/`common.h` beyond the grep-surfaced lines; caller patterns beyond the per-pattern hit caps (e.g. all texcoord-scale/team-colour/`set_draw_state` callers, any foreign VAO binding, config-file validation of render_distance/line width); GPU/driver-specific behaviour for undefined GLSL (S3) and deleted-object bindings (S7); and whether `matrix_upload()`/`fog_color_render()` have side effects beyond their signatures. No claim is made about files other than glx.c beyond the snippets listed.

## Verification pass 1
- Source lines re-read: 2215 (1–1600 and 1601–2215); findings checked: 18 (F1–F10, S1–S8), plus suggestions and coverage table.
- Coverage fixes: none to ranges — table already tiles 1–2215 contiguously with matching blocks; added F11 to the 2015–2215 row and updated header/gameplay mentions for consistency.
- Corrections: (1) F5 narrowed — ES1 colour array replaces, not multiplies, current colour (batch-flush comment 1755–1756 is likewise wrong but harmless), and desktop gradient ends on the top colour (2008), not the bottom; title/evidence/trigger/effect/fix rewritten accordingly, severity unchanged at Low. (2) F7 examples corrected — `texture2DProj`→`textureProj` is valid Core GLSL and comment renames are harmless; the real breakage is vertex/fragment `varying`-substring rename mismatch and shader-only renames breaking host location lookups. (3) F9 wording — Inf line width yields Inf `px/py`, NaN only for a zero dx/dy component. Cross-file spot-checks confirmed: common.h:66–69 colour macros, font.c:389 sole texcoord-scale caller (1.0), previous-program restores (camera.c:751, flashlight_glare.c:302, player.c:1825), sole gradient caller main.c:1267, paired fog/alpha-test/init-deinit callers, foreign VAO in shadow.c:337/361 (restored), model.c:1002/1056 unguarded fog reciprocal.
- False positives removed/downgraded: F5's ES1 `gradient × current_colour` half removed (see correction 1); no whole finding removed. S4 kept as written — it already labels itself possibly unreachable under stable configuration.
- Missed findings added: F11 (`glx_fog=1` at 2166 even when no fog mode installed / invalid render distance, reintroducing Inf/NaN reciprocal in model.c consumers).
- Promoted: none. Downgraded: F5 (scope narrowed, severity unchanged).
- Remaining unverified: runtime behaviour per preprocessor flavour (compat/Core/GLES1/GLES2), driver handling of undefined GLSL (S3) and deleted-object bindings (S7), whether invalid render_distance is reachable from config validation outside glx.c (F9/F11 trigger), and caller patterns beyond the grep hit caps.
