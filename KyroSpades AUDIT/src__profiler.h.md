# Audit: src/profiler.h
- Lines/bytes: 84 lines, 3310 bytes. Role: public API for a lightweight per-frame CPU stage profiler — stage enum, init/shutdown/toggle, frame/stage begin/end markers, rolling-average statistics, and an ms formatting helper. Header-only declarations; all logic lives in `profiler.c`, call sites in `main.c`.
- Overall risk verdict: **Low for the game, Medium for profiler correctness.** No executable code, no memory/GL/physics logic in-file, prototypes are correctly `(void)`-qualified and the header is self-contained. Findings F1-F4 are API-contract/documentation defects; F5 (promoted in verification) makes every mid-frame F9 enable inject one bogus huge frame sample into the rolling window. None can crash the game given the bounds/null checks verified in `profiler.c`. Confirmed: F1-F5. Suspected: S5-S6.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-18 | GPL license block | Copyright/warranty notice | OK |
| 19-34 | Design rationale comment | Why profiler exists; claimed disabled/enabled cost; GPU timing excluded | F3 (cost claim inaccurate) |
| 35-40 | Include guard + includes | `PROFILER_H` guard; `<stdbool.h>`, `<stddef.h>` for `bool`/`size_t` | OK; S6 (no `extern "C"`) |
| 41-54 | `enum prof_stage` | `PROF_FRAME=0`, 9 timed stages (network-in, physics, chunks, scene, postproc, HUD, network-out, sound, swap), `PROF_STAGE_COUNT=10` sentinel | F1 (FRAME validity/count semantics) |
| 55-62 | `prof_init/shutdown/enabled/toggle` decls + comment | Init with overlay flag + optional CSV path (CSV also enables overlay, F9 toggles) | F4, F5 |
| 63-71 | `prof_frame_begin/end`, `prof_stage_begin/end` decls | Frame sample bracketing; per-stage markers | F1, F5, S5 |
| 72-79 | Statistics decls | `prof_frame_ms_avg`, `prof_stage_ms_avg`, `prof_stage_pct`, `prof_stage_name`, `prof_stage_count`; comment promises validity while disabled over last `PROF_SAMPLES` frames | F1, F2 |
| 80-84 | `prof_format_ms` decl + `#endif` | `"12.3"`-style formatting into caller buffer | OK; F4 (contract undocumented) |

## Confirmed bugs
### [F1] `PROF_FRAME` is a valid enum value but invalid for most stage APIs, and `prof_stage_count()` includes it — Severity: Low; Category: API contract / silently wrong stats; Location: lines 42-54, 70-79
Evidence: `PROF_FRAME = 0, /* whole frame, measured automatically */` … `PROF_STAGE_COUNT`; header never states FRAME is excluded from stage calls. Cross-file: `profiler.c:185,193` `if(!prof_on || stage <= PROF_FRAME || stage >= PROF_STAGE_COUNT)` (begin/end no-op for FRAME), `profiler.c:239` same guard in `prof_stage_ms_avg`, but `profiler.c:252` `if(stage < 0 || stage >= PROF_STAGE_COUNT)` in `prof_stage_name` (FRAME *is* valid there), and `profiler.c:258` `return PROF_STAGE_COUNT;` (=10, including FRAME).
Why wrong: The natural loop `for (s=0; s<prof_stage_count(); s++) prof_stage_ms_avg(s)` — and explicitly asking for the whole-frame stage average/percentage — silently yields 0 ms / 0% for FRAME instead of the frame time, while `prof_stage_name(PROF_FRAME)` succeeds, reinforcing that FRAME looks usable. Current `main.c:542,571` callers work around this by starting at `s=1`, knowledge that exists nowhere in the header.
Trigger: Any new caller iterating from 0 or querying `PROF_FRAME` stats. Effect: Overlay/CSV-adjacent reporting shows a bogus 0.0 ms whole-frame row; optimisation decisions misled. No crash (guards exist).
Suggested fix: Document per-function valid range (`PROF_NETWORK_IN..PROF_SWAP` for begin/end/avg/pct; FRAME only for name), or better make `prof_stage_ms_avg(PROF_FRAME)` return `prof_frame_ms_avg()` and pct return 100. Rename/document count as "including FRAME; iterate 1..count-1".

