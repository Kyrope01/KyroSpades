# Audit: src/killfeed.c

- Lines/bytes: 38 lines, 1447 bytes.
- Role: Tiny pure-helper module for the kill feed. It computes the 3D eye-to-eye distance for a kill (returning -1 when either eye is still the all-zero "no position yet" sentinel), picks the chat colour code for the words of a kill line (white/red/green), and appends a `" from %.1f blocks"` suffix to a caller-owned line buffer with truncation. No state, no allocation, no GL; sole caller found is the kill-packet handler in `network.c`.
- Overall risk verdict: **Low.** No crash/memory bug is reachable through the one current caller, and the buffer-append arithmetic is correct for a NUL-terminated line. The weaknesses are numeric/input hygiene: non-finite or absurd eye positions (e.g. from a malformed/hostile server) flow through to a printed `inf` distance, and the append helper trusts `line` to be terminated within `size` instead of enforcing it. One cosmetic cross-file inconsistency is also confirmed: a local team/class change gets white words but a red side bar (F4).

## Block-by-block coverage

| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1–5 | Includes (`math.h`, `stdio.h`, `string.h`, `killfeed.h`) | All three system headers are used (`sqrtf`, `snprintf`, `strlen`/`strncat`); `size_t` comes via the header/`stdio.h`. | OK |
| 6–12 | `eye_valid` (static) + sentinel comment | Eye is "valid" iff any component is non-zero; all-zero (incl. `-0.0`) means no server position yet. | F1 (NaN/Inf pass as valid) |
| 13–22 | `killfeed_distance` | Returns -1 if either eye is the origin sentinel, else Euclidean distance via `sqrtf(dx*dx+dy*dy+dz*dz)`. | F1, F2, S3 |
| 23–29 | `killfeed_text_color` | Priority: team/weapon change → white, else local killed → red, else local made kill → green, else white. | F4 |
| 30–38 | `killfeed_append_distance` | Guards null/zero-size/negative-or-NaN distance, formats suffix into `char[32]`, appends with `strncat` bounded by remaining space. | F1, F2, F3, S2, S4 |

## Confirmed bugs

### [F1] Non-finite eyes/distances are accepted and printed as "from inf blocks" — Severity: Low; Category: edge case / untrusted input; Location: lines 10–12, 16–21, 32–34
- Evidence: `return x != 0.0F || y != 0.0F || z != 0.0F;` and `if(!line || size == 0 || !(distance >= 0.0F)) return;`
- Why wrong: `eye_valid` only rejects the exact origin. A NaN component compares `!= 0.0F` as true and ±Inf is non-zero, so a non-finite eye is "valid". The resulting distance is NaN or +Inf, not the documented `-1` sentinel (header, `killfeed.h:17–18`). NaN is then filtered only incidentally — the caller checks `distance >= 0.0F` (`network.c:1230`) and the `!(distance >= 0.0F)` guard rejects NaN — but **+Inf passes both checks** (`inf >= 0` is true) and is formatted verbatim. The same guard also accepts `-0.0`, which `%.1f` renders as `-0.0` (unreachable from `sqrtf`, but wrong for the API as written).
- Trigger/specific case: killer eye `(inf, 10, 10)`, victim eye `(10, 10, 10)` → `dx = inf`, distance `inf` → line gains ` from inf blocks`. Eye positions ultimately come from server packets, so a buggy/hostile server (or corrupted physics state) is the source; no finiteness check exists in this file or in the caller snippet consulted.
- In-game/runtime effect: Cosmetic garbage in the kill feed (`... killed ... from inf blocks`); no crash. NaN eyes silently suppress the suffix, which is the desired outcome but by accident rather than by the sentinel contract.
- Suggested fix: Reject non-finite input at the source and at the sink, using the in-tree bit-pattern test rather than `isfinite`: the build uses `-Ofast`/`-ffast-math` (`teamplay.c:38–39`), under which `isfinite` may be folded to true — exactly why `netfloat.h:27–39` provides `net_finite_f32` (see S4):
  ```c
  #include "netfloat.h" /* net_finite_f32: exponent-bit test, fast-math-safe */
  static int eye_valid(float x, float y, float z) {
      return net_finite_f32(x) && net_finite_f32(y) && net_finite_f32(z)
          && (x != 0.0F || y != 0.0F || z != 0.0F);
  }
  /* in killfeed_append_distance: */
  if(!line || size == 0 || !net_finite_f32(distance) || distance < 0.0F) return;
  distance = fabsf(distance); /* normalise -0.0 (sign-bit clear, signed-zero-safe) */
  ```

