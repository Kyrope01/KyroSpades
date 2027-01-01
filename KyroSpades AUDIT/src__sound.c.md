# Audit: src/sound.c
- Lines/bytes: 1155 lines, 46157 bytes. Role: OpenAL (Soft) audio backend — HRTF context request, EFX EAXReverb fed by a Monte-Carlo room probe, per-source occlusion lowpass/duck, voice stealing, looping rain/snow/dust ambience with fade-out, WAV decode/downmix/upload, and the catalogue of ~55 global sound buffers loaded in `sound_init`. Almost everything is `#ifdef USE_SOUND`; without it most entry points are no-ops.
- Overall risk verdict: **Medium.** No memory-safety hole found in normal flow (upload validation and EFX/error handling are unusually careful), but one High gameplay bug (per-sound distance limits silently ignored, making quiet sounds audible map-wide and feeding the expensive occlusion probe), a non-reentrant init/deinit lifecycle, and several silent-degradation paths.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1–40 | Licence + design comment | Documents HRTF/EFX/occlusion/stealing design, OpenAL Soft requirement | OK |
| 41–61 | Includes, `sound_enabled` | Compile-time enable flag | F2 |
| 62–142 | EFX constants/typedefs/fn-ptrs, device/context/slot state, room-ring + tuning knobs | Inlined EFX ABI, room probe state, baked slider values | OK; S2 |
| 143–156 | `struct Sound_source`, `sound_sources` | Per-voice state (handle, local, sticky id, gain, pos, occlusion, filter, phase) | OK |
| 157–220 | Global `Sound_wav` catalogue | All named buffers incl. `sound_lightning[4]` | OK |
| 221–227 | `sound_volume` | Sets listener gain if enabled | OK (callers clamp); Sug.5 |
| 228–309 | Rain ambience start/stop/update | Looping relative source, fade-out at 0.5 gain/s, fade-cancel snap | OK (gameplay §) |
| 310–383 | Snow ambience (clone) | Same, target gain 0.45 | OK (gameplay §) |
| 384–457 | Dust ambience (clone) | Same, target gain 0.45 | OK (gameplay §) |
| 458–494 | `randf`, voice-steal visitor, `sound_source_free` | Farthest non-local voice is victim; frees source+filter, zeroes handles | OK; gameplay § |
| 495–542 | `sound_occlusion_probe`, `sound_apply_occlusion` | 27-ray 3×3×3 grid to listener; gain duck + HF lowpass | F1, F3, F5 |
| 543–631 | `sound_room_probe`, `sound_room_apply` | Random sphere rays into 128-ring; Sabine decay + EAX params, re-attach slot | F4; S7 |
| 632–732 | `sound_createEx` | Voice alloc (+steal retry), pitch/gain, attenuation, position/velocity, EFX send+filter, immediate occlusion, play, track | F1, F3, F5, F6; S2, S5, S6 |
| 733–746 | `sound_create_sticky/create/create_volume` | Thin wrappers; sticky validates player id range | OK; Sug.5 |
| 747–766 | `sound_velocity`, `sound_position` | Update a voice's velocity/position | S5 |
| 767–804 | `sound_frame`, `sound_update_single` | Reap stopped/disconnected/stolen, follow sticky player, staggered occlusion re-probe + smoothing | F4; S6 |
| 805–854 | `sound_deinit` | Stop/delete ambience + voices, delete slot/effect, destroy context/device/entity list | F2 |
| 855–894 | `sound_update` | Listener pos/vel/orientation basis, room probe every 6th frame, iterate voices | F4 |
| 895–917 | dr_wav externs, `sound_read_samples` | File decode, or APK memory decode on Android | OK |
| 918–969 | `sound_upload` | Validate channels/rate/count/overflow, downmix to mono, gen+fill buffer, replace old | S1, S8 |
| 970–990 | `sound_reload`, `sound_load` | Reload retains old on failure; load zeroes then uploads, warns on failure | F7; F2 |
| 991–1040 | `sound_efx_init` | Extension + proc-address checks, gen effect/slot, fail path cleans up | F8; S2 |
| 1041–1155 | `sound_init` + load catalogue | Entity list, device, HRTF context (+fallback), distance model/Doppler, EFX, volume, ~55 loads | F1, F2; S2 |

## Confirmed bugs