### [F2] Rolling-window size `PROF_SAMPLES` is referenced but not defined/exported; stale/empty stats are indistinguishable from real zeros — Severity: Low; Category: documentation / stale data; Location: lines 73-77
Evidence: `/* Rolling window statistics (ms). Valid even when disabled: the window keeps the last PROF_SAMPLES frames it saw. */` — no `PROF_SAMPLES` definition anywhere in the header; it is private to `profiler.c:34` (`#define PROF_SAMPLES 240`). No sample-count/age/validity accessor is declared.
Why wrong: An includer cannot know the window is 240 frames (~4 s at 60 fps, ~1.7 s at 144 fps — frame-rate-dependent smoothing), cannot use the macro (compile error if tried), and cannot distinguish "no samples yet / profiler off for minutes, showing frozen history" from a genuine 0.00 ms. "Valid even when disabled" invites displaying stale numbers as current.
Trigger: Reading stats before first `prof_frame_end`, or after toggling off and on. Effect: Misleading overlay values; wrong perf conclusions.
Suggested fix: Export the constant (or state "240" in the comment) and add `int prof_sample_count(void)` / document that disabled stats are frozen and pre-first-frame stats return 0.

### [F3] "One predictable branch per call site" disabled cost is not achievable through this header — Severity: Low; Category: performance claim / design; Location: lines 27-30, 58-82
Evidence: `Cost when disabled: one predictable branch per call site.` But every entry point is a plain extern declaration, e.g. `void prof_stage_begin(enum prof_stage stage);` — no `static inline`, no macro fast-path on an exposed enabled flag.
Why wrong: Without LTO the compiler cannot inline across the TU boundary, so each of the ~20 calls/frame (frame begin/end + 9 stages × begin/end, per `main.c` call sites) is a real function call + argument setup + branch inside `profiler.c`, plus `prof_enabled()` calls. Still small in absolute terms, but the documented guarantee is false and the design forecloses the claimed cost on non-LTO builds (e.g. typical debug/dev builds where profiling matters most).
Trigger: Any non-LTO build. Effect: Negligible frame cost; mainly a false contract that may deter adding hotter stages.
Suggested fix: Either correct the comment ("one function call + branch") or expose `extern bool prof_on_flag;` with `static inline` wrappers that branch before calling the slow path.

### [F4] Lifecycle/error contracts undocumented and CSV failure unreportable; "CSV also switches overlay on" is conditional — Severity: Low; Category: API contract / ignored errors; Location: lines 56-62, 78, 82
Evidence: `void prof_init(bool enabled, const char* csv_path);` returns void. Verified impl: `profiler.c:142-152` empty string is treated like NULL, path is only passed to `fopen` (not retained, so no borrowed-pointer UAF), and `prof_on = true` at line 151 is *inside* `if(csv)` — if `fopen` fails, the line-57 promise "(the CSV path also switches the overlay on)" does not hold and the failure is reported nowhere. Also verified safe but undocumented in the header: double-`prof_init` closes any previous CSV and resets samples (`profiler.c:126-140`), double-`prof_shutdown` is a no-op (`156-163`), `prof_stage_name` returns `"?"` (never NULL) for out-of-range stages (`252-253`), `prof_stage_pct` returns 0 when frame avg <= 0.0001 (`246-248`), and `prof_format_ms` tolerates NULL/zero-size, clamps negatives and always `snprintf`s (`261-272`; NaN/Inf merely format as `nan`/`inf`, truncated safely).
Why wrong: A caller cannot learn any of the above from the header, and a CSV open failure (unwritable directory) is silently indistinguishable from success — the user believes logging is on.
Trigger: CSV path in unwritable directory. Effect: Silent loss of CSV data; misleading log/overlay state. No crash/leak in current impl.
Suggested fix: Document ownership (path not retained), idempotency, empty-string, and the non-NULL/`snprintf` guarantees; consider `bool prof_init(...)` returning CSV-open success, and qualify line 57 with "on successful open".

