# Audit: src/gmi.h

- **Size:** 17 lines, 261 bytes.
- **Role:** Public interface for game-mode detection ("gmi"): an `enum gmi_mode` (undetected/unknown/arena/babel/TDM), two mutable globals (`gmi_mode`, `gmi_tdm_kills[2]`), and one entry point `gmi_mode_detect_message(char*)` presumably fed server chat/motd text. Definitions live in `src/gmi.c`.
- **Overall risk verdict:** The header itself is syntactically sound, self-contained, and its declarations match the definitions in `gmi.c`. The interface is inert as shipped — nothing else in `src/` includes this header, calls the detector, or reads/writes either global — but `src/README.md:3` documents this as unfinished reference code that CMake does not compile, so it is known-dead rather than a silently broken Medium bug (F1 downgraded). Remaining risks are latent API-contract gaps (undocumented `char*` preconditions, magic array bound, unguarded mutable state) that will bite whoever wires it up. No crash-class bug exists in the header text itself.

## Block-by-block coverage

| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1 | Leading blank line | Nothing | OK |
| 2–3 | `#ifndef GMI_H` / `#define GMI_H` | Include guard open | OK; no `extern "C"` wrapper (S4) |
| 4 | Blank line | Separator | OK |
| 5–11 | `enum gmi_mode { ... };` | Mode tags: `UNDETECTED`=0, `UNKNOWN`=1, `ARENA`=2, `BABEL`=3, `TDM`=4 (implicit values) | OK; implicit values/no sentinel/no docs (Suggestions 1, 5); tag name collides with variable name (S4) |
| 12 | Blank line | Separator | OK |
| 13 | `extern enum gmi_mode gmi_mode;` | Declares current-mode global | Matches definition; dead in `src/` (F1); unguarded mutable state (S3) |
| 14 | `extern unsigned int gmi_tdm_kills[2];` | Per-team TDM kill counters | Matches definition; dead in `src/` (F1); magic bound, no team indices (S2) |
| 15 | `void gmi_mode_detect_message(char* message);` | Detector entry point | Matches definition; never called in `src/` (F1); undocumented nullability/mutation contract (S1) |
| 16 | Blank line | Separator | OK |
| 17 | `#endif` | Include guard close | OK (no trailing guard comment; Suggestion 5) |

## Confirmed bugs

### [F1] Entire interface is unintegrated/dead within `src/` — Severity: Low; Category: documented unfinished/reference code (not compiled)
- **Location:** lines 13–15 (whole exported interface).
- **Evidence:** A recursive grep of `/mnt/data/game_src_audit/src` for `gmi_mode`, `gmi_tdm_kills`, `gmi_mode_detect_message`, `GMI_MODE_*`, and `#include "gmi.h"` returned 17 hits total, all inside `src/gmi.h` and `src/gmi.c` (include at `gmi.c:6`, definitions at `gmi.c:9,10,12`, mode assignments at `gmi.c:34–38`). No other translation unit includes the header, calls the detector, reads `gmi_mode`, or touches `gmi_tdm_kills`. A broader verification grep also found `src/README.md:3`: '`gmi.c`/`gmi.h` contain an unfinished text-message-based gamemode detector; no active translation unit includes `gmi.h` and CMake does not compile `gmi.c`. They are retained as reference code, not as a supported gameplay path.'
- **Why this is not a Medium silently-broken bug:** the deadness is documented/intentional as shipped (README above; CMakeLists itself was not read in this pass). Nevertheless, a detection entry point that is never invoked cannot detect anything; counters that are never incremented or read cannot display anything. This is confirmed for the searched `src/` tree (a C caller must name the symbol, so absence of the name is absence of a call, barring token-pasting macros or callers outside `src/`).
- **Trigger/specific case (only if a reader expects the documented-unfinished feature to be live):** Join any arena/babel/TDM server and receive the mode message: `gmi_mode_detect_message` is never called, so `gmi_mode` remains at its initializer `GMI_MODE_UNDETECTED` (`gmi.c:9`) forever and `gmi_tdm_kills` remains `{0,0}`.
- **In-game/runtime effect:** No crash; the mode/TDM-score feature is absent, as documented in the README; it is not a silent regression. Any future code written against this header assuming detection already happens will misbehave (always "undetected", always 0–0).
- **Suggested fix:** Wire it up or delete it. Sketch: `#include "gmi.h"` in the TU that processes server messages and call `gmi_mode_detect_message(msg);` there; increment `gmi_tdm_kills[team]` (bounds-checked, see S2) in the kill handler; read `gmi_mode` where mode-dependent UI/rules branch. It is already marked unfinished in `src/README.md:3`; optionally mirror that warning in a header comment so readers of the header alone don't assume it is live.

