# Audit: src/postprocess.c
- Lines/bytes: 185 lines, 7932 bytes.
- Role: Owns a singleton desktop-GL multisampled scene FBO (color+depth renderbuffers) so the world can be rendered with MSAA into an off-screen target, then blitted/resolved into the existing single-sampled post-process FBO for flare/outlines. On OpenGL ES all entry points are no-op stubs returning 0. Configuration is cached (success and failure) because the caller repeats it per frame.
- Overall risk verdict: Generally careful — partial-generation cleanup, completeness-checked fallback to single-sample, failure caching to avoid per-frame allocation retries, and binding restoration on the main configure path are all present, and the hardcoded formats match the current caller. No Critical/High issues (5 confirmed: 1 Medium, 4 Low; 5 suspected). Main risks are a potentially expensive/OOM-prone allocation retry loop at large sizes/sample counts, incomplete GL binding-state preservation on secondary paths, silent unsupported-configuration fallback, GL error-queue pollution from deliberately failing storage attempts, and several latent resolve/context contracts that the current caller happens to satisfy.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-18 | License header | GPL notice | OK |
| 19-27 | Includes | math/stdlib/string, common.h, glx.h, postprocess.h | OK; unused includes, Suggestion 3 |
| 28-46 | Desktop guard + `scene_msaa` state | Singleton FBO/RB ids, requested/actual config, failed-config cache | OK design; S1, S3, S4 |
| 47-50 | `postprocess_msaa_target` | Returns current MSAA FBO id or 0 | OK; ownership undocumented, S3 |
| 51-60 | `postprocess_msaa_reset` | Deletes FBO/RBs if nonzero, zeroes all state (idempotent) | F1 (binding), S3 |
| 61-65 | `postprocess_msaa_config_matches` | Compares requested samples/size/format | OK |
| 66-81 | `postprocess_msaa_configure` validation/cache | Maps GL_RGBA→GL_RGBA8, rejects samples<=1/bad size/GL<3, success-cache and failed-cache hits | F1, F2, S1 |
| 82-102 | Configure: preserve bindings, reset old, cap samples, generate objects | Saves draw-FBO/RB bindings, deletes old target, `min(requested, GL_MAX_SAMPLES)`, gens FBO+2 RBs | F1 (read binding), F3 |
| 103-133 | Configure: attach + retry loop + success | Attaches RBs, tries sample counts candidate..2, completeness check, records config, restores bindings | F3, F4, F5 |
| 134-145 | Configure: failure fallback | Warns, restores bindings, resets, records failed config, returns 0 | OK fallback; F5, S1 |
| 146-158 | `postprocess_msaa_resolve` | Guards null/low-sample, blits color+depth MSAA→resolve FBO, leaves resolve bound for read+draw | S2 |
| 159-181 | OpenGL ES stubs | configure/target return 0, resolve/reset no-op | F2, Suggestion 2 |
| 182-185 | `postprocess_deinit` | Delegates to reset (stub on ES) | OK; S3 |