### [F1] Per-sound min/max distances loaded but never used; hardcoded attenuation makes quiet sounds audible across the map — Severity: High; Category: gameplay/logic (feature silently not working)
- Location: 686–688 (createEx), 1085–1153 (loads); `wav->min/max` written at 965–966, 985–986; the only read anywhere in `src/` is skins.c:386–387 passing `ptr->min/ptr->max` straight back into `sound_reload` (preserving them) — never used for attenuation or culling.
- Evidence: `alSourcef(s.openal_handle, AL_REFERENCE_DISTANCE, s.local ? 1.0F : 15.0F); alSourcef(..., AL_MAX_DISTANCE, s.local ? 2048.0F : 1e10F);` vs e.g. `sound_load(&sound_rifle_reload, ..., 0.1F, 16.0F); sound_load(&sound_footstep1, ..., 0.1F, 32.0F);`
- Why wrong: With `SOUND_SCALE 0.6` (sound.h:43) the reference distance is 15 scaled units = 25 blocks, inside which `AL_INVERSE_DISTANCE_CLAMPED` (1078) gives *no* attenuation. A reload (intended max 16) is full-gain at 16 blocks and still ≈15/(15+0.6·64−15)=0.39 at 64 blocks; a footstep (max 32) is ≈0.78 at 32 blocks and ≈0.20 at 128; a gunshot (gain forced 3.0, line 675) is ≈0.15 at 512 blocks. The comment at 682–685 says a "faint long-range tail" was intended instead of a hard cut at max — but the implementation discarded max entirely rather than tailing beyond it, and chose a reference distance larger than most sounds' whole intended range.
- Trigger: any world sound; worst for reloads/footsteps/build (stealth/info leak: you hear and can direction-find players who should be inaudible) and for voice/probe load (F3).
- Effect: positional audio gives away far players, mix is crowded with distant trivia, HRTF direction cues for irrelevant sources compete with near threats.
- Suggested fix: derive attenuation from the wav: e.g. `ref = max(w->min,1)*SOUND_SCALE`-style mapping preserving a tail, e.g. reference ≈ `w->max*0.25F*SOUND_SCALE`, rolloff chosen so gain at `w->max` is ~0.02–0.05, and cull/skip creation (or skip occlusion) beyond ~1.5×max unless gain is exceptional. Keep guns' longer tail via their 96 max, not via gain 3 alone.

### [F2] Init/deinit lifecycle is not reentrant: re-init after deinit (or after a failed init) never re-enables sound; double-init leaks — Severity: Medium; Category: state machine / resource leak
- Location: 1042–1067, 806–854, 981–988.
- Evidence: `sound_deinit` ends `sound_enabled = 0;` (842) and init-failure paths set `sound_enabled = 0;` (1049, 1062), but `sound_init` never sets `sound_enabled = 1`. Cross-file: no assignment to `sound_enabled` exists outside this file.
- Why wrong: On a second `sound_init`, device/context/EFX are created, then `sound_volume` (224), every `sound_load` (983: `if(!sound_enabled || !wav) return;`) and every `sound_createEx` (636) silently no-op — a fully silent game with a live device, no warning. Conversely `sound_init` twice without deinit leaks the entity buffer (`entitysys_create` overwrites, 1044), device/context (1046–1069), EFX effect/slot (1019/1023 overwrite `fx_reverb/fx_slot`), and every wav buffer (`sound_load` zeroes `openal_buffer` at 984 without deleting). `sound_deinit` also never deletes the ~55 wav buffers nor resets their handles (only context destruction reclaims them), and resets snow/dust fade state only inside `if(sound_enabled)` (824–827) while rain's is reset outside (837) — latent divergence if the flag is ever toggled externally.
- Trigger: currently latent — the only callers are one `sound_init()` (main.c:1975) and one `sound_deinit()` (main.c:2355), presumably startup/shutdown. It bites the first time anyone adds audio restart, device switching, or init-retry after a transient device failure.
- Effect: silent audio after restart/retry; leaks and orphaned playing sources on double-init.
- Suggested fix: at top of `sound_init`, `if(sound_context) return; sound_enabled = 1;` (before loads), reset ambience/room/frame state; in `sound_deinit`, delete all wav buffers (table of pointers) and zero handles, reset all three ambience states unconditionally.