### [F5] Toggling the profiler on mid-frame (the normal F9 path) injects a bogus huge frame sample — Severity: Medium (profiler correctness only); Category: state machine / wrong stats; Location: lines 57, 61-68 (impl `profiler.c:169-182,203-207`, caller `main.c:2915,3084-3086,3204`)
Evidence: `prof_frame_begin` returns early when disabled without setting `frame_start` (`profiler.c:175-182`; `frame_start` initialised 0.0 at line 76, otherwise stale from the last enabled frame). `prof_toggle` merely flips `prof_on` (`169-171`) with no reset/pending flag. In `main.c` the frame begins at 2915, F9 is polled and `prof_toggle()` called mid-frame at 3084-3086, and `prof_frame_end()` at 3204 then computes `(clock_now() - frame_start) * 1000.0` (`profiler.c:207`) and pushes it into the rolling window (eviction/count at 210-227).
Why wrong: On every off->on F9 press, that delta is time since an arbitrary stale/zero timestamp, not the frame duration — typically orders of magnitude too large. It then contaminates `prof_frame_ms_avg()` (and drives every `prof_stage_pct` toward 0) until it leaves the 240-sample window; stages begun after the toggle are also only partial-frame samples.
Trigger: Press F9 to enable the overlay (intended use). Effect: Absurd frame-ms average for ~240 frames (~4 s at 60 fps), exactly when the user starts inspecting timings. No gameplay/crash impact. (On->off mid-frame is safe: `prof_frame_end` no-ops.)
Suggested fix: Make `prof_toggle` set a pending flag applied at the next `prof_frame_begin`, or have `prof_frame_begin` always record/reset state even when disabled and suppress the first `prof_frame_end` after enabling; document the semantics in the header.

## Suspected issues / needs runtime test
### [S5] Threading and overlapping-stage semantics unstated — Severity: Low (suspected); Category: state machine; Location: lines 64-71
Evidence: No comment on calling from non-main threads (impl state at `profiler.c:74-89` is plain globals, no locking seen) or on overlapping *different* stages. Verified handled, contrary to wider original suspicion: nesting the same stage (`stage_depth[stage]++`, only outermost timed, `profiler.c:188-189`), end-without-begin (depth<=0 returns, `196-197`), and depth reset each `prof_frame_begin` (`180`); toggle-mid-frame is separately confirmed as F5. Why suspected: cross-thread calls would race; overlapping stages make percentages sum >100% (inclusive timing) which the header never states. Current `main.c` pairs all appear on the main loop. Test: call stage markers from a worker thread under TSan. Fix: document "main-thread only; nested/overlapping stages are inclusive".

### [S6] No `extern "C"` guards; generic include-guard name — Severity: Low (suspected); Category: portability; Location: lines 36-40
Evidence: plain declarations, guard `PROFILER_H`. Why suspected: including from any C++ TU gives C++ linkage and link errors against `profiler.c`; `PROFILER_H`/`PROF_` prefixes are generic enough to collide with third-party headers (guard collision = silently empty header). No C++ includer was found in the consulted greps (only `main.c:89`, `profiler.c:30` include it), so currently harmless. Test: compile a C++ TU including it and linking. Fix: add `#ifdef __cplusplus extern "C" { … }` and a project-prefixed guard.

## Gameplay / physics / feel risks
N/A directly — this header declares only profiling instrumentation; it contains no gameplay, physics, input, or rendering logic and cannot alter simulation. Indirect risk only via F1/F2/F5 (misleading timings driving bad optimisation choices) and F3 (small fixed per-frame call overhead). Stage comments (lines 44-52) mapping stages to subsystems were spot-consistent with `main.c` call-site ordering (network-in 2936, physics 2955, then chunks/scene/postproc/HUD inside display, sound/network-out/swap 3181-3189) and F9 at `main.c:3080-3086` confirms the line-57 key claim; the named functions inside each stage were not verified.

