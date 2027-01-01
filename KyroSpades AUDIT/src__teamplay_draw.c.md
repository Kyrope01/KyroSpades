# Audit: src/teamplay_draw.c
- Lines/bytes: 246 lines, 11709 bytes. Role: presentation only for server teamplay pings/marks — captures scene view/projection, projects world pings to screen/edge cues, draws animated sprite or fallback diamond plus labels, teammate overlay names, self-mark banner, and minimap/full-map pings and mark discs. It owns no allocation, parsing, or game state; it trusts `teamplay_pings/marks`, `players`, settings, and caller GL/ortho state. Overall risk: **Low–Medium** — no confirmed crash/OOB: `local_player_id` is `unsigned char` and `PLAYERS_MAX==256` (player.h:32-34,58), and the packet parser validates ping position/duration and sanitizes reasons (teamplay.c:52-87,168-172,197,206). Remaining issues are edge-cue/label geometry (F2/F3/F9), map-edge marker loss, and GL-state leakage.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-17 | Header/includes | Provenance comment; math/stdio/string and project headers | OK |
| 18-28 | `TP_PI`, scene matrices, `teamplay_draw_capture`, `fade` | Copies view/projection, sets `scene_valid`; fade over last 0.75s, endless=1 | S4; fade clamps finite values |
| 29-64 | `diamond` | Black outer/body/core diamonds (6 verts each), pulsing rim (24 verts) | Geometry/array sizes OK; alpha guard present; S5 cull/state |
| 65-95 | `ping_sprite` | Particle-atlas frame selection, half-texel inset, tinted sector; diamond fallback if texture/cell invalid | UV/frame in range for finite age; F6, S3, S5; dead `id` |
| 96-108 | `begin`/`end` | Saves depth-test only, disables depth, enables blend+func; restores depth, white color, disables blend | F6 |
| 109-118 | `label_color`/`label` | Null/empty check, FixedSys select, centered shadow text at 14px | F3, F6, F9 |
| 119-128 | `project` | View/projection multiply, rejects non-finite or `w<.001`, NDC to window pixels, finite output check | Mostly OK; `forward` written but all callers ignore it |
| 129-168 | `teamplay_draw_world` ping loop | Guards scene/connection/demo/map-transfer; projects or edge-cues 256 ping slots, bob, clamp, center dimming, sprite, name/reason/distance label | F2, F3, F7, F9 |
| 169-189 | World mark labels | Follows live non-local players, projects above head, optional name+reason in mark colour | F3, F5, F9, S6 |
| 190-204 | Teammate overlay names | FPS/non-spectator teammates, suppresses world-marked teammates | F5, F9, S6 |
| 205-215 | Self-mark banner + `end` | Centered “YOU ARE MARKED…” if local mark active; restores partial GL state | F6, S6 |
| 216-228 | `teamplay_draw_map` pings | Validates positive extent/size, maps wire x/y into map rect, draws inset pings only | F4 |
| 229-246 | Map marks + `end` | Live-player filled black/coloured discs using internal pos.x/pos.z; partial GL restore | F4, F6 |

## Confirmed bugs
### [F2] Behind-camera cue does not reach the edge on wide screens — Severity: Low; Category: gameplay/UI geometry
- Location: lines 141-153.
- Evidence: `px=sw*.5f+dx/len*sh*.5f; py=sh*.5f+dy/len*sh*.5f;` then rectangular clamp.
- Why wrong: both axes use radius `sh/2`. On 3440x1440, margin is 51.4, so a directly-side/behind cue reaches at most `1720+720=2440`, far from right margin 3388.6; it floats in the interior. Rectangular clamping also distorts direction on non-square screens, and bob added before clamping is half-clipped at top/bottom edges.
- Trigger/specific case: ping behind or far to the side on ultrawide/portrait aspect.
- In-game/runtime effect: callout appears to be an on-screen interior marker rather than an edge direction cue; direction is misleading.
- Suggested fix: intersect the normalized eye-space direction with the inset screen rectangle (scale by min of x/y ray-to-edge distances), then apply bob only if it does not cross the inset, or clamp label/sprite separately.

### [F3] Screen clamp ignores label width, so edge callouts are clipped — Severity: Medium; Category: UI/readability
- Location: lines 132-167, 176-187; centering at 114.
- Evidence: `margin=size*.55f+3.f` (36-51.4px); text is name + `": "` + reason + optional distance, drawn centered at clamped `px`.
- Why wrong: margin accounts for sprite radius only. `font_length` is used to center but never to widen margin/clamp. A long reason (struct allows 64 chars, plus 16-char name and distance) needs far more than `2*margin` pixels; mark labels may sit at `px=0` or `px=sw`.
- Trigger/specific case: off-screen ping with long reason, or marked player near left/right edge.
- In-game/runtime effect: precisely the off-screen callout text that explains the ping is cut off; player must turn/guess.
- Suggested fix: measure formatted text first; clamp label center to `[text_w/2+pad, sw-text_w/2-pad]` (truncate/wrap with ellipsis if wider than screen), independently of sprite clamp.