### [F3] Occlusion probe has no audibility/distance culling — 27 raycasts per voice, synchronously on creation and every 4th frame, however far away — Severity: Medium; Category: hot-path performance
- Location: 507–528, 719–721, 795–800.
- Evidence: `s.occl = sound_occlusion_probe(x, y, z);` unconditionally for every non-local EFX voice; probe loops 3×3×3 calling `camera_hit_terrain(..., sample_dist)` where sample_dist is the full source→listener distance.
- Why wrong: Combined with F1, sources hundreds of blocks away (inaudible by design intent) each walk ~27 rays of that length on creation — i.e. synchronously inside whatever packet/event created the sound, so a burst of distant gunfire/explosions in one frame is a burst of 27-ray probes — and again every `SOUND_OCCL_INTERVAL` frames for their whole lifetime. The file's own comment (501–506) shows this cost already caused fight-time spikes once; the fix then was cheaper rays, but there is still no distance/gain gate, no grid reduction with distance, and no caching for static sources.
- Trigger: firefight / many simultaneous world sounds, especially far ones; low-end CPU.
- Effect: frame spikes exactly when audio cues matter most; battery/thermal cost.
- Suggested fix: skip probe (occl=0 or 1 by coarse check) when predicted gain (F1 mapping) is below audibility; use 1 ray beyond e.g. 48 blocks, 27 only near; defer the creation probe to the staggered update for far sources; cache by quantized source/listener cell for static sounds.

### [F4] Room/occlusion timing is frame-count based, not time based; room ring goes stale across teleports — Severity: Low; Category: frame-rate dependence / feel
- Location: 886 (`if((sound_frame % 6) == 0)`), 796–798 (probe every 4 frames, `s->occl += (target - s->occl) * 0.5F`), 566–570/574–576 (128-ring, apply once ≥64 filled).
- Why wrong: "10 Hz" (884) is only true at 60 fps: at 144 Hz the room probes at 24 Hz and the 128-ring flushes in ~1.3 s; at 30 fps 5 Hz and ~6.4 s. Occlusion smoothing time-constant likewise scales with fps. There is no reset on teleport/map change/respawn, so reverb from the previous location bleeds in until the ring turns over; after init `sound_room_apply` does not run until 64 samples accumulate (~1.6 s at 60 fps), but the slot is already attached (1025) and voices already send to it (703), so default EAXReverb parameters are audible until the first apply abruptly replaces them.
- Effect: reverb/occlusion responsiveness and character differ by refresh rate and hitch history; wrong-room reverb after spawning/teleporting.
- Suggested fix: accumulate dt in `sound_update` (it currently takes none) and probe on a time interval; smooth with `1-exp(-dt/tau)`; expose `sound_room_reset()` called on map load/teleport, and seed the ring with an immediate multi-ray probe.

### [F5] Without EFX, occlusion duck is disabled too, though it does not need EFX — Severity: Low; Category: silent degradation
- Location: 701 (`if(efx_ok && !s.local)` gates probe+apply+air absorption), 796 (re-probe gated on `efx_ok`), 530–542 (`sound_apply_occlusion` already separates gain duck from filter use).
- Why wrong: The gain duck (536) is plain `AL_GAIN` (air absorption at 704 is itself an EFX source property and is correctly gated). On a non-EFX implementation (which the header comment says to expect on some platforms) sounds through walls are fully bright *and* full volume, a bigger gameplay difference than just losing reverb.
- Suggested fix: run probe+duck whenever `!s.local`; gate only filter creation/aux-send/air-absorption on `efx_ok`.

### [F6] OpenAL error state is cleared/conflated inside `sound_createEx`, masking failures and potentially killing a good voice — Severity: Low; Category: ignored errors
- Location: 703–705, 717–729.
- Evidence: aux-send + air-absorption (703–704) are followed by a bare `alGetError();` (705) discarding their result; `sound_apply_occlusion` (721) issues up to 4 unchecked calls, then `alSourcePlay` (724) and `if(alGetError() == AL_NO_ERROR) entitysys_add(...) else sound_source_free(&s);` (726–730) attributes any of those errors to the play call.
- Why wrong: (a) If the aux send is rejected (see S2), reverb silently never happens for that voice and nothing logs. (b) If a filter call errors but play succeeds, the just-started sound is immediately freed — a missing/cut sound with no log. The same clear-and-ignore pattern at 257/333/407/648/946 can also swallow errors raised by other subsystems between calls.
- Suggested fix: check `alGetError()` after aux-send/filter-apply separately (log once, drop filter/send, keep voice); clear error immediately before `alSourcePlay` so its check means what it says.

