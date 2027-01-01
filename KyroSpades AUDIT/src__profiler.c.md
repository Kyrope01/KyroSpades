# Audit: src/profiler.c

- Lines/bytes: 273 lines, 9028 bytes.
- Role: CPU frame profiler. It times the whole frame plus nine named stages (net-in, physics, chunks, scene, postproc, hud, net-out, sound, swap) using QPC on Windows / `CLOCK_MONOTONIC` on Linux/macOS (`clock()` fallback elsewhere), keeps a 240-frame rolling window with running sums for the F9 overlay, and can stream per-frame timings to a CSV file. All state is file-static globals; the only callers found are in `src/main.c`.
- Overall risk verdict: **Low overall, one Medium.** No memory-safety, OOB, or gameplay-affecting defects found — stage indices are range-checked everywhere, buffers are fixed-size, and results only feed an overlay/CSV. The one real bug is a state-machine flaw: toggling the profiler on mid-frame (which is exactly where the F9 handler sits) records a garbage first frame that pollutes the rolling average and CSV. Remaining findings are silent error swallowing and small numeric/format issues.

## Block-by-block coverage

| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1–18 | License header | GPLv3 notice | OK |
| 19–30 | Includes | stdio/string/stdbool; `windows.h` or `time.h`; `profiler.h` | OK; see Suggestion 5 |
| 31–47 | `PROF_SAMPLES`, `stage_names[]` | 240-sample window; 10 stage name strings indexed by enum | OK; order verified against `profiler.h:43–52`, no static assert (Suggestion 1) |
| 48–70 | `clock_now()` | QPC (cached frequency) / `clock_gettime(CLOCK_MONOTONIC)` / `clock()` fallback, returns seconds as double | S1 (unchecked API results), S3 (fallback semantics) |
| 71–93 | State globals | `prof_on`, frame/stage starts, depth counters, per-frame stage ms, ring buffers + running sums, CSV `FILE*`/counter/flush time | OK; F1 (no in-frame flag), F2 (sum representation) |
| 94–122 | `csv_write_header()`, `csv_write_row()` | Header + one row/frame, stages 1..9, flush at most every 5 s | F5 (write/flush errors ignored); S3 (locale) |
| 123–154 | `prof_init()` | Resets ring/sums/depths, closes old CSV, opens new CSV (64 KiB buffer, header, forces `prof_on`), sets enabled flag | F1 (partial reset), F3 (silent `fopen` failure) |
| 155–171 | `prof_shutdown()`, `prof_enabled()`, `prof_toggle()` | Close CSV + disable; getter; bare flag flip | F1 (toggle/shutdown don't invalidate partial frame) |
| 172–182 | `prof_frame_begin()` | If enabled: zero stage ms/depths, stamp `frame_start` | OK in isolation; skipped entirely when off, which is F1's setup |
| 183–201 | `prof_stage_begin/end()` | Range-check stage, depth-count nesting, outermost span accumulates into `stage_frame_ms` | OK; S2 (unbalanced span silently dropped) |
| 202–230 | `prof_frame_end()` | Frame ms, evict oldest sample from sums, store float samples, add to sums, advance ring, write CSV row | F1 (accepts end-without-begin), F2 (float/double sum drift) |
| 231–249 | `prof_frame_ms_avg()`, `prof_stage_ms_avg()`, `prof_stage_pct()` | Rolling averages; stage % of frame with small-frame guard | OK for current caller (loops from stage 1); Suggestion 2 |
| 250–259 | `prof_stage_name()`, `prof_stage_count()` | Bounds-checked name lookup (`"?"` fallback), enum count | OK |
| 260–273 | `prof_format_ms()` | Clamps negatives, prints 2/1/0 decimals by magnitude via `snprintf` | F4 (NaN/Inf, rounding width) |

## Confirmed bugs

### [F1] Toggling on mid-frame records a garbage frame (stale `frame_start` + stale stage times) — Severity: Medium; Category: logic / state machine
- Location: lines 169–171 (`prof_toggle`), 175–182, 203–230; trigger site `src/main.c:3086`.
- Evidence:
  ```c
  void prof_toggle(void) { prof_on = !prof_on; }
  void prof_frame_begin(void) { if(!prof_on) return; ... frame_start = clock_now(); }
  void prof_frame_end(void)   { if(!prof_on) return;
          double frame_ms = (clock_now() - frame_start) * 1000.0; ... }
  ```
- Why wrong: there is no "frame in progress" flag. `prof_frame_begin`/`prof_stage_*`/`prof_frame_end` each independently sample `prof_on`, so a frame whose begin was skipped (profiler off) but whose end runs (toggled on in between) is recorded using whatever `frame_start` and `stage_frame_ms[]` were left over. `stage_frame_ms` is only cleared in `prof_frame_begin`, so on re-enable stages that ran before the toggle point retain their values from the last enabled frame, and stages after it add on top of the stale values for the same stage (on first-ever enable `stage_frame_ms` is still zero, so only `frame_ms` is garbage).
- Trigger/specific case: this is the normal F9 path, not a hypothetical. In `main.c`, `prof_frame_begin()` is at line 2915, the F9 `prof_toggle()` at line 3086, and `prof_frame_end()` at line 3204 — the toggle is mid-frame. First-ever enable: `frame_start` is still its static `0.0`, while `clock_now()` is seconds-since-boot (monotonic/QPC), so `frame_ms` is e.g. ~86,400,000 ms after one day of uptime. Re-enable after 60 s off: `frame_ms` ≈ 60,000 ms (time since the last enabled frame's begin). Toggling off mid-frame is benign by comparison (frame simply not recorded), and a double `prof_frame_end()` or end-after-`prof_init`/`prof_shutdown`+toggle has the same root cause; `prof_init` also fails to reset `frame_start`/`stage_frame_ms`/`stage_start` (lines 126–134), and `prof_shutdown` leaves the ring/sums live so a later toggle resurrects pre-shutdown samples (header documents stats staying valid while disabled, but not resurrection after shutdown).
- In-game/runtime effect: diagnostic only, but exactly when the user asked for diagnostics. The bogus sample enters the 240-frame window: overlay "cpu …ms" average is inflated by `bogus/240` for ~4 s at 60 fps once the window is full (≈ +250 ms after a 60 s off period; astronomically more on first enable, also making every stage % read ~0%), and one huge row lands in the CSV, skewing any offline mean/percentile analysis. No gameplay state is affected.
- Suggested fix: add `static bool frame_active;` — set true in `prof_frame_begin`, clear in `prof_frame_end`, and make `prof_frame_end`/stage calls no-op unless `frame_active`. Also clear `frame_active` (and zero `stage_frame_ms`/`frame_start`) in `prof_toggle` when turning on, `prof_init`, and `prof_shutdown`. A cheap belt-and-braces addition is rejecting non-finite or absurd `frame_ms` (e.g. `< 0` or `> 60000`) in `prof_frame_end`, which also hardens S1.

### [F2] Rolling sums drift: double added, float evicted — Severity: Low; Category: numeric correctness
- Location: lines 210–222.
- Evidence: `sum_frame_ms += frame_ms;` (full double) but eviction does `sum_frame_ms -= (double)sample_frame_ms[sample_head];` (the float-rounded stored value); same pattern for `sum_stage_ms`.
- Why wrong: each sample leaves a permanent residue of `frame_ms - (float)frame_ms` in the sum after eviction; residues accumulate over the process lifetime instead of cancelling.
- Trigger/specific case: always, but tiny at normal magnitudes — verified arithmetic: at 16.666 ms the per-sample residue is ~3.7e-7 ms, so even 10⁶ frames of worst-case same-sign residue shift the 240-frame average by only ~0.0015 ms. It only becomes visible combined with F1-scale bogus samples (a 60,000 ms sample leaves up to ~0.002 ms residue; still negligible) or multi-day sessions.
- In-game/runtime effect: sub-display-precision error in overlay averages; sums can also drift slightly negative, though `prof_format_ms` clamps the display and `prof_stage_pct` guards small frames.
- Suggested fix: add the stored value to the sums: `sum_frame_ms += (double)sample_frame_ms[sample_head];` (likewise stages), making add/evict exactly symmetric.

### [F3] CSV `fopen` failure is completely silent — Severity: Low; Category: ignored error
- Location: lines 142–153; caller `src/main.c:2805–2807`.
- Evidence: `csv = fopen(path, "w"); if(csv) { ... prof_on = true; }` — no `else`, no return value, no log.
- Why wrong: the caller cannot distinguish "CSV logging" from "path unwritable". Worse, `main.c` logs `"CPU frame profiler enabled, csv: %s"` based only on `prof_enabled()` and the requested path, so with `--profiler`-style enable + bad path it affirmatively claims CSV logging that isn't happening; with enable=false + bad path, `prof_on` stays false and nothing is logged at all — the user gets no profiler and no explanation.
- Trigger/specific case: CSV path in a non-existent/read-only directory, or a directory passed as the path.
- In-game/runtime effect: a profiling session silently produces no file; discovered only after the session.
- Suggested fix: have `prof_init` return `bool`/status or log inside the `else` branch (the file currently has no logging dependency, so a return value the caller checks is cleaner); at minimum the caller log should reflect actual CSV state, e.g. expose `prof_csv_active()`.

### [F4] `prof_format_ms` prints `nan`/`inf` and can break its own width tiers — Severity: Low; Category: edge case / formatting
- Location: lines 261–273.
- Evidence: `if(ms < 0.0) ms = 0.0; if(ms < 10.0) "%.2f" else if(ms < 100.0) "%.1f" else "%.0f"`.
- Why wrong: NaN fails every comparison and falls to `%.0f`, printing `nan`; `+Inf` prints `inf`; `-0.0` is not `< 0.0` and prints `-0.00`. Rounding also crosses tiers: 9.999 → `10.00` (5 chars, wider than the `<10` tier implies) and 99.99 → `100.0`, misaligning the overlay's `%5s` column. Buffer safety itself is fine (`snprintf`, NULL/zero-size checked, caller's `ms[16]` is ample).
- Trigger/specific case: NaN/Inf only via S1-style clock failure or F1-scale values (finite, so merely huge digits); tier-crossing happens for ordinary ~9.995–9.999 ms averages.
- In-game/runtime effect: cosmetic overlay glitches; `nan` in the overlay would be the only visible symptom of S1.
- Suggested fix: `if(!(ms >= 0.0)) ms = 0.0; else if(ms > 9999.0) ms = 9999.0;` (first branch catches NaN and negatives, second catches `+Inf` and caps width; add `if(ms == 0.0) ms = 0.0;` for `-0.0`).

### [F5] CSV write/flush/close errors ignored; frame counter advances regardless — Severity: Low; Category: ignored error
- Location: lines 97–122, 136–140, 156–161.
- Evidence: every `fprintf`/`fflush`/`fclose`/`setvbuf` return value is discarded; `csv_frames++` (line 114) runs whether or not the row was written; `csv_last_flush = now` (line 120) is set even if `fflush` failed, delaying the next flush attempt by 5 s.
- Why wrong: on disk-full/quota/removable-media removal, the CSV silently truncates while frame numbering continues, so the file looks like a complete, contiguous capture. `setvbuf` failure just falls back to default buffering (harmless), but is likewise invisible.
- Trigger/specific case: filling the disk during a long capture; closing on a failing filesystem in `prof_shutdown`.
- In-game/runtime effect: silently incomplete profiling data; no crash.
- Suggested fix: check `fprintf`/`fflush` results at flush points; on first error, log once (or set a flag the caller can poll) and stop writing rather than emitting a misleading partial file.

## Suspected issues / needs runtime test

### [S1] Unchecked clock API results can poison the sums permanently — Severity: Low (suspected); Category: portability / numeric
- Location: lines 51–70, interacting with 207–222.
- Evidence: `QueryPerformanceFrequency(&freq); freq_ready = true;` then division by `(double)freq.QuadPart`; `clock_gettime(CLOCK_MONOTONIC, &ts);` with `ts` otherwise uninitialized.
- Why suspected: if QPC frequency query failed, `freq` is 0 → `clock_now()` returns ±Inf → `frame_ms` = Inf − Inf = NaN → `sum_*_ms` becomes NaN and stays NaN forever (eviction subtracts NaN), so the overlay shows `nan` (F4) until re-init. If `clock_gettime` failed, `ts` is uninitialized stack — technically UB-adjacent garbage timings. In practice QPC is guaranteed on Windows ≥ XP and `CLOCK_MONOTONIC` on Linux/macOS, so this is unreachable on current targets; `QueryPerformanceCounter`'s result is likewise unchecked.
- How to test: fault-inject by stubbing the calls (link-time wrap or a debug build with a forced failure flag) and confirm the overlay/CSV behaviour; then apply the F1 fix's non-finite rejection plus checking return codes and falling back to a safe clock.

### [S2] Unbalanced/overlapping stages are silently dropped or double-counted — Severity: Low (suspected); Category: logic
- Location: lines 179–180, 184–201, 244–249.
- Evidence: `prof_frame_begin` memsets `stage_depth` to 0, so a stage begun but never ended in a frame contributes 0 ms with no diagnostic; distinct overlapping stages (A inside B) each accumulate their full span, so `prof_stage_pct` values can sum to >100% with no clamping.
- Why suspected: the grep of call sites shows matched begin/end pairs, several inside conditionals (`PROF_POSTPROC` main.c:1497/1754, `PROF_HUD` 1789/1894, `PROF_PHYSICS` 2955/3056), but whether any early return between a pair skips an end was not verified (would require reading those `main.c` functions). Current stage layout appears sequential, so >100% is not expected today. Same-stage nesting is handled correctly by the depth counter (outermost span only).
- How to test: debug-build assertion in `prof_frame_end` that all `stage_depth[] == 0` before recording; run through menus/world load/postproc toggles and see if it trips. Optionally credit an unclosed stage up to frame end instead of dropping it.

### [S3] Fallback clock and locale assumptions — Severity: Low (suspected); Category: portability
- Location: lines 63–69, 100–113, 267–272.
- Evidence: `#elif defined(CLOCK_MONOTONIC) || defined(__linux__) || defined(__APPLE__)` … `#else return (double)clock() / CLOCKS_PER_SEC;` and `fprintf(csv, ",%.3f", …)`.
- Why suspected: on a platform without `CLOCK_MONOTONIC` (and not Windows/Linux/Apple), `clock()` measures CPU time, not wall time — swap/vsync waits and sleeps vanish from timings, and 32-bit `clock_t` wraps (~72 min at `CLOCKS_PER_SEC=1e6` on some libcs), producing negative frame times that nothing clamps. The `#elif` also means a hypothetical Linux without `CLOCK_MONOTONIC` defined would fail to compile rather than fall back. CSV `%.3f` would emit decimal commas under a comma-decimal locale, corrupting columns — but cross-file check shows the client never calls `setlocale` (per comment at `src/pie_menu_ext.c:245–246`), so this is latent only.
- How to test: build/run on such a target, or temporarily `setlocale(LC_ALL, "de_DE.UTF-8")` and inspect the CSV. Fix if ever needed: `CLOCK_MONOTONIC_RAW`/platform shim, clamp negative deltas, write CSV with a locale-independent formatter.

## Gameplay / physics / feel risks

N/A for gameplay/physics: profiler outputs feed only the overlay text and CSV (verified call sites); nothing reads them back into `dt`, physics, or input. Two measurement-feel notes, cross-referenced rather than duplicated: (1) F1 makes the overlay actively misleading for seconds after pressing F9 — the moment a user is likely checking whether a settings change helped. (2) Self-perturbation is small but real: when CSV is on, `csv_write_row`'s ~10 `fprintf` conversions run after `frame_ms` is computed (line 207 vs 229), so that cost is excluded from the recorded frame yet delays the next frame — recorded `frame_ms` slightly understates true frame period during capture. When disabled, cost is one branch per call site; when enabled, ~2 `clock_gettime`/QPC calls per stage plus small memsets — negligible hot-path impact. No GL state is touched by this file.

## Suggestions (not bugs)

1. **Designated initializers + `_Static_assert` for `stage_names`**. Benefit: future label swaps and NULL names become compile errors (current order verified correct against `profiler.h:43–52`). Risk/effort: trivial.
2. **Make `prof_stage_ms_avg(PROF_FRAME)`/`prof_stage_pct(PROF_FRAME)` return the frame average / 100%** instead of 0 (lines 238–249 reject `stage <= PROF_FRAME`; 100% only once samples exist, 0 before). Current caller loops from stage 1 and prints the frame line separately, so nothing is broken today, but the API is a trap for the next caller since `prof_stage_name(PROF_FRAME)` happily returns `"frame"`. Benefit: consistent API. Risk: none if documented; small behaviour change.
3. **Add a timestamp/elapsed column to the CSV and mark toggle gaps.** Rows currently have only a frame index that resets per `prof_init` and stays contiguous across F9 off/on gaps, so pauses are invisible in analysis. Benefit: captures are interpretable. Risk: breaks any existing CSV consumers' column assumptions — append columns at the end to minimise that.
4. **Document thread affinity in `profiler.h`.** All state is unsynchronized globals (including the lazy QPC frequency init, lines 53–60); all current call sites are in `main.c`, but nothing states stages must be begun/ended on the main thread. Benefit: prevents a future net-thread stage from introducing data races. Risk/effort: comment only.
5. **`#define WIN32_LEAN_AND_MEAN` / `NOMINMAX` before `windows.h`** (line 25). Benefit: faster compile, no macro leakage into this TU (currently harmless here). Risk: negligible.
6. **Use `uint64_t` for `csv_frames`** (line 92). `unsigned long` is 32-bit on Windows and wraps after ~4.29e9 frames (~2.3 years at 60 fps — unrealistic for one capture, hence suggestion not bug). Benefit: removes a platform asymmetry. Risk: format string change to `PRIu64`, trivial. Related dead weight: `sample_stage_ms[0]`/`sum_stage_ms[0]` (~1 KiB) are never used since loops start at stage 1.

## Cross-file checks

One batched grep over `/mnt/data/game_src_audit/src` (excluding `profiler.c`), snippets only:
- `src/profiler.h:42–54` — full enum: `PROF_FRAME=0`, `PROF_NETWORK_IN`, `PROF_PHYSICS`, `PROF_CHUNKS`, `PROF_SCENE`, `PROF_POSTPROC`, `PROF_HUD`, `PROF_NETWORK_OUT`, `PROF_SOUND`, `PROF_SWAP`, `PROF_STAGE_COUNT` (=10), matching `stage_names` order exactly. Why: verify `stage_names` size/order and the `stage <= PROF_FRAME` / loops-from-1 assumptions.
- `src/profiler.h:56–82` — API contract comments: CSV path forces overlay on (so line 151 is by design, not a bug), F9 toggles, stats valid while disabled, frame begin/end once per main-loop iteration. Why: judge F1/F3 against intended contract.
- `src/main.c:2805–2807` — sole `prof_init` call + enable log. Why: F3's misleading log; init happens once before the loop.
- `src/main.c:2915, 3083–3088, 3204` — `prof_frame_begin`, F9 `prof_toggle`, `prof_frame_end` positions. Why: confirms F1's mid-frame toggle trigger and that no stage is open at the toggle point (physics ended at 3056, sound begins at 3181).
- `src/main.c:1140–1142, 1280–1284, 1497/1754, 1789/1894, 2936–2938, 2955/3056, 3181–3197` — all stage begin/end call sites. Why: pairing/conditional structure for S2; all in `main.c`, none suggesting other threads.
- `src/main.c:536, 542–543, 565–580` — overlay: enabled check, loops from stage 1, `prof_format_ms` into `char ms[16]`, `%4.0f%%` percent display. Why: confirms Suggestion 2 is latent, F4 buffer safety, percent overflow display width.
- `src/main.c:2325–2326` — sole `prof_shutdown` in `deinit()`. Why: shutdown-then-toggle resurrection (F1) not reachable in current flow.
- `src/pie_menu_ext.c:245–247` — comment stating the client never calls `setlocale`. Why: downgrades S3's CSV decimal-comma risk to latent.
- Arithmetic check (same script): float-vs-double residue at 16.666 ms ≈ 3.7e-7 ms/sample, ~0.0015 ms average error after 10⁶ same-sign samples — basis for F2's Low severity.

## Coverage statement

Read every line of `src/profiler.c`, lines 1–273 (273 lines, 9028 bytes), in one numbered pass. Cross-file verification was limited to the grep snippets listed above; no other file was read in full. Not verified: whether any early return in `main.c` render/HUD functions skips a stage end (S2); actual runtime behaviour on Windows/macOS (QPC/`CLOCK_MONOTONIC` paths reviewed statically only); whether `prof_csv`/`prof_requested` in `main.c` come from CLI or config (affects only how surprising F3 is, not its existence). No build or execution was performed.

## Verification pass 1
- Source lines re-read: 273; findings checked: 9 (F1–F5, S1–S4, plus 6 suggestions); corrections: (1) S4 removed and all its references updated (coverage row 31–47, Suggestion 1, cross-file `profiler.h` bullet, coverage statement) — `profiler.h:43–52` enum order matches `stage_names` exactly; (2) F1 stale-stage scope clarified (first-ever enable has zeroed `stage_frame_ms`; stale values are a re-enable effect, and post-toggle stages add onto stale same-stage values); (3) F4 suggested fix now explicitly clamps `+Inf` via the `> 9999.0` branch; (4) unverified claim that the overlay draw sits inside the HUD stage removed from Gameplay notes (no call-site evidence in report); (5) wording precision: role line now notes the `clock()` fallback, Suggestion 2's 100% is qualified to when samples exist, Suggestion 4 call sites are in `main.c` (not literally all in the loop); false positives removed/downgraded: S4 removed (disproved by source/header); missed findings added: none; coverage fixes: none to ranges — table already tiles 1–273 contiguously (only the 31–47 verdict cell changed under correction 1); remaining unverified: S2 early returns between stage begin/end pairs in `main.c`, S1/S3 runtime/platform behaviour, Windows/macOS execution, origin of `prof_csv`/`prof_requested`, and which stage (if any) the overlay draw is attributed to.