### [F4] Map pings/marks near map or minimap edge silently disappear — Severity: Low; Category: gameplay feature loss
- Location: lines 222-226, 233-236.
- Evidence: ping drawn only if `x>=left+size*.5f && x<=left+width-size*.5f && y<=top-size*.5f && y>=top-height+size*.5f`; marks `continue` inside radius `r` of any edge.
- Why wrong: no clamping or partial drawing. World pings clamp, map pings drop. Fixed minimum sizes (ping 18px, mark r>=3) widen the dead band, especially on the 128px minimap where an 18px sprite is already large.
- Trigger/specific case: ping/player at map border, or entering/leaving minimap viewport; marker pops out while still inside the viewport.
- In-game/runtime effect: border callouts invisible on map; flicker/pop at minimap edges.
- Suggested fix: clamp center to inset rect (with an edge indicator if clamped), or draw partially with scissor; scale minimum size with map height.

### [F5] Empty world mark suppresses teammate name and draws nothing — Severity: Low; Category: logic/UI state
- Location: lines 181-188, 194-202.
- Evidence: mark label only `if(*line)`; overlay skips any teammate where `teamplay_marks[id].active && (surfaces & TEAMPLAY_WORLD)`.
- Why wrong: if `show_name==false` and reason is empty, `line==""`, so no mark label, yet overlay name is still suppressed.
- Trigger/specific case: server sends world mark with no name/reason for a teammate while overlay is held.
- In-game/runtime effect: teammate name vanishes with no replacement explanation (ESP box elsewhere may remain, but HUD name is lost).
- Suggested fix: share a `mark_label_nonempty(id)` predicate; suppress overlay only when a label will actually be drawn, or draw a generic marker glyph.

### [F6] GL/font/texture state not restored — Severity: Low; Category: GL/resource state
- Location: lines 91-94, 98-108, 112.
- Evidence: `begin` saves only depth; sets blend func. `end` unconditionally `glDisable(GL_BLEND)`. `ping_sprite` forces `glActiveTexture(GL_TEXTURE0)`, binds texture 0, white color, blend on. `label_color` selects `FONT_FIXEDSYS` without restoring prior font.
- Why wrong: prior blend enable/func, texture binding/active unit, and selected font are clobbered. Caller snippets only reset color after map draw (`hud.c:4249,4422`); no evidence all subsequent HUD code re-establishes blend/font.
- Trigger/specific case: caller had blend on or another font/texture selected before world/map draw.
- In-game/runtime effect: subsequent HUD elements may render opaque, wrong-font, or untextured until something resets state; hard-to-attribute visual corruption.
- Suggested fix: save/restore blend enable+func, active texture/binding, and font selection if APIs allow; otherwise document and enforce a caller contract at both entry points.

### [F7] Tiny/zero window inverts clamp interval — Severity: Low; Category: edge case/geometry
- Location: lines 132-153.
- Evidence: `size=fminf(88.f,fmaxf(60.f,sh*.09f)); margin=size*.55f+3.f; px=fmaxf(margin,fminf(sw-margin,px));`
- Why wrong: minimum margin is 36, so for `sw<72` or `sh<72` the interval `[margin, sw-margin]` is empty/inverted and clamp always returns `margin`, partly off-screen; `onscreen` can never be true, so distance text is always appended. Fixed 60px sprite/14px label also dominate small/portrait windows.
- Trigger/specific case: very small window, split-screen/resize transient, portrait phone width with large height (size capped by height only).
- In-game/runtime effect: marker/label clipped or oversized; wasted draw at 0 size.
- Suggested fix: early-return if `sw<2*margin||sh<2*margin` (or scale size/margin by `min(sw,sh)` and DPI), and clamp with a valid-interval helper.

### [F9] Vertical label placement clipped at bottom/top edges — Severity: Low; Category: UI/readability
- Location: lines 153, 167, 180, 187, 201-202; glyph extent font.c:461,502-514 (text occupies roughly `[y, y+0.75*14]`).
- Evidence: ping label `label(px,py-size*.55f-7.f,...)` with `py` clamped to `margin=size*.55f+3.f` at the bottom, giving label `y=-4`; mark/overlay labels use `py+20.f` while `py` may equal `sh`.
- Why wrong: clamp/margin protects the sprite, not the label below it (bottom ping label is about half below the screen; shadow at y-1/y-2 worse), and top-edge mark/overlay labels sit entirely above `sh`.
- Trigger/specific case: ping cue clamped to bottom edge; marked/teammate head projected within ~30px of the top edge.
- In-game/runtime effect: reason/name text half- or fully clipped exactly for edge callouts (horizontal analogue is F3).
- Suggested fix: clamp label y to `[2, sh-12]`, or flip ping label above the sprite when `py` is near the bottom and mark label below the head near the top.