### [F7] `sound_reload` reports success when sound is disabled — Severity: Low; Category: API contract
- Location: 971–979. Evidence: `if(!sound_enabled) return 0;` under `USE_SOUND`, but `return -1;` in the no-sound build.
- Why wrong: 0 is the success code (968). The one real caller (skins.c:386, custom skin sounds) ignores the return value entirely, so no current caller is misled; but the contract is latent-broken — a future caller cannot distinguish "loaded" from "audio off/failed-init" — and behaviour differs between builds for the same situation.
- Suggested fix: return -1 (or a distinct code) when disabled, consistently in both builds.

### [F8] `sound_efx_init` never clears `efx_ok` on entry/failure — stale EFX state on re-init — Severity: Low; Category: state machine
- Location: 993–1038 (extension-absent return 994–997, incomplete-procs return 1011–1016, `fail:` 1034–1038; `efx_ok = 1` only at 1031).
- Evidence: no path in `sound_efx_init` assigns `efx_ok = 0`; the fail path zeroes `fx_slot/fx_reverb` (1038) without touching `efx_ok`, and early returns leave the previous `fx_slot/fx_reverb` handles in place. `room_head/room_filled` are likewise not reset there (only `room_dist`, 1028–1029).
- Why wrong: on a second `sound_init` (see F2) whose EFX setup fails or finds no EFX, `efx_ok` stays 1 from the first init while the slot/effect handles are zeroed or stale from the old context — so `sound_room_apply` (618–628) and the aux-send (703) then target handle 0 / a dead context's handles, and occlusion probing runs against a reverb that does not exist.
- Trigger: double-init / audio restart where the second device lacks EFX or EFX setup fails; latent with today's single init/deinit callers, same as F2.
- Effect: OpenAL errors on every room-apply/voice creation, silently dead reverb despite "EFX enabled" state; possible handle collision if the new context reuses the stale numeric handles.
- Suggested fix: at top of `sound_efx_init`, `efx_ok = 0; fx_slot = fx_reverb = 0; room_head = room_filled = 0;` before any early return.

## Suspected issues / needs runtime test
(S3/S4 removed in verification pass 1 — disproved by caller branch structure and dt clamping; IDs kept stable.)

### [S1] Reloading a wav deletes its old buffer while voices may still be playing it; error ignored, handle overwritten — Severity: Medium (suspected)
- Location: 962–964. Evidence: `if(wav->openal_buffer) alDeleteBuffers(1, &wav->openal_buffer); wav->openal_buffer = buffer;`
- Why suspected: OpenAL implementations may reject deletion of a buffer still attached to a source (AL_INVALID_OPERATION); the code neither checks nor retries, and overwrites the only handle — so a rejected delete leaks the buffer permanently, one per reload-while-playing. `sound_reload` is used for skin sounds (skins.c:386), i.e. plausibly while that weapon sound is playing. If deletion instead succeeds/deferred, behaviour is fine — hence suspected.
- Test: play a long sound, `sound_reload` its wav mid-playback, check `alGetError()` after 963 and buffer count over repeated reloads. Fix regardless: retire old buffers to a pending-delete list reaped when no voice references them, or check error and keep handle for later deletion.

### [S2] Auxiliary sends never requested in context attributes; reverb may silently not connect on some implementations — Severity: Medium (suspected)
- Location: 1057 (`int attrs[] = {ALC_HRTF_SOFT, ALC_TRUE, 0};`), 703 (aux send, error discarded per F6).
- Why suspected: EFX implementations may default `ALC_MAX_AUXILIARY_SENDS` to 0/low unless requested at context creation; `efx_ok` is set (1031) without ever verifying a send is accepted, so "EFX reverb enabled" can log while no voice actually feeds the slot.
- Test: query `ALC_MAX_AUXILIARY_SENDS` after init on target platforms; check error after first aux-send. Fix: add `{0x20003 /*ALC_MAX_AUXILIARY_SENDS*/, 1}` to attrs (with the existing fallback retry), verify/log the granted count.