### [F2] Float squaring overflows to Inf for huge finite separations; suffix buffer then truncates — Severity: Low; Category: numeric overflow; Location: lines 18–21, 33–34
- Evidence: `return sqrtf(dx * dx + dy * dy + dz * dz);` and `char suffix[32]; snprintf(suffix, sizeof suffix, " from %.1f blocks", (double)distance);`
- Why wrong: `dx*dx` overflows float for `|dx| > ~1.84e19` (sqrt of FLT_MAX), and the subtraction itself overflows for opposite-signed extremes (e.g. `3e38f - (-3e38f)`), yielding `inf` on IEEE-754 even though the true distance is finite and representable. Separately, the 32-byte suffix only fits the full text for distances below ~1e16 (at 1e16 the formatted text is 32 chars, so `snprintf` silently drops the final `s`; larger values lose ` blocks` progressively). The `snprintf` return value is ignored, so this truncation is silent.
- Trigger/specific case: eyes 2e19 blocks apart (absurd for a real map, reachable only via bogus positions) → distance `inf` → same `from inf blocks` output as F1; a finite 1e17 distance → ` from 100000000000000000.0 bloc` (33-char text truncated to 31).
- In-game/runtime effect: Cosmetic only; real map coordinates (hundreds of blocks) are nowhere near these thresholds, and precision at map scale is fine.
- Suggested fix: Compute in double with `hypot`, casting *before* subtracting (casting the already-overflowed float `dx` would not help the opposite-signed-extremes case) and bounding the result before casting back to `float` (a finite double above `FLT_MAX` must not be converted): `double d = hypot(hypot((double)killer_x - victim_x, (double)killer_y - victim_y), (double)killer_z - victim_z); return d <= (double)FLT_MAX ? (float)d : -1.0F;` (needs `<float.h>`; `d <= FLT_MAX` also rejects NaN/Inf). And/or sanity-clamp against a maximum plausible map diagonal. Combined with F1's `net_finite_f32` check in the append helper, the suffix truncation becomes unreachable for absurd values only if a plausibility clamp is also applied (a finite 1e17 still truncates); checking the `snprintf` return (`>= (int)sizeof suffix`) would make any residual truncation explicit.

### [F3] `strlen(line)` reads past `size` if the line is not NUL-terminated within the buffer — Severity: Low; Category: memory safety / API contract; Location: lines 31–37
- Evidence: `size_t used = strlen(line); if(used + 1 >= size) return; strncat(line, suffix, size - 1 - used);`
- Why wrong: The header promises "truncating rather than overflowing" (`killfeed.h:22–23`), but the function never verifies that a NUL exists within the first `size` bytes before calling unbounded `strlen`. A full, unterminated buffer of length `size` causes an out-of-bounds read before the bounds check can run. (Given a terminated string, the arithmetic itself is correct: `used + 1 >= size` returns when no character fits, and `strncat(..., size - 1 - used)` always leaves room for the NUL; `used + 1` cannot wrap for any real string.)
- Trigger/specific case: A caller passing a completely filled, unterminated `char line[N]` with `size == N`. The sole current caller passes `m` filled by `snprintf` (`network.c:1201, 1231`), which always terminates, so this is **not reachable today** — it is a latent trap for the next caller, and the header does not state the termination precondition.
- In-game/runtime effect: None currently; potential OOB read/crash if a future caller hands in an unterminated buffer.
- Suggested fix: Bound the scan: `size_t used = 0; while(used < size && line[used]) used++; if(used + 1 >= size) return;` (portable equivalent of POSIX `strnlen`, which is not C11). Also document in the header that `size` must be the true capacity of `line`.

### [F4] Local team/class change gets white words but a red side bar — Severity: Low; Category: UI inconsistency; Location: lines 24–28 vs `network.c:1194–1198, 1233–1237`
- Evidence: Here `team_or_weapon_change` is checked first and returns white; the caller defines `int local_made_kill = p->killer_id == local_player_id && p->player_id != local_player_id;` (`network.c:1194`) and `local_was_killed = p->player_id == local_player_id` (1195), but its side-bar branch — under the comment "The entry's side bar follows the same rule as its words" (1233) — checks only `if(local_made_kill)` green, `else if(local_was_killed)` red, with no team/weapon-change exclusion.
- Why wrong: When the local player changes team/class, `player_id == local_player_id`, so `local_made_kill` is false and `local_was_killed` is true: words white (this function, per `killfeed.h:28–29`), bar red. That contradicts the caller's stated same-rule comment. (The originally suspected suicide case does **not** occur: `local_made_kill` explicitly excludes `player_id == local_player_id`, so a suicide is red words + red bar, consistently.)
- Trigger/specific case: Local player switches team or weapon/class; the resulting kill-feed entry ("... changed teams/weapons") shows white text with a red side bar, as if the local player had been killed.
- In-game/runtime effect: Cosmetic only; may briefly read as a death highlight for a voluntary change.
- Suggested fix: In the caller, check `team_or_weapon_change` first in the bar branch (white bar, matching the words), or pass `local_was_killed && !team_or_weapon_change` to the bar logic; ideally derive both colours from one priority decision.