## Suspected issues / needs runtime test
### [S3] Very large/Inf ping age breaks animation/blink, possible UB cast — Severity: Suspected Low; Category: numeric
- Location: lines 61, 80, 152. Evidence: `frame=(int)fmodf(fmaxf(0.f,p->age)*24.f,(float)frames);`
- Why suspected: `teamplay_tick` (teamplay.c:152-161) rejects non-finite/negative dt and increments age uncapped, so Inf age is not practically reachable, but after days of endless ping float precision makes 24fps frame, blink, and bob quantize/stick; `(int)NaN` UB would require age to become Inf/NaN by some other path.
- Trigger/test: endless ping left for days (or force age to 1e6 in a test build); watch frame stepping.
- Effect/fix: frozen/jittery marker or UB. Wrap age modulo a common period (e.g. fmod age by 10s) in tick or draw; guard `isfinite(age)`.

### [S4] Captured matrices can go stale; `scene_valid` never cleared — Severity: Suspected Low; Category: state lifecycle
- Location: lines 19-25, 130. Evidence: capture sets `scene_valid=true`; nothing resets it. Caller snippet `main.c:1205` captures before HUD, and world draw is gated by connection/demo/map-transfer.
- Why suspected: resize/FOV/camera-mode change between capture and draw, menu/demo-seek transition, or a frame where capture is skipped would project with old matrices/aspect while using new `settings.window_*`.
- Trigger/test: resize/fullscreen toggle, FOV change, demo seek, spectate switch with active ping; look for one-frame/permanent offset.
- Effect/fix: misplaced pings/labels. Clear validity on resize/disconnect/map load, or capture atomically with draw parameters.

### [S5] Atlas orientation and programmable/legacy GL behaviour unverified — Severity: Suspected Low; Category: rendering portability
- Location: lines 76-94, 41-63. Evidence: row `v=(frame/cols*cell_h+.5f)/height`; texture path resets binding/blend but not `GL_TEXTURE_2D`/cull state; diamond winding is clockwise in y-up space and `begin` does not disable `GL_CULL_FACE`. Consulted `texture.c:272-279` programmable path emits quad with alpha `1.0F` (current-color handling not shown); legacy path enables texture/blend at 321-324.
- Why suspected: frame rows may play bottom-up if upload flips rows; tint/fade may differ if programmable emit ignores `glColor`; fallback diamond could be culled if caller left culling on.
- Trigger/test: screenshot/record ping on legacy and programmable builds, force missing texture for diamond, compare frame order, fade, tint, visibility.
- Effect/fix: reversed animation, opaque/unfaded sprite, invisible fallback. Match particle-atlas UV convention, disable cull in `begin` or fix winding, restore texture enable state.

### [S6] Mark/overlay lifetime semantics may not match intent — Severity: Suspected Low; Category: gameplay logic
- Location: lines 187, 190-202, 212. Evidence: mark and self-mark labels always alpha 1, ignoring mark `remaining/endless`; overlay checks local team but not local connected/alive.
- Why suspected: tick does deactivate marks exactly at expiry (teamplay.c:164), so the pop is real but may be intended; `teamplay_can_overlay` (teamplay.c:107) checks only negotiation+ESP feature, and dead-local overlay may be intended spectate info.
- Trigger/test: mark expiring while visible; local death/spectate transition with overlay held.
- Effect/fix: label pop instead of fade, or teammate names shown while dead. Fade marks like pings and gate overlay on intended local state if not deliberate.

## Gameplay / physics / feel risks
No physics simulation here; risks are readability and spatial interpretation. Cross-ref F2 (edge direction), F3 (clipped reason), F4 (map-edge loss), F5 (name loss), S4 (projection offset), S6 (pop/death state). Additional feel notes: world sprite size is constant 60-88px regardless of distance — computed `forward` is discarded — so far and near pings look equally urgent and can cover the crosshair (only dimmed to 0.2 alpha near center, lines 155-158); draw order is player-id order with no distance sorting/declutter, so up to 256 pings/255 labels can overlap unreadably; depth test is disabled, so markers show through walls — apparently intentional for teamplay, but it makes server surface flags the only privacy control. Bob/clamp interaction is covered in F2.