## Confirmed bugs
### [F1] GL binding state is not preserved on all paths — Severity: Low; Category: GL/resource state
- Location: lines 52-60, 72-75, 87-92, 105, 128-129, 137-138.
- Evidence: early exit `postprocess_msaa_reset(); return 0;` (73-74) runs with no binding save; reset deletes objects unconditionally (53-58). Main path saves only `GL_FRAMEBUFFER_BINDING` (87), then binds `GL_FRAMEBUFFER` (105), which sets both read and draw bindings, and restores only that combined binding (128-129).
- Why wrong: The file's own contract at 83-84 is "Preserve the caller's target so setup/failure has no visible GL-state side effects." Deleting a bound FBO/RB reverts that binding to 0, and a distinct pre-existing `GL_READ_FRAMEBUFFER` binding is clobbered even on the success/failure paths. `postprocess_msaa_reset`/`deinit` likewise do not restore bindings.
- Trigger/specific case: Reconfigure from 4x to 1x/0 samples (or to a bad size) while the MSAA FBO or one of its RBs is bound; or call configure with read!=draw bindings (e.g. mid-blit setup).
- In-game/runtime effect: Subsequent rendering goes to the default framebuffer instead of the intended scene target (world drawn to screen/nowhere, post-process sampling stale texture), or a later blit reads from the wrong FBO. Current caller partially mitigates this: `main.c:151-157` rebinds the default FBO before reset only if the draw binding equals the MSAA/postproc/flare FBO (read binding and MSAA RB bindings unchecked), and configure is called before the scene FBO is bound (`main.c:778-783`, bound at 1123-1124), so impact today is latent/API-level.
- Suggested fix: Hoist the previous-binding capture above the early-exit check and restore after reset (mapping deleted ids to 0, as lines 89-92 do); also save/restore `GL_READ_FRAMEBUFFER_BINDING` separately, or bind only `GL_DRAW_FRAMEBUFFER` during setup and restore it. Document reset/deinit binding behaviour in the header.

### [F2] MSAA silently does nothing when unsupported (GL<3 desktop, all OpenGL ES) — Severity: Low; Category: feature silently not working / diagnostics
- Location: lines 72-75, 162-169.
- Evidence: `!glx_version_at_least(3, 0)` is folded into the same silent `return 0` as samples<=1; ES stub `return 0;` with no log. Contrast the allocation-failure path, which does `log_warn` (135-136).
- Why wrong: A user who explicitly sets multisamples>1 (config UI range 0-16, `config.c:1216-1227`, help text "Scene MSAA applies live when supported") gets a single-sampled post-process scene with no log line explaining why, making bug reports ("MSAA does nothing with post-processing on") undiagnosable. It also hides a version-parse failure: `glx_version_at_least` just compares parsed globals (`glx.c:389-392`), so a failed version parse on a real GL3 context disables MSAA identically and silently.
- Trigger/specific case: GL 2.x context, any GLES build, or unparsed version string, with post-processing enabled and multisamples>=2.
- In-game/runtime effect: Aliased world rendering despite the setting; window-framebuffer MSAA may still work when post-processing is off, so toggling post-processing appears to break MSAA.
- Suggested fix: Split the version check from the samples/size check and `log_warn` once (latch a static bool, or reuse the failed-config cache) when requested>1 but unsupported; same one-time log in the ES stub. Header already documents "Desktop GL 3+", so this is diagnostics, not a contract change.