No other confirmed bugs: the guard is correct, there are no definitions/statics in the header (no multiple-definition risk), the header is self-contained (needs no prior includes), `UNDETECTED`=0 conveniently matches zero-initialization, and all three declarations exactly match their `gmi.c` definitions (types, array size 2 via `{0,0}` initializer, and the `char*` parameter).

## Suspected issues / needs runtime test

### [S1] Undocumented `char* message` contract (nullability, mutation, ownership) — Severity: Low (const-correctness/documentation only; crash trigger disproved in `gmi.c`); Category: API contract
- **Location:** line 15: `void gmi_mode_detect_message(char* message);`
- **Why suspected:** Non-`const` `char*` either means the implementation mutates the buffer in place (then passing a string literal or read-only network buffer is UB) or it doesn't (then the signature needlessly forbids `const char*`/literal arguments and invites callers to hand over a mutable buffer they think will be consumed). The header documents neither that, nor whether `NULL` is tolerated, nor that the string must be NUL-terminated, nor whether the pointer is retained. Verification grep disproves the crash version: `gmi.c:13-14` returns on `NULL`, and `gmi.c:15-20` only reads `message` (`strlen`, copying lower-cased bytes into a fresh buffer), so literals/`const` buffers are not mutated; NUL-termination is required by `strlen` at `gmi.c:15`. The remaining issue is only that the header states none of this and `char*` is needlessly non-`const`.
- **Trigger:** No current crash trigger: `NULL` is handled and literals are not mutated (above). Residual risk is a future body change breaking the unstated contract, or a caller holding `const char*` needing a cast.
- **How to test:** Already verified by grep for `NULL`/mutation; only an unterminated buffer remains UB via `strlen` (`gmi.c:15`), as with any C-string API.
- **Suggested fix:** If non-mutating, change both declaration and definition to `const char*`; document "may be NULL / must be NUL-terminated / not retained" (whichever is true) in a comment above line 15.

### [S2] `gmi_tdm_kills[2]` magic bound with no team-index constants — Severity: Low; Category: latent OOB access
- **Location:** line 14.
- **Why suspected:** The header exports a raw 2-element array but defines no `GMI_TEAM_*` indices and no bounds-checked increment helper. There is currently no indexer anywhere in `src/` (F1), so no OOB exists today; the risk materializes when someone indexes it with a raw team id from network data, where spectator/invalid values (e.g. 2 or −1 in many AoS-like protocols) would write past the array into adjacent globals.
- **Trigger:** Future `gmi_tdm_kills[packet_team]++` with `packet_team == 2`.
- **How to test:** At integration time, grep the increment site and feed team values −1/2/255 in a unit test under ASan.
- **Suggested fix:** `enum { GMI_TEAM_BLUE = 0, GMI_TEAM_GREEN = 1, GMI_TEAM_COUNT = 2 }; extern unsigned int gmi_tdm_kills[GMI_TEAM_COUNT];` plus a `gmi_tdm_add_kill(int team)` that range-checks, instead of exposing the array for direct indexing.