## Suggestions (not bugs)
1. Add a contract table comment: valid stage range per function, thread affinity, pairing rules, return-value guarantees (addresses F1/F4/F5/S5; low effort, zero risk).
2. Export `PROF_SAMPLES` (move the `#define` from `profiler.c:34` into the header) and add `prof_sample_count()` so overlays can show "warming up/stale" (F2; trivial).
3. `static inline` disabled fast-path wrappers around an exposed flag to actually deliver the line-27 cost claim (F3; small effort, needs care to keep CSV/toggle semantics), plus pending-toggle-at-frame-begin semantics (F5).
4. Mark query functions `[[nodiscard]]`-equivalent (`__attribute__((warn_unused_result))` guarded for portability) (catches ignored results; low risk). Do NOT mark `prof_format_ms` non-null: NULL/zero-size is explicitly tolerated by the impl (`profiler.c:262`).
5. Add `_Static_assert(PROF_STAGE_COUNT == 10, …)` or a comment that adding a stage requires updating `stage_names` in `profiler.c:36` (prevents name-array desync when extending the enum; trivial).
6. Project-prefix the include guard (`KYROSPADES_PROFILER_H`) and add `extern "C"` guards (S6; trivial, future-proofing).

## Cross-file checks
Batched greps over `src/` for all declared symbols (verification pass re-grepped definitions and call sites):
- `profiler.c:126,156,165,169,175,184,192,203,234,238,244,251,257,261` — every declared function has exactly one definition with matching signature; no missing/extra API.
- `profiler.c:185,193,239,252-253,258` — stage bounds guards, `"?"` name fallback and count semantics behind F1 (and disproving former S1).
- `profiler.c:34,78,83-89` — `PROF_SAMPLES 240` private to the .c file (F2); `stage_depth` nesting handling (narrowing S5).
- `profiler.c:142-152` — CSV fopen/conditional enable (F4); `169-182,203-207` + `main.c:2915,3086,3204` — mid-frame toggle sample bug (F5).
- `profiler.c:244-248` — pct zero-frame guard (disproving former S2); `261-272` — format NULL/clamp/snprintf safety (disproving former S3); `126-163` — init/shutdown idempotency, path not retained (disproving former S4).
- `main.c:89` / `profiler.c:30` — only includers (S6). `main.c:536,542-543,562-580` — overlay consumption, 16-byte ms buffer, loop-from-1 workaround (F1). `main.c:1140-3197` — all 9 stage begin/end pairs present. `main.c:2326,2749-2807,2915,3080-3086,3204` — single init/shutdown, frame bracketing, F9 toggle confirmed.
No whole other file read.

## Coverage statement
Read all 84 lines (3310 bytes) of `src/profiler.h`; block table tiles lines 1-84 contiguously with no gaps. Cross-file evidence is limited to the grep snippets listed above (definition heads plus targeted bodies for init/toggle/frame/format at `profiler.c:126-163,169-207,234-272`); `clock_now` internals, CSV row writing and functions inside each stage were not read. No runtime tests were run.

## Verification pass 1
- Source lines re-read: 84; findings checked: 10 (F1-F4, S1-S6); corrections: 8 — (1) header verdict/counts updated for F5; (2) coverage-table finding IDs updated (ranges already tiled 1-84 contiguously, no range fixes); (3) F4 rewritten with verified impl behaviour and conditional CSV-enable claim, crash/leak speculation removed (downgrade); (4) S1-S4 removed as disproven (below); (5) S5 toggle-mid-frame promoted to confirmed F5 and S5 narrowed to threading/overlap; (6) suggestion 4 non-null advice removed (NULL explicitly tolerated), suggestions 1/3 cross-refs updated; (7) cross-file checks rewritten with verification grep evidence incl. F9 confirmation; (8) coverage statement updated. Gameplay-section cross-refs updated under (1).
- False positives removed/downgraded: S1 removed (`prof_stage_name` returns "?" at profiler.c:252-253, never NULL); S2 removed (pct guard frame<=0.0001 at 246-248); S3 removed (format NULL/zero-size guard, negative clamp, snprintf at 261-272; NaN/Inf only display as nan/inf); S4 removed (double-init closes prior CSV/resets at 126-140, double-shutdown safe at 156-163, csv_path not retained); F4 effect downgraded (no potential crash/leak in current impl).
- Missed findings added: none new beyond promotion; F5 promoted from S5 (mid-frame F9 enable injects stale-timestamp frame sample, main.c:2915/3086/3204 + profiler.c:175-182/207).
- Coverage fixes: none to ranges; ID cells only.
- Remaining unverified: clock_now epoch/resolution (profiler.c:51 body not read, not needed for F5), CSV row contents, named functions inside each stage, S5 threading/overlap and S6 C++ linkage (runtime/compile tests not run).