### [F3] Allocation retry loop can repeatedly attempt multi-GB renderbuffers, including non-power-of-two counts drivers round up — Severity: Medium; Category: memory / hot-path-adjacent performance / OOM
- Location: lines 95-102, 115-120. No `GL_MAX_RENDERBUFFER_SIZE` (or viewport/memory) check anywhere; only `GL_MAX_SAMPLES` caps the count.
- Evidence: `for(int samples = candidate; samples >= 2; samples--)` reallocating both RBs each iteration: `glRenderbufferStorageMultisample(..., samples, format, width, height)` and depth likewise.
- Why wrong: (a) Width/height are unbounded positive ints; at 7680x4320, 16x, RGBA8 color + depth24 (typically 4 B/sample each) is ~4.25 GB before overhead. (b) GL permits implementations to allocate more samples than requested, so 15x/14x/... requests commonly round up to the same 16x allocation that just failed — the loop can repeat the same failing huge allocation up to candidate-1 times instead of stepping 16→8→4→2. (c) An invalid/unsized `color_internal_format` other than GL_RGBA (only GL_RGBA is mapped, line 71) also burns the full loop of guaranteed `GL_INVALID_ENUM` attempts. Failure is then cached (78-81), so this is a one-off hitch per exact config, not per frame — but each intermediate size during a resize drag is a new exact config, so the cache does not prevent repeated attempts while resizing, exactly when the player is interacting.
- Trigger/specific case: 4K/8K window, multisamples=16 from settings, on a GPU/driver where that allocation fails or thrashes VRAM; or a hand-edited config with a large window size (config import uses unclamped `atoi`, `config.c:576-579`, though the UI clamps multisamples to 16).
- In-game/runtime effect: Multi-second hitch, VRAM eviction of textures, possible driver OOM/context loss on some drivers, before the (correct) single-sample fallback. On drivers that fail gracefully it is merely slow.
- Suggested fix: Query `GL_MAX_RENDERBUFFER_SIZE` and reject/clamp larger sizes up front; estimate bytes with 64-bit arithmetic and cap total MSAA bytes; retry only unique descending powers of two (`candidate, 8, 4, 2` filtered to <=candidate); check `glGetError()` after storage calls and bail immediately on `GL_INVALID_ENUM/VALUE` (won't fix itself at lower counts) while still retrying on OOM/incompleteness.

### [F4] Reported/recorded sample count is the requested storage argument, not the actual allocation — Severity: Low; Category: correctness of diagnostics/state
- Location: lines 115-127.
- Evidence: `scene_msaa.samples = samples; log_info("Post-process MSAA: %ix (requested %ix)", samples, requested_samples);`
- Why wrong: Because implementations may allocate more samples than requested (see F3), a 3x/5x/6x/7x request satisfied by a 4x/8x allocation is logged and recorded as the lower number. `scene_msaa.samples` is only used as a >=2 gate in resolve (148), so rendering is unaffected; the log line — the main diagnostic for F2-style reports — can be wrong.
- Trigger/specific case: Config-file multisamples=3 (UI offers 0/2/4/8/16, config file is unclamped `atoi`) on a power-of-two-only driver.
- In-game/runtime effect: Misleading logs/perf comparisons only.
- Suggested fix: After completeness succeeds, query `GL_RENDERBUFFER_SAMPLES` on the color RB and store/log that; or snap requests to powers of two before allocating (also fixes part of F3).


### [F5] Deliberately failing storage attempts pollute the GL error queue (never drained) — Severity: Low; Category: GL state / diagnostics
- Location: lines 115-121, 134-144; no `glGetError` anywhere in the file.
- Evidence: The retry loop's stated premise (113-114) is that a format may support fewer samples than `GL_MAX_SAMPLES`; `glRenderbufferStorageMultisample` with samples above the format limit generates `GL_INVALID_OPERATION`, and an over-large allocation generates `GL_OUT_OF_MEMORY`. Neither the success-after-retry return (128-130) nor the failure fallback (137-144) drains/checks the error.
- Why wrong: The function can return success (or a clean single-sample fallback) while leaving a stale GL error queued. The only drain found in checked caller code is at startup (`main.c:2861-2865`), before any configure call.
- Trigger/specific case: Requested samples above the color/depth format limit but at/below `GL_MAX_SAMPLES`, so an early loop iteration errors and a lower count then succeeds; or any allocation failure.
- In-game/runtime effect: The next unrelated `glGetError` check elsewhere reports/misattributes this stale error (spurious error log, or a false failure in error-checking wrappers), masking the real first error at that site.
- Suggested fix: `glGetError()` after each storage call (also enables F3's bail-on-`GL_INVALID_ENUM/VALUE`); at minimum drain the queue before both the success and failure returns, logging the drained code once with the fallback warning.

## Suspected issues / needs runtime test
### [S1] Failed-config cache never retries, including after transient OOM — Severity: Low (suspected)
- Location: lines 78-81, 140-143. Evidence: exact-match failed config returns 0 forever; cache is only cleared by a different config, samples<=1, resize-driven reset, or deinit.
- Why suspected: Caching is necessary because configure is called per frame (`main.c:778-781`) — without it, allocation+log would repeat every frame. But a failure caused by transient VRAM pressure (other app, texture streaming peak) permanently disables MSAA for that size/sample count for the session, with no retry and no further log.
- How to test: Force allocation failure (huge size+16x), then reduce VRAM pressure without changing size/samples; observe MSAA never returns until samples or size is toggled.
- Suggested fix: Timestamp/frame-count the failure and retry after e.g. 5-10 s, or retry when the settings UI reapplies the same value.

### [S2] Resolve assumes matching destination and clean scissor state, and never checks blit errors — Severity: Medium (suspected)
- Location: lines 147-158. Evidence: blit rect is blindly `scene_msaa.width/height` for both source and destination; no destination size/format/self-alias check, no scissor save/disable, no read/draw-buffer selection check, no `glGetError`; the read binding is unconditionally overwritten (151, 157).
- Why suspected: `glBlitFramebuffer` is subject to the scissor test, so a scissored scene pass would resolve only part of the frame, leaving stale borders in the post-process texture. A destination that is smaller, depth-less, depth-format-mismatched, or the MSAA FBO itself can make the whole color+depth blit raise `GL_INVALID_OPERATION` and copy nothing — silently, every frame. A `GL_NONE`/non-attachment0 read or draw buffer selection on either FBO likewise makes the blit copy nothing or error. Current caller satisfies the contract (same render size for both targets, desktop depth24 texture vs depth24 RB, `main.c:706,737-754,778-781`; scissor enables found in hud/main occur after resolve or are restored by shadow/flashlight code), so this needs a state-leak from some other pass to trigger.
- How to test: Enable `GL_SCISSOR_TEST` with a half-screen box immediately before `postprocess_msaa_resolve` and inspect the resolved texture; separately pass a smaller/depth-less FBO and check `glGetError` plus output.
- Suggested fix: Save/disable/restore the scissor enable around the blit (`glIsEnabled` only; no box query needed), set/restore read/draw buffers to attachment0 or document that obligation, assert/log-once on `glGetError` after blit and disable MSAA on repeated failure, and document the destination contract (same size, color+depth24, not the MSAA target) in the header.

### [S3] Stale GL ids after context recreation or external deletion; delete with no current context — Severity: Low (suspected)
- Location: lines 48-60, 76-77, 183-185. Evidence: cache hit returns `scene_msaa.fbo` without `glIsFramebuffer`; `postprocess_msaa_target()` exposes the owned id with no "do not delete" contract; reset/deinit call `glDelete*` whenever ids are nonzero.
- Why suspected: If the GL context is destroyed/recreated without `postprocess_msaa_reset`/`deinit` first, cached ids may alias unrelated new objects and rendering/resolve would target them. If deinit runs after context destruction, delete calls go through stale function pointers (driver-dependent, usually harmless no-ops, occasionally a crash). Current caller is disciplined (`main.c:148-200` release targets then reset; 202-210 release-all then deinit, second reset is a no-op due to zeroed state), and no other deleter of the target was found.
- How to test: Recreate the window/context without calling release/deinit, keep same size/samples, and see whether configure returns the stale id; run shutdown under a GL debugger for delete-without-context.
- Suggested fix: Document the context-lifetime/ownership contract in `postprocess.h`; optionally verify `glIsFramebuffer` on cache hit (per-frame query cost — weigh against hot path).

### [S4] MSAA allocation is retained while post-processing is off/unavailable — Severity: Low (suspected)
- Location: lines 67-81 (only entry that can free on config change); caller `main.c:777-784` only calls configure `if(postproc.fbo)`.
- Why suspected: If post-processing is disabled or its FBO creation fails, configure stops being called, so a previously allocated (potentially multi-hundred-MB at 4K/16x) MSAA target stays allocated and `postprocess_msaa_target()` still returns it, until a resize/release/deinit. Not a leak — reset paths exist — but wasted VRAM exactly when the feature is off.
- How to test: Enable post-processing + 16x at large size, disable post-processing, watch VRAM / target id.
- Suggested fix: Caller calls `postprocess_msaa_reset()` when entering the no-postproc path, or configure is called unconditionally with samples=0 in that case.

### [S5] File never enables GL_MULTISAMPLE; relies on caller cap state — Severity: Low (suspected)
- Location: whole file (no `glEnable(GL_MULTISAMPLE)`); caller disables it for HUD/2D at `main.c:1777-1778`, re-enables at frame end `1938-1939` and at startup `2856-2858` when `settings.multisamples > 0`, and `model.c:1074-1075,1110-1111` toggles it off/on around KV6 point models when `settings.multisamples` is nonzero.
- Why suspected: On desktop GL, multisample rasterization into an MSAA FBO can depend on the `GL_MULTISAMPLE` enable. If a live settings change 0→4 creates the target before the caller's enable runs (the normal UI path is covered by the frame-end re-enable, so this needs a change applied between that re-enable and configure, or a pass that disables without restoring), the scene could render single-sampled into the MSAA buffer and resolve would faithfully copy aliased edges, with the log still claiming MSAA is on.
- How to test: Toggle multisamples 0→4 live, capture the first frames, and query `glIsEnabled(GL_MULTISAMPLE)` at scene bind (`main.c:1123-1124`).
- Suggested fix: Enable the cap in configure on success (and decide who owns disabling it), or assert/document the caller obligation in the header.

## Gameplay / physics / feel risks
No physics/gameplay logic in this file. Feel/visual risks are cross-references only: aliasing when MSAA silently falls back (F2, S1, S5), stale/partial frame if resolve is scissored or fails (S2), and a resize/settings-change hitch from the allocation retry loop (F3). Depth is resolved together with color (155), which flare/outline depth sampling depends on; that part matches the caller's depth24 texture and is correct as integrated. No stencil is used anywhere in the searched sources (0 hits for GL_STENCIL/glStencil), so the absence of a stencil attachment is currently harmless.

## Suggestions (not bugs)
1. Optional depth-resolve mask parameter: add a flag so the caller can skip `GL_DEPTH_BUFFER_BIT` when neither flare nor outlines will sample depth that frame. Benefit: saves significant full-screen depth bandwidth at 4K/16x. Risk/effort: low; caller must correctly declare depth need.
2. Implement the GLES3 path instead of stubs (multisample RBs + blit exist there; note the ES depth texture is DEPTH_COMPONENT16, `main.c:738-739`, so the RB depth format and blit format-matching must follow it), or explicitly surface "unsupported" in the settings UI. Benefit: MSAA actually works with post-processing on ES. Risk/effort: medium; needs on-device testing, iOS copy-mode interaction (`main.c:721-729`).
3. Header/README hygiene: document ownership (do not delete target), thread/context affinity, destination contract for resolve, and binding side effects in `postprocess.h`; drop unused `<math.h>`/`<stdlib.h>` includes (only `<string.h>` is used, for memset). Benefit: prevents F1/S2/S3-class misuse. Risk/effort: trivial.
4. Cap candidate samples by the format-specific renderbuffer limit via `glGetInternalformativ(GL_RENDERBUFFER, format, GL_SAMPLES, ...)` / `GL_NUM_SAMPLE_COUNTS` (GL 4.2 / ARB_internalformat_query2; `GL_MAX_COLOR_TEXTURE_SAMPLES` etc. govern multisample textures, not renderbuffers) in addition to `GL_MAX_SAMPLES`, falling back to the retry loop where unavailable. Benefit: fewer doomed retry iterations (see F3/F5). Risk/effort: low; guard query availability by version/extension.

## Cross-file checks
- `postprocess.h:25-36` — declared contract ("Desktop GL 3+", cheap to repeat, resolve into single-sampled FBO); used to judge F2/S2/S3.
- `main.c:148-210` — `postproc_release_targets` rebinds the default FBO only if the draw binding equals postproc/flare/MSAA FBO (151-157; read binding and MSAA RB bindings unchecked) before reset (189); release-all then deinit (202-210). Partially mitigates F1/S3.
- `main.c:702-784` — inside `needs_postproc`, scene format is always GL_RGBA (706), desktop depth texture DEPTH_COMPONENT24 (737-754), configure called per frame with settings/render size only if postproc.fbo exists (777-784). Validates format mapping/depth match; basis for S4.
- `main.c:1123-1124, 1496-1498` — scene FBO bound after configure; resolve(postproc.fbo) before composite. Basis for F1/S2 impact assessment.
- `main.c:1777-1778, 1938-1939, 2856-2858; model.c:1074-1075, 1110-1111` — caller disables GL_MULTISAMPLE for HUD/2D, re-enables at frame end/startup if multisamples>0; model code toggles it around KV6 draws. Basis for S5.
- `config.c:576-580, 1214-1228` — multisamples UI 0-16 (0/2/4/8/16), config-file import unclamped atoi. Basis for F3/F4 triggers.
- `glx.c:381-392` — desktop version is sscanf of GL_VERSION (%d.%d) into globals (0.0 if absent/unparsed); check is a plain global comparison. Basis for F2 parse-failure note.
- `main.c:2861-2865` — GL errors are drained (max 64) at startup only; that does not clear errors generated by later configure calls. Basis for F5.
- `common.h:125` — `min` macro double-evaluates; both arguments here are plain variables, so no side-effect bug.
- Greps: all callers of the five postprocess symbols (only main.c + header); GL_SCISSOR_TEST sites (hud/main/shadow/flashlight); GL_STENCIL/glStencil (0 hits); scene_internal_format (only GL_RGBA assignment).

## Coverage statement
Read every line of src/postprocess.c (1-185) from numbered output, plus only the cross-file snippets listed above (no whole other files). Could not verify: actual driver behaviour for sample rounding/OOM/scissor-blit interaction, GL context creation/destruction order outside the snippets, whether scissor or GL_MULTISAMPLE state can actually be wrong at the resolve/scene-bind points in all paths, and ES/iOS runtime behaviour. Those items are labelled suspected with tests rather than asserted.

## Verification pass 1
- Source lines re-read: 185; findings checked: 9 (F1-F4, S1-S5, plus 4 suggestions); corrections: (1) header counts/verdict and coverage verdict IDs updated for F5; (2) F3 clarified that exact-config failure cache does not help across intermediate resize-drag sizes; (3) missed F5 added (below); (4) S2 extended with read/draw-buffer selection, unconditional read-binding overwrite, and scissor-enable-only restore wording; (5) S5/cross-file corrected to include caller GL_MULTISAMPLE disable for HUD/2D (main.c:1777-1778), frame-end/startup re-enable, and model.c KV6 toggle, noting the normal UI live-change path is covered; (6) Suggestion 4 corrected to glGetInternalformativ(GL_RENDERBUFFER,...,GL_SAMPLES) (texture sample limits do not govern renderbuffers); (7) cross-file precision: main.c release path only rebinds on draw-binding match (F1 + cross-file), main.c range corrected 685-745 to 702-784 with exact format/depth/configure lines, glx.c parse lines 381-385 added, startup-only error drain main.c:2861-2865 added.
- False positives removed/downgraded: none; F1-F4 verified against source and caller snippets (line numbers, triggers, severities stand), S1-S5 remain genuinely runtime/contract-dependent, none promoted.
- Missed findings added: F5 (GL error-queue pollution from deliberately failing glRenderbufferStorageMultisample attempts, never drained on success-after-retry or fallback; Low).
- Coverage fixes: none to ranges — table tiles 1-185 contiguously (blank separator lines included in the following block); only verdict-column IDs updated for F5 (103-133, 134-145).
- Remaining unverified: actual driver sample-rounding/OOM/scissor-blit behaviour, GL context creation/destruction order outside checked snippets, whether any per-frame glGetError consumer exists outside checked snippets (F5 impact), GL_MULTISAMPLE semantics per profile/driver (S5), and ES/iOS runtime behaviour.