### [S3] Unguarded mutable globals, no reset/lifecycle in the interface — Severity: Low; Category: stale state / invariants
- **Location:** lines 13–14.
- **Why suspected:** Any TU can assign any cast integer to `gmi_mode` (values outside 0–4 included) or scribble on the counters; the header declares no `gmi_reset()` to call on disconnect/map change, and doesn't state who owns resetting. Once F1 is fixed by wiring, the obvious failure is stale mode/kills from the previous server persisting into the next session until/unless a new detection message arrives — with `UNDETECTED` vs `UNKNOWN` semantics undocumented, a consumer can't tell "not yet detected this session" from "leftover". Thread-safety (network thread writing, render thread reading) is likewise unstated; benign for a plain enum/int on common platforms, but formally a data race if threads are involved.
- **Trigger:** Play TDM (mode=TDM, kills 30–20), disconnect, join an arena server whose message isn't recognized: UI still shows TDM 30–20.
- **How to test:** After wiring, run the disconnect/reconnect sequence above and observe `gmi_mode`/`gmi_tdm_kills`.
- **Suggested fix:** Declare `void gmi_reset(void);` (sets `UNDETECTED`, zeroes kills), document that it must be called on connect/disconnect, and document the `UNDETECTED` (no message seen yet) vs `UNKNOWN` (message seen, unrecognized) distinction implied by `gmi.c:34–38`.

### [S4] C++-inclusion and name-hiding hazards — Severity: Low; Category: portability
- **Location:** lines 2–3 (no `extern "C"`), 5 vs 13 (`enum gmi_mode` tag and variable `gmi_mode` share a name).
- **Why suspected:** In C, `enum gmi_mode gmi_mode;` is legal (tags live in a separate namespace). In C++, the variable hides the type name, so later bare `gmi_mode x;` fails (only `enum gmi_mode x;` works), and without `extern "C"` a C++ TU including this header would reference mangled symbols that don't match the C definitions in `gmi.c`, producing link errors. Verification: `src/` contains 87 `.c` and 93 `.h` files and no C++-extension TUs, so this is moot in the current tree and only matters if C++ is introduced.
- **How to test:** Compile a one-line C++ TU that includes `gmi.h` and references all three symbols, link against `gmi.o`.
- **Suggested fix:** Wrap declarations in `#ifdef __cplusplus extern "C" { ... } #endif`, and/or rename the variable to `gmi_current_mode` (also improves readability in C).

### [S5] `gmi_parse_tdm` stub is not declared in the header — Severity: Low; Category: incomplete interface / missing TDM producer
- **Location:** absence after line 15 (no declaration); definition stub at `gmi.c:49-51`.
- **Evidence:** Verification grep found `void gmi_parse_tdm(char* message) {` at `gmi.c:49` with an empty body (`gmi.c:50-51`), a non-`static` function with no prototype in `gmi.h` (lines 13-15 declare only the two globals and `gmi_mode_detect_message`).
- **Why suspected:** Even after wiring F1, no TU can call the TDM parser through the public header (it would need its own ad-hoc declaration), and the stub being empty means `gmi_tdm_kills[2]` (line 14) still has no producer. No current runtime effect: `gmi.c` is documented unfinished/not compiled (`src/README.md:3`).
- **Trigger:** Integrator wires mode detection, looks for the TDM-score entry point in `gmi.h`, finds none; kills remain `{0,0}`.
- **How to test:** Grep `gmi_parse_tdm` (only `gmi.c:49`); after implementing it, check a declaration exists and a caller updates `gmi_tdm_kills`.
- **Suggested fix:** Declare `void gmi_parse_tdm(char* message);` (preferably `const char*`, see S1) in `gmi.h` and implement it, or delete/`static` the stub until it is real.

## Gameplay / physics / feel risks

No physics, timing, or rendering surface in this header. The gameplay risk is F1 (mode detection and TDM scoring silently absent) and, once wired, S3 (stale mode/score across servers misleading mode-dependent UI or rules). No other gameplay risk is visible from this file.

## Suggestions (not bugs)