## Suspected issues / needs runtime test

### [S2] Near-full line gets a partial suffix fragment (" fro", trailing space) — Severity: Low (suspected); Category: UI polish; Location: lines 35–37
- Evidence: The only space check is `if(used + 1 >= size) return;` — if even one character fits, a truncated prefix of `" from … blocks"` is appended.
- Why suspected: Truncation is documented behaviour, so this is not a contract violation; whether it ever looks broken depends on maximum name/weapon lengths against the caller's `char m[256]` (`network.c:1186`), which were not consulted. With long player names the feed could show `... killed ... fro`.
- How to test: Two maximum-length names plus longest weapon name; check whether the suffix is cut mid-word. Fix if seen: all-or-nothing append (only append if the whole suffix fits), which also reads better than an ellipsis in a kill feed.

### [S3] Distance uses eye positions at packet-processing time, not at shot time — Severity: Low (suspected); Category: gameplay feel; Location: lines 14–21 (by design), caller `network.c:1225–1231`
- Evidence: The function is stateless and the caller passes the players' *current* `physics.eye` when the kill packet is handled.
- Why suspected: If position updates for the victim's respawn (or the killer's movement after firing a slow projectile / during lag) are processed before the kill packet, the printed distance reflects post-kill positions, potentially spawn-to-killer rather than shot distance. Packet ordering guarantees were not verified.
- How to test: Kill a player who respawns instantly / long-range grenade kill while sprinting; compare printed distance against the known shot geometry, and check in `network.c` whether kill packets can be reordered after respawn position updates. If real, the fix belongs in the caller/protocol handling (snapshot positions), not this file.