### [S5] Unvalidated position/velocity/gain inputs; `sound_position/velocity` dereference without null/dead-handle checks — Severity: Low (suspected)
- Location: 633–695 (x/y/z/vx/vy/vz/gain unchecked), 748–766 (`if(!sound_enabled || s->local)` — no `!s`, no `s->openal_handle` check).
- Why suspected: NaN player position (network/demo input) ⇒ NaN source position (inaudible voice held to end of sample), and NaN distance in the steal visitor (480–481) means such a voice can never be chosen as victim. Negative gain ⇒ `AL_GAIN` error caught at 696 and the sound silently dropped; NaN gain/position handling is implementation-dependent (error/drop, or a stored NaN and a silent tracked voice). `sound_position(NULL,...)` crashes; on a stolen voice (handle 0) it issues `alSource3f(0,...)` polluting error state. No in-tree callers of position/velocity were found, neither is declared in sound.h, and `struct Sound_source` is file-local; the only caller is internal (`sound_update_single`, 786–790), so the external export surface is dead.
- Test: grep/link-check callers; fault-inject NaN pos. Fix: finite-check inputs in createEx (drop or clamp), guard `!s || !s->openal_handle`, or make the two functions static/remove.

### [S6] Two unchecked-failure paths can strand voices: uninitialized `source_state`, untracked playing source if `entitysys_add` fails — Severity: Low (suspected)
- Location: 778–783 (`int source_state; alGetSourcei(...); if(source_state == AL_STOPPED...)`), 726–727 (`entitysys_add(&sound_sources, &s);` after successful play).
- Why suspected: If `alGetSourcei` ever fails (invalidated handle/context), `source_state` is read uninitialized. If `entitysys_add`'s realloc fails (entitysystem.c:71–75: `void` return, silently returns on overflow/realloc failure, so the caller cannot tell), the source is already playing yet untracked — never reaped, voice leaked until context death.
- Test: fault-inject realloc failure / invalid handle. Fix: initialize `source_state = AL_STOPPED`; add to the list before play, or check a success return from add and free on failure.