1. **Pin enum values and add a sentinel:** `GMI_MODE_UNDETECTED = 0, ..., GMI_MODE_TDM, GMI_MODE_COUNT` plus a trailing comma. Benefit: reordering/inserting a mode can't silently renumber values that might be logged, saved, or compared across builds; `COUNT` enables range validation and array sizing. Risk/effort: trivial, but update any switch that must now handle/exclude `COUNT`.
2. **Document the interface in the header:** 3–5 lines covering what message format the detector expects, `UNDETECTED` vs `UNKNOWN`, reset ownership, and the `char*` contract (S1/S3). Benefit: the next integrator doesn't have to reverse-engineer `gmi.c`. Risk/effort: none.
3. **Prefer accessors over exported mutable globals** (`enum gmi_mode gmi_get_mode(void);` etc.) if/when wiring up. Benefit: invariants and reset logic live in one place. Risk/effort: small; only worth it combined with the F1 wiring, not as churn on dead code.
4. **Saturating/wider kill counters:** `unsigned int` wrap needs ~4.29e9 kills (unreachable in a match), and decrement-below-zero would wrap to a huge score if a future "undo kill" path exists. Benefit of a saturating increment helper: removes the class entirely. Risk/effort: negligible; purely defensive.
5. **Cosmetics:** `#endif /* GMI_H */`, drop the leading blank line, consider a one-line file-purpose comment. Benefit: navigability in a 182-file tree. Risk/effort: none.

## Cross-file checks

One batched recursive grep over `/mnt/data/game_src_audit/src` for `gmi_mode`, `gmi_tdm_kills`, `gmi_mode_detect_message`, `GMI_MODE_*`, and `#include "gmi.h"` (17 hits, all in `gmi.h`/`gmi.c`). Snippets consulted, to verify declaration/definition agreement and find callers/readers:
- `src/gmi.c:6` — `#include "gmi.h"` (sole includer found).
- `src/gmi.c:9` — `enum gmi_mode gmi_mode = GMI_MODE_UNDETECTED;` (matches line 13).
- `src/gmi.c:10` — `unsigned int gmi_tdm_kills[] = {0, 0};` (size 2, matches line 14).
- `src/gmi.c:12` — `void gmi_mode_detect_message(char* message) {` (matches line 15).
- `src/gmi.c:34–38` — assignments of `GMI_MODE_ARENA/BABEL/TDM/UNKNOWN` via `strcmp(ptr, ...)` (confirms enum semantics; body otherwise not read — it is another file's audit scope).
- Absence of any other hits is the evidence for F1. Verification pass 1 additionally grepped `\bgmi\b` (18 hits incl. `src/README.md:3`, quoted under F1), `gmi.c` null/mutation lines 13-20 (S1), `gmi.c:49-51` `gmi_parse_tdm` stub (S5), and counted source extensions (87 `.c`, 93 `.h`, no C++ TUs; S4). No whole other file was read.

## Coverage statement

Read every line of `src/gmi.h` (lines 1–17, 261 bytes) with line numbers; block table above tiles 1–17 contiguously with no gaps. Cross-file verification was limited to the greps described above. Not verified: parsing robustness beyond the `gmi.c:13-20` null/mutation snippets (S1), any callers outside `src/` (tests, platform layers), the CMakeLists itself (only the README statement was read), thread model (S3), and runtime behavior. F1's "dead code" conclusion is therefore scoped to the `src/` tree searched.

## Verification pass 1
- Source lines re-read: 17; findings checked: 5 (F1, S1-S4) plus coverage table and suggestions; corrections: 5 grouped — (1) F1 downgraded Medium->Low and verdict/trigger/effect/fix corrected for `src/README.md:3` documented unfinished/not-compiled status, (2) S1 NULL/literal crash trigger disproved by `gmi.c:13-20` and downgraded to const-correctness only, (3) S4 marked moot for current tree (87 `.c`/93 `.h`, no C++ TUs), (4) cross-file/coverage statements updated to match verification greps, (5) missed S5 added; false positives removed/downgraded: F1 'Medium silently-not-working' characterization, S1 segfault/corruption trigger; missed findings added: S5 (`gmi_parse_tdm` stub at `gmi.c:49-51` undeclared in header); coverage fixes: none (table already tiles 1-17 contiguously, ranges/names correct); remaining unverified: callers outside `src/`, CMakeLists itself, thread model, runtime behavior, parsing robustness beyond grep snippets.