## Suggestions (not bugs)
1. Use already-computed `forward` for bounded distance scaling/alpha and sort or cap simultaneous labels by distance/age; benefit: urgency/declutter, risk: tuning and sort cost for <=256 items is trivial.
2. Replace dead parameters (`ping_sprite` id, `project` forward if unused) or use them; benefit: removes false contract, low risk.
3. Cache `teamplay_overlay_opacity()` once per frame and atlas layout once per draw; benefit: fewer cross-module calls in hot loop, negligible risk.
4. Name magic constants (`63.f` world height, 0.75 fade, 24fps, sizes/margins) and derive 63 from map height constant if one exists; benefit: coordinate-contract clarity, low risk.
5. Scale label font and sprite by DPI/min(window dimension) with min/max clamps; benefit: portrait/high-DPI legibility, risk: HUD layout regressions need screenshots.
6. Add a small state-save helper for blend/font/texture/depth used by both entry points; benefit: prevents F6-class leaks as features grow, risk: must match legacy/programmable GL paths.

## Cross-file checks
- `teamplay.h:20,24-48`: `TEAMPLAY_PLAYERS 256`; mark/ping fields, `reason[65]`, wire-coordinate comment — bounds/trust analysis (S1, S2).
- `teamplay.c:52-87,107,108-114,132,152-172,192-206,218-234`: reason sanitizer always NUL-terminates/caps at 64 bytes and strips controls; overlay gate is negotiation+ESP only; `teamplay_mark_color` sets outputs before id/feature checks (so uninitialized colour at lines 185/238 is not a bug); tick rejects non-finite dt, deactivates ping/mark at `remaining<=0` (so alpha==0 in F8-style claim is unreachable for active pings); `valid_position`/`valid_duration` reject NaN/Inf/out-of-range ping coordinates.
- `player.h:29-34,58,111-114,174,185,199-200`: `PLAYER_ID_SERVER 255`, `PLAYERS_MAX 256`, `local_player_id` is `unsigned char` (0-255, always in bounds for `players[256]`/`teamplay_marks[256]` — no negative/OOB local-id read); name `char[17]`, pos, physics.
- `config.h:46-47`: window width/height are `int` — F7.
- `hud.c:4248,4419-4422,4575`, `main.c:1205-1208`, `teamplay_draw.h:4-8`: map/world/capture callers, map origin/extent arguments, colour reset after map — F6, S4.
- `texture.c:267-279,314-326`, `texture.h:27-33,109,124`: sector draw, programmable vs legacy paths, texture struct — F6, F8, S5.
- `glx.c:1477-1485,1602-1609`: vertex/ring draw entry and ring finite/radius validation.
- `font.c:336-342,457-514,558-575`, `font.h:32-41`: length/shadow behaviour and glyph vertical extent `[y,y+~0.75h]` — F3, F9.
- `camera.c:197-199`, `camera.h:41`: camera globals; its `local_player_id < 0 || >= PLAYERS_MAX` guard is dead given the `unsigned char` type, not evidence of OOB risk here.
- `particle.c:83-90`: same atlas cols/rows rounding approach — ping_sprite layout comparison.
- `player.c:754-756,964,2130`: `player_height` and eye.y+height convention — mark label height is consistent, not flagged.

## Coverage statement
Read all of `src/teamplay_draw.c` lines 1-246 (246 lines, 11709 bytes) in one numbered pass; block table tiles 1-EOF with no gaps. Cross-file work was limited to the snippets listed above; no other file was read whole. Verified in pass 1: `PLAYERS_MAX==256`, `local_player_id` unsigned char, parser position/duration validation and reason sanitization, tick expiry/alpha reachability. Could NOT verify: overlay-alpha initial range beyond tick logic, full `glx_draw_vertices_3d` state handling, caller ortho/cull/blend/font state, programmable-path current-colour handling, or runtime behaviour on legacy vs programmable GL. Those items are labelled suspected rather than asserted.

## Verification pass 1
- Source lines re-read: 246; findings checked: 14 (F1-F8, S1-S6); corrections: (1) removed F1, (2) removed F8, (3) removed S1+S2, (4) downgraded F2 Medium->Low (direction angle preserved, cue only floats interior), (5) corrected S3 Inf-age reachability and S6 tick-expiry status, (6) updated header verdict, coverage-table IDs, cross-file checks and coverage statement to match; false positives removed/downgraded: F1 (local_player_id is unsigned char, PLAYERS_MAX=256, so no negative/OOB read; 255 is the in-bounds sentinel slot), F8 (tick deactivates ping at remaining<=0, so active-ping alpha>0; alpha==0 draw unreachable), S1 (PLAYERS_MAX=256 verified), S2 (parser valid_position/valid_duration + teamplay_reason sanitization verified); missed findings added: F9 (vertical label clipping at bottom/top edges); coverage fixes: none to ranges (table already tiled 1-246), only finding-ID references updated; remaining unverified: programmable-GL current-colour/atlas orientation and cull state (S5), stale-matrix lifecycle (S4), caller GL/font state contract (F6), long-duration age precision (S3), mark-fade/dead-local overlay intent (S6).