### [S7] Reverb character: unfiltered wet send through walls — Severity: Low (suspected, perceptual)
- Location: 703 (`AL_AUXILIARY_SEND_FILTER, fx_slot, 0, 0` — send filter 0 = none), 594–624.
- Why suspected: Occlusion muffles only the direct path; the reverb feed stays full-HF, so a shot behind a wall can still excite bright reverb (gain duck applies, HF duck doesn't). The decay mapping itself is not saturated as a radius-squared reading would suggest: for uniform hit distance R, `roomVolume/roomArea = R/3`, so decay ≈ 0.134·R sec (R=3 → ~0.40 s, R=10 → ~1.34 s; the 4.91 s cap needs R≈36.6, near the 40-block ray range). The `reflections⁴·feedbackness³` late gain is very steep (0.0027 at 0.5/0.5 vs 0.34 fully enclosed), and for mean hit distance >~34.3 the reflections delay (621, cap 0.3) exceeds the late-reverb delay cap (622, 0.1). This may be faithful YSR tuning; only listening tests can judge.
- Test: A/B through-wall gunfire and small room vs hall; log decay/late values. Fix if confirmed: attach the occlusion lowpass (or a second filter) as send filter; revisit late-gain exponent/delay caps.

### [S8] WAV upload transiently holds decoded + downmix copies; a huge/crafted wav can force multi-GB allocation — Severity: Low (suspected)
- Location: 925–957. Validation (927–932) is good (channels/rate/divisibility/`INT_MAX` caps, `free` matches dr_wav's default malloc allocator, dr_wav.c:705–706), but frames may still approach `INT_MAX/2` (~2.1 GB mono output; a stereo file is ~4.3 GB decoded plus a ~2.1 GB downmix copy at 936, bounded in practice by the actual file size dr_wav must read), before OpenAL rejects or accepts it. Reachable via skin-pack wavs through `sound_reload` (skins.c:386) — local content, so impact is a hang/OOM-kill on load rather than remote exploit.
- Test: feed a several-hundred-MB / high-channel wav. Fix: cap duration/bytes per sound class (e.g. reject >64 MB decoded), downmix in place into the decoded buffer.

## Gameplay / physics / feel risks
- F1 is the headline feel issue: distance information is compressed (full gain to 25 blocks, long audible tail), so footsteps/reloads/builds telegraph position far beyond their design ranges; gun gain 3.0 (675) plus listener gain up to 1.0 also risks mixer clipping for own/local gunfire, and overrides any caller-supplied volume for those three wavs (744–746 path included).
- Voice stealing (472–486) picks purely by squared distance: a far explosion or the tail of a long sound is stolen before a nearer trivial tick, sticky reloads can be cut, and if all voices are local (UI/intro) a new sound is simply dropped (657–658) with no priority for e.g. own gunshot. Ambient rain/snow/dust (3 voices) are outside the pool and never stealable/yielding.
- Occlusion discontinuity: sources <1 block away are always clear (510–511) but at 1.01 blocks behind a wall jump to full muffle; grid offsets ±0.2 (518) start inside geometry for wall-hugging sources, giving partial occlusion even with a clear centre ray. Smoothing (798) softens but does not remove the step. A blocker within 0.5 blocks of the listener is ignored for every sample (`hit.distance < sample_dist - 0.5F`, 522), so a wall-hugging listener can hear through a wall that would occlude from farther back.
- Ambience starts at full gain instantly (266/342/416) and fade-cancel snaps back to full (248–253) — audible pops; no fade-in, no weather-intensity scaling, rain target 1.0 vs snow/dust 0.45.
- All audio is forced mono (935–944): stereo ambience/intro/chat lose their image, and out-of-phase stereo content can partially cancel in the average. Necessary for positional sources, not for local/ambient ones.
- Doppler/air-absorption/reverb-delay use inconsistent distance scales (`SOUND_SCALE 0.6` applied to positions/velocities, default speed-of-sound unadjusted, reverb delay from unscaled `sz/343`, 621–622) — each individually subtle, collectively the spatial model is approximate. Listener orientation basis (874–877) is at least orthonormal at all pitches, fixing the old degenerate-up bug as the comment describes (sign convention vs camera not independently verified).
- F4 (fps-dependent room/occlusion) and S7 (wet-through-walls, decay saturation) also belong here; not duplicated.

## Suggestions (not bugs)
1. Table-drive the three ambience clones (228–457, ~230 lines) into one struct+functions — removes the state-reset divergence class (F2) and makes any future dt guard single-point. Low risk, mechanical.
2. Distance LOD for occlusion (F3) plus an audibility gate using F1's gain model; biggest perf win in fights. Medium effort, needs listening sanity check.
3. Keep a stereo path for local/ambient buffers (skip downmix when `channels==2` and the sound is only used locally/ambiently). Small effort; watch buffer-format bookkeeping in `Sound_wav`.
4. Query and log granted `ALC_MAX_AUXILIARY_SENDS`, mono-source count, and HRTF status with error checks (S2, 1072–1076); request sends in context attrs. Tiny effort, ends silent-degradation guessing.
5. Clamp/validate at API edges: `sound_volume` to [0,1] (callers already clamp settings.volume to 0–10, config.c:591/hud.c:5270–5276, so this is defence in depth), gain/position finiteness (S5), invalid `enum sound_space` handling. Tiny effort.
6. Replace bare `alGetError()` clears with a log-once helper so cross-subsystem OpenAL errors surface in dev builds (F6). Tiny effort.
7. Set `alSpeedOfSound(343.3F*SOUND_SCALE)` (or document why not) so Doppler/air-absorption match scaled units. One line; A/B listen.
8. `randf` (461–463) is safe as-is: `ms_rand` is defined at main.c:104–107 returning `(seed>>16)&0x7FFF` ∈ [0,32767], so room-probe `sqrtf(1-c*c)` (554) and pitch (674) stay in range; no clamp needed.

## Cross-file checks
- sound.h:43 `SOUND_SCALE 0.6F`; 45–54 `enum sound_space`/`struct Sound_wav{min,max}` — F1 arithmetic. Only wav min/max read in `src/` is skins.c:386–387 feeding them back into `sound_reload` — F1 stands for attenuation/culling.
- Callers: main.c:1975 `sound_init`, 2355 `sound_deinit` (once each — F2 latency), ambience updates are alternatives, not double: in-world fixed-step loop main.c:3021/3029/3037 `*_update(step)` vs else-branch 3063–3065 `*_update(dt_float)`, with `dt=fmax(...,0.0)` (2919) and `step=fmin(dt,1/60)` (2986) — no double-speed fade and no negative dt from in-tree callers; skins.c:386 `sound_reload` (S1/S8); smoke_ext_turrets.c:404 `sound_create_volume`; config.c:591, hud.c:5270–5276/8267 volume clamped 0–10 then /10. Assignments to `sound_enabled` outside sound.c: none — F2.
- common.h:134–135 `distance3D` is squared distance (steal ordering correct); 153 `PI`; 199 `ms_rand` declaration; definition main.c:104–107 returns [0,32767] (Sug.8).
- entitysystem.h:40–52 / entitysystem.c:28–69: create zeroes buffer/count, destroy frees+memsets (double-deinit of the list itself is safe), iterate callback-true removes, add reallocs via temp and silently returns `void` on overflow/realloc failure (71–75 — S6 verified).
- camera.h:71–73 + camera.c:389–411/428: `camera_hit_terrain` accepts non-unit direction (pick normalizes, camera.c:491/498–500; `aabb_intersection_ray` scales t by direction length, aabb.c:61–62, so `hit.distance` is Euclidean, FLT_MAX on miss) — occlusion probe's unnormalized rays and reused `hit` struct are safe.
- file.c:152–195: `file_exists`/`file_load_sized` are Android-aware — reload's existence pre-check (974) is not an APK bug.
- dr_wav.c:665–677, 705–706, 3374/3501/3544/3588: decode returns malloc'd samples — `free(samples)` in upload is allocator-correct.
- Arithmetic spot-checks: full-occlusion duck 0.85 / HF 0.63; open-sky decay 0.161·8/24/0.4≈0.134; room-ring flush ≈3.2 s at 60 fps.

## Coverage statement
Read every line 1–1155 of src/sound.c (single numbered pass) plus the cross-file snippets listed above; verification pass 1 additionally resolved the ambience-update branch structure and dt clamping (main.c:2919/2986/3021–3065), the `entitysys_add` failure tail (entitysystem.c:71–75), the `ms_rand` definition/range (main.c:104–107), and Euclidean `hit.distance` for unnormalized rays (camera.c:491/498–500, aabb.c:61–62). Not verified: camera forward/up sign convention vs the orientation basis (874–877); OpenAL Soft's exact behaviour for deleting attached buffers, default aux-send count, and effect re-attach (S1/S2/S7 need runtime tests); actual in-game mix/performance. No claim is made about files or line ranges beyond those listed.

## Verification pass 1
- Source lines re-read: 1155; findings checked: 15 (F1–F7, S1–S8) plus coverage/gameplay/suggestions; corrections: 12 — (1) F1: wav min/max are read once in src/ (skins.c:386–387, fed back into sound_reload), not nowhere; (2) F4: default EAXReverb is audible before first room_apply, not no reverb; (3) F5: air absorption is an EFX property, correctly gated — only the duck is needlessly gated; (4) F7: sole caller ignores the return value, effect is latent not current; (5) S7: decay is ~0.134·R sec, not radius-squared/saturating — section rewritten, wet-send claim kept; (6) S5: position/velocity undeclared in sound.h with only an internal caller, NaN-gain claim softened to implementation-dependent; (7) S6: entitysys_add failure tail verified (void, silent return, entitysystem.c:71–75); (8) S8: stereo size arithmetic corrected (~4.3 GB decoded + ~2.1 GB downmix); (9) Sug.8: ms_rand range verified [0,32767] at main.c:104–107, clamp suggestion withdrawn; (10) Sug.5: removed unproven sticky player-pointer assert suggestion; (11) gameplay: added listener-side 0.5-block occlusion tolerance (522); (12) cross-file/coverage-statement citations updated (ambience branch + dt clamp, camera/aabb Euclidean distance, ms_rand, entitysys_add); false positives removed/downgraded: S3 removed (in-tree dt is clamped >= 0, main.c:2919/2986, so NaN/negative-dt wedge is not reachable from callers), S4 removed (the two ambience update sites are alternative branches — in-world loop vs else-branch — not double updates), F7 and S7 narrowed/downgraded in effect/claim with severity unchanged; missed findings added: F8 (efx_ok never cleared in sound_efx_init, stale/zero handles on re-init); promoted: none; coverage fixes: table already tiled 1–1155 contiguously with matching block names/ranges — only ID mapping fixed (ambience rows S3/S4 -> OK, createEx row +S6, efx_init row +F8, sound_init row +S2); remaining unverified: camera orientation sign convention, OpenAL Soft attached-buffer deletion / default aux-send count / effect re-attach behaviour (S1/S2), actual in-game mix and performance.