### [S4] NaN guard depends on build flags — Severity: Low (suspected); Category: portability/build; Location: line 32
- Evidence: `!(distance >= 0.0F)` is a deliberately NaN-safe idiom.
- Why suspected: The build-flag premise is documented in-tree: "CMake builds with -Ofast/-ffast-math; libc isnan/isfinite/isinf may optimize away" (`teamplay.c:38–39`), and `netfloat.h:27–32` likewise warns `isfinite()` may fold to true under fast-math. Under `-ffinite-math-only` a compiler may assume no NaNs and optimise this guard to `distance < 0.0F`, letting NaN through to print `from nan blocks`. What remains unproven is whether the actual compiler/version performs that transform on this guard (and on the caller's `distance >= 0.0F` at `network.c:1230`).
- How to test: Inspect the compiled object for this function, or run a NaN distance through the real build and check the output. Fix regardless by using `net_finite_f32` (F1), whose exponent-bit test survives fast-math.

## Gameplay / physics / feel risks

No physics here. Feel-relevant items are F4 (local team/class-change colour inconsistency; suicide colouring is consistent — see F4), S2 (partial suffix), S3 (distance staleness), and F1/F2 (`inf` in the feed from bogus positions). Deliberate design choices that look correct: 3D eye-to-eye distance rather than flat ground distance (documented in `killfeed.h:11–15`, so tower/rooftop shots are not shrunk), 0.1-block rounding via `%.1f` (a point-blank kill under 0.05 blocks would print `0.0`, accurate but slightly odd), and suppressing the suffix entirely when a position is unknown instead of printing a map-wide distance. The origin sentinel cannot false-trigger for a real eye: x/z may be 0 at a map corner, but eye height above ground keeps at least one component non-zero, as the comment at lines 7–9 states.

## Suggestions (not bugs)

1. **Document the contracts in `killfeed.h`**: `line` must be NUL-terminated within `size` (until F3 is fixed), `size` is true capacity, distance must be finite, and which colour wins when both local flags are set. Benefit: prevents the exact caller mistakes F3/F4 describe. Effort: trivial, zero risk.
2. **All-or-nothing suffix append** (see S2): compute `suffix_len` from the `snprintf` return and append with `memcpy` only if it fits whole. Benefit: no mid-word fragments; also removes `strncat`'s redundant rescan of `line`. Effort: small; risk: suffix disappears in cases where a fragment currently shows (arguably better).
3. **Type-safe parameters**: six same-typed `float`s and three same-typed `int`s invite argument-order swaps at call sites (harmless for killer/victim symmetry, harmful for the colour flags). A small `vec3`-style struct or a flags enum would prevent it. Benefit: compile-time safety for future callers. Effort: touches header + one caller; low risk.
4. **Unit tests for the boundary table**: origin/`-0.0` eyes, NaN/Inf eyes, huge separations, `size == used+1` / `used+2` / exact-fit appends, local team/class-change colour case (F4). Benefit: locks in F1–F3/F4 fixes; these are pure functions, trivially testable. Effort: small.
5. **Locale note**: `%.1f` honours `LC_NUMERIC`, so a locale with a comma decimal separator would print `42,5`. No `setlocale` call exists in `src/` (only a comment at `pie_menu_ext.c:245–246` stating the client never calls it, so `snprintf` stays in the "C" locale); only revisit if that changes.

## Cross-file checks

- `killfeed.h:1–32` (whole header, small): colour codes `\4`/`\5`/`\6`, documented contracts quoted above. Why: judge this file against its own spec. The claim that these match the palette in `hud.c` was **not** verified.
- `network.c:1186–1202` snippet: `char m[256]`, `local_made_kill` definition (1194, excludes self-kill), `local_was_killed` / `team_or_weapon_change` definitions, `killfeed_text_color` call, `snprintf(m, …)` kill line. Why: flag semantics (F4) and buffer termination (F3).
- `network.c:1220–1253` snippet: distance gated on `settings.killfeed_distance`, not self-kill, not team/class change; eyes from `players[].physics.eye`; `if(distance >= 0.0F) killfeed_append_distance(m, sizeof(m), distance);`; full side-bar colour branch (1233–1253). Why: reachability of F1/F2, F4, S3.
- `teamplay.c:38–43` and `netfloat.h:27–39`: documented `-Ofast`/`-ffast-math` build and the exponent-bit `net_finite_f32` helper. Why: F1 fix validity and S4.
- `pie_menu_ext.c:245–246`: client never calls `setlocale`. Why: locale suggestion 5.
- `config.c`/`config.h`/`main.c` hits for `killfeed_distance` are the unrelated config setting `settings.killfeed_distance` (a 0/1 toggle), not calls to the function — noted to avoid miscounting callers. Only one real caller of each function exists in `src/`.

## Coverage statement

Read every line of `src/killfeed.c` (1–38 of 38; 1447 bytes) and the full 32-line header, plus the caller snippets listed above, obtained by symbol grep. Arithmetic thresholds (float overflow at ~1.84e19, suffix capacity ~1e16) were verified numerically. Could **not** verify: the `hud.c` palette mapping for `\4`/`\5`/`\6`; maximum name lengths against the caller's 256-byte buffer (S2); kill-packet vs position-update ordering (S3); whether eye positions are validated for finiteness anywhere upstream of the caller snippet (F1 assumes not, based on the snippet); whether the actual compiler folds the NaN guard under the documented `-Ofast` build (S4); and whether any tests exist for this module. No other files were read in full.

## Verification pass 1
- Source lines re-read: 38; findings checked: 7 (F1–F3, S1–S4); corrections: 7 — (1) F1 suggested fix changed from `isfinite` (foldable under the documented `-Ofast`/`-ffast-math` build, `teamplay.c:38–39`/`netfloat.h:27–32`) to in-tree `net_finite_f32`, with `fabsf` for `-0.0` normalisation; (2) F2 1e17 truncation example corrected to `...0 bloc` (33-char text truncated to 31, not `block`); (3) F2 hypot fix corrected to cast before subtracting and bound by `FLT_MAX` before the float cast, and its truncation claim qualified; (4) S1 suicide scenario disproved and the finding promoted in corrected form as F4 (local team/class change: white words, red bar); (5) S4 build-flag premise confirmed from in-tree comments, leaving only actual compiler folding unproven; (6) caller facts now verified and unverified-claims removed (`local_made_kill` definition `network.c:1194`, full bar branch 1233–1253, `char m[256]` at 1186); (7) locale suggestion resolved: no `setlocale` call in `src/` (`pie_menu_ext.c:245–246`).
- False positives removed/downgraded: 1 sub-claim — S1's suicide both-flags scenario (impossible: `local_made_kill` excludes `player_id == local_player_id`, `network.c:1194`); no confirmed finding removed.
- Missed findings added: none new; F4 is the promoted/corrected S1, not a missed finding.
- Coverage fixes: none needed — table already tiled 1–38 contiguously; only the 23–29 verdict ID changed S1→F4.
- Remaining unverified: `hud.c` palette mapping; maximum name lengths vs 256-byte caller buffer (S2); packet ordering (S3); upstream eye-finiteness validation (F1 reachability via server); actual compiler folding of the NaN guard (S4); existence of tests.
