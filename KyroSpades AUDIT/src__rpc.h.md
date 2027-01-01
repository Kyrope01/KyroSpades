# Audit: src/rpc.h

- Lines/bytes: 37 lines, 983 bytes.
- Role: Public interface for (Discord) rich-presence RPC. It declares one key enum (`RPC_VALUE`: server name, players, slots, server URL) and five functions: init/deinit, a string setter, an int setter, and a periodic update. All logic lives in `rpc.c`; this header is only the contract — so most findings are contract defects that make misuse compile cleanly and fail silently or crash in the implementation.
- Overall risk verdict: Low overall, one latent Medium (5 confirmed: F1-F5; 2 suspected: S3-S4). No memory-unsafe code in-file (declarations only, include guard correct), but the contract does not state nullability, valid key/setter pairing, length limits, ranges, encoding, or lifecycle, and every function returns `void`, so failures are invisible to callers.

## Block-by-block coverage

| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-19 | Blank line + GPL license banner | Copyright 2017-2020 ByteBit, KyroSpades GPLv3 notice | OK |
| 20-23 | Include guard open | `#ifndef RPC_H` / `#define RPC_H` | OK; guard name very generic, see Suggestions |
| 24-29 | `enum RPC_VALUE` | Keys: `SERVERNAME`=0, `PLAYERS`=1, `SLOTS`=2, `SERVERURL`=3 (implicit values, trailing comma) | F1, F4 |
| 30-35 | Function prototypes | `rpc_init/deinit/update(void)`, `rpc_setv(enum, char*)`, `rpc_seti(enum, int)`, all `void` return | F1, F2, F3, F5, S3, S4 |
| 36-37 | Guard close | Blank line + `#endif` (no trailing comment) | OK |

## Confirmed bugs

### [F1] One enum for two setters: mismatched key/setter pairs compile and silently do nothing — Severity: Low; Category: API contract / silently-not-working feature; Location: lines 24-34

Evidence:
```c
enum RPC_VALUE { RPC_VALUE_SERVERNAME, RPC_VALUE_PLAYERS, RPC_VALUE_SLOTS, RPC_VALUE_SERVERURL, };
void rpc_setv(enum RPC_VALUE v, char* x);
void rpc_seti(enum RPC_VALUE v, int x);
```
Why wrong: The string setter only handles `SERVERNAME`/`SERVERURL` and the int setter only `PLAYERS`/`SLOTS` (cross-file: `src/rpc.c:187,193` vs `204,210`; no `default:` case exists in `rpc.c`), yet the shared enum makes every combination type-check. The same applies to an out-of-range cast such as `(enum RPC_VALUE)99`: accepted, ignored, no diagnostic, and the `void` return gives the caller no way to learn.
Trigger/specific case: A future caller writes `rpc_seti(RPC_VALUE_SERVERNAME, 1)` or `rpc_setv(RPC_VALUE_PLAYERS, "3")` — compiles without warning, presence never updates, bug hunt starts in Discord/IPC code instead of at the call site. No current in-tree caller does this (grep: `hud.c:6541,6826-6832`, `rpc.c:259` all pair correctly), hence Low.
In-game/runtime effect: Stale/wrong rich presence only; no crash.
Suggested fix: Split the key space so misuse is diagnosable (in C distinct enum types only guarantee a warning with e.g. `-Wenum-conversion`, not a compile error — pair with the status return / `default:` logging below), and/or report failure:
```c
enum RPC_STRING_VALUE { RPC_VALUE_SERVERNAME, RPC_VALUE_SERVERURL };
enum RPC_INT_VALUE    { RPC_VALUE_PLAYERS,    RPC_VALUE_SLOTS };
int rpc_setv(enum RPC_STRING_VALUE v, const char* x); /* 0 ok, -1 bad key/value */
int rpc_seti(enum RPC_INT_VALUE v, int x);
```
If ABI/source churn is unwanted, at minimum add a `default:` that logs, and document the valid pairing per setter in the header.

### [F2] `rpc_setv` nullability/termination precondition unstated, implementation dereferences unconditionally — Severity: Medium (latent); Category: crash / untrusted-input contract; Location: line 33

Evidence: `void rpc_setv(enum RPC_VALUE v, char* x);` — no comment on NULL, ownership, lifetime, or NUL-termination. Cross-file, the implementation immediately dereferences it: `src/rpc.c:188` `strcmp(rpc_state.server_name, x)` and `:194` `strcmp(rpc_state.server_url, x)`, then `strncpy(..., x, ...)` at `:189,195`, with no NULL check visible in the grep excerpts.
Why wrong: Nothing in the contract forbids `rpc_setv(RPC_VALUE_SERVERNAME, NULL)`, and a server name/URL is exactly the kind of value that can be NULL when it comes from a parsed server list / failed lookup. A non-NUL-terminated buffer likewise turns `strcmp` into an out-of-bounds read.
Trigger/specific case: `rpc_setv(RPC_VALUE_SERVERNAME, NULL)` segfaults inside `strcmp`. Reachability from the current callers (`hud.c:6826-6827`, passing `name`/`address`) could not be verified — their nullability was outside the excerpt budget — so this is a confirmed latent API crash, not a confirmed in-game crash; hence Medium rather than High.
In-game/runtime effect: Whole-process crash on join/server-browser refresh if a NULL ever flows through; otherwise none.
Suggested fix: State and enforce the precondition:
```c
/* x must be a NUL-terminated string; NULL clears the value. Copied internally. */
void rpc_setv(enum RPC_VALUE v, const char* x);
```
plus `if(!x) x = "";` at the top of `rpc_setv` in `rpc.c`.

### [F3] `rpc_setv` takes non-const `char*` for a read-only, copied string — Severity: Low; Category: const-correctness / ownership contract; Location: line 33

Evidence: `void rpc_setv(enum RPC_VALUE v, char* x);` while the implementation only reads `x` (`strcmp`/`strncpy` source, `rpc.c:188-195`) and copies it into `rpc_state`.
Why wrong: The signature advertises "may mutate / may retain your buffer", so callers cannot pass a `const char*` or string literal without a cast in C++ or under `-Wwrite-strings`, and cannot tell from the header whether they must keep the buffer alive. In current C callers this is harmless, which caps severity at Low.
Trigger/specific case: `rpc_setv(RPC_VALUE_SERVERNAME, "Menu")` or passing a `const char*` config value from a C++ TU: warning/error, inviting an unsafe cast that also defeats F2-style checking.
In-game/runtime effect: None today; friction and cast-risk for future callers.
Suggested fix: `void rpc_setv(enum RPC_VALUE v, const char* x);` in both header and `rpc.c:185`, with the copy/ownership comment from F2.

### [F4] `RPC_VALUE_SERVERURL` is a dead value: stored, never sent — Severity: Low; Category: silently-not-working feature; Location: line 28

Evidence: Header exposes `RPC_VALUE_SERVERURL`; `hud.c:6827` sets it. But a whole-`src/` grep shows `server_url` only declared (`rpc.c:54`), cleared (`:170`), compared and stored (`:194-195`) — no reader anywhere, including when building the activity (`rpc_build_activity`, `rpc.c:99-156` excerpts use `server_name`, `players`, `slots`, `start_time` only).
Why wrong: The dead store is proven in-tree; if deliberate (privacy, future join-secret feature), the header still misleads callers into maintaining a value that is discarded, and intent is undocumented.
Trigger/specific case: Every join — `hud.c:6827` sets the URL and it is never sent.
In-game/runtime effect: No join URL/secret in the Discord presence.
Suggested fix: Wire it into the activity, or remove/deprecate the enum value (documenting if omission is for privacy) so callers stop maintaining it.

### [F5] Undocumented length limit with silent truncation — Severity: Low; Category: contract / data loss; Location: line 33

Evidence: No maximum length documented; implementation copies with `strncpy(dst, x, sizeof(dst)-1)` (`rpc.c:189,195`) and all setters return `void`, so overflow is silently truncated (both buffers are `char[64]`, `rpc.c:54-55`, so 63 usable chars); because `strcmp` compares the full input against the truncated store (`:188,194`), an over-long value also re-flags `needs_update` on every setter call.
Trigger/specific case: Any server name/URL over 63 chars from an untrusted server is deterministically truncated — no runtime test needed to prove it.
In-game/runtime effect: Clipped presence text; a truncated URL is worse than none if it later becomes a join link (see F4).
Suggested fix: Document the limit in the header (63 usable chars; e.g. `RPC_VALUE_MAX 64` shared with `rpc.c`) and/or return a status/truncation flag from the setters.

## Suspected issues / needs runtime test

### [S3] Lifecycle, re-init, and thread-safety rules undocumented — Severity: Low; Category: state machine contract; Location: lines 31-35

Evidence: No ordering contract among `rpc_init`/`rpc_deinit`/`rpc_update`/setters. Cross-file, `rpc_init` resets all state including `slots`/`start_time` (`rpc.c:164-176`), so a second init mid-session would wipe presence and restart the elapsed timer; verified cross-file (USE_RPC builds), `rpc_deinit` (`rpc.c:179-183`) only calls `discord_ipc_stop()` and does not clear `running`/`was_ready`, so `rpc_update` after deinit (`:221-283`) will not restart IPC (the `!running` start at `:246-250` is skipped) yet still calls `discord_ipc_process()` and may attempt `discord_ipc_set_activity()` on the stopped pipe; conversely a second `rpc_init` clears `running` (`:174`) without stopping IPC, so the next update starts it again. None of this is stated in the header. Current call sites look sane (`main.c:1978` init, `:2329` deinit, `:3198` update).
How to test: Call init twice mid-session and deinit-then-update in a debug build; observe presence flicker/restart and any Discord reconnect loop. Document "main thread only, init once before setters/update, deinit last" (or make init idempotent) in the header.

### [S4] Value ranges and string encoding unspecified — Severity: Low; Category: edge cases / untrusted input; Location: lines 33-34

Evidence: `rpc_seti` accepts any `int`; implementation stores it directly (`rpc.c:205-215`). Excerpts suggest partial downstream guarding (`slots > 0 ? "Playing" : "Waiting"`, `max(players, 1)` at `rpc.c:119,131`), but `players` is never clamped to `slots` (party size sent as `max(players,1)` of `slots`, `:131-133`, so players>slots yields an impossible party), and the one external caller already clamps (`hud.c:6830` `slots > 0 ? slots : 32`), but negative `players`/`slots` semantics are nowhere defined. Likewise `rpc_setv` does not state UTF-8, yet the name flows into a JSON activity (`rpc.c:125` `json_object_set_string`), so invalid UTF-8 from an untrusted server name may produce a rejected/garbled presence.
How to test: `rpc_seti(RPC_VALUE_PLAYERS, -5)`, `rpc_seti(RPC_VALUE_SLOTS, -1)`, and a server name with invalid UTF-8 bytes; inspect the sent activity. Suggested fix: document/clamp ranges (`players >= 0`, `slots >= 0`, 0 = not in game) and the expected encoding in the header.

## Gameplay / physics / feel risks

N/A for gameplay/physics: this header only drives external rich presence; it has no dt, movement, collision, or input surface. The only player-visible risks are the latent crash in F2 and stale/wrong presence from F1/F4/F5.

## Suggestions (not bugs)

1. Add `RPC_VALUE_COUNT` (and consider explicit enum values) so `rpc.c` can range-check keys and size tables without hardcoding 4; cheap insurance as values are added. Benefit: validation; risk: none, but do not insert new values mid-enum if values are ever persisted.
2. Wrap declarations in `extern "C"` guards (`#ifdef __cplusplus`) for C++ TUs/tools. Currently only `.c` files include it (`hud.c`, `main.c`, `rpc.c`), so this is portability insurance, not a fix.
3. Use a project-specific include guard (e.g. `KYROSPADES_RPC_H`): `RPC_H` is generic enough that a stray `-DRPC_H` or another library's header would silently suppress all declarations. Same reasoning for the very generic global names `rpc_init` etc. if another RPC library is ever linked.
4. Minor portability/style: trailing comma in the enum (line 28) requires C99+; leading blank line (line 1) and `#endif` without `/* RPC_H */` comment are cosmetic. Only worth touching alongside F1-F3.

## Cross-file checks

One batched grep over `src/` for `rpc_init|rpc_deinit|rpc_setv|rpc_seti|rpc_update|RPC_VALUE|rpc.h` (31 hits total), plus signature/switch/string-handling excerpts from the implementation. Consulted:
- `src/rpc.c:50-61,164-219,221-283` — buffer sizes (F5), definitions; which keys each setter handles (F1), unconditional `strcmp(x)` (F2), read-only use of `x` (F3), truncation (F5), init/deinit state handling (S3). Whole-`src/` `server_url` grep: only `rpc.c:54,170,194-195` (F4). Also `rpc.c:99-156,259,271-278` excerpts — activity fields actually sent (F4, S4) and internal `PLAYERS` update.
- `src/hud.c:83,6541,6826-6832` — only external setter call sites; correct key pairing, slots clamping (F1, S4); `name`/`address` nullability not visible (F2 caveat).
- `src/main.c:44,1978,2329,3198` — sole init/deinit/update call sites and their apparent ordering (S3).
No other files include `rpc.h` or reference these symbols.

## Coverage statement

Read every line of `src/rpc.h` (lines 1-37 of 37, 983 bytes) from numbered output; block table tiles 1-EOF with no gaps. Cross-file evidence is grep excerpts only, per budget — whole other files were not read. Verified cross-file in pass 1: `rpc_state` buffers are `char[64]` (`rpc.c:54-55`) and `rpc_deinit` body is only `discord_ipc_stop()` under USE_RPC (`:179-183`). Could NOT verify: nullability/types of `hud.c` `name`/`address`/`slots`, `USE_RPC` build configuration, `discord_ipc_*` behaviour after stop/double-start, Discord-side acceptance of payloads, and whether `SERVERURL` omission is intentional. Findings depending on those remain suspected above.

## Verification pass 1
- Source lines re-read: 37; findings checked: 7 (F1-F3, S1-S4, plus suggestions/coverage); corrections: (1) promoted S1->F4 as whole-src grep proves server_url has no reader; (2) promoted S2->F5 with exact char[64]/63-usable limit and strcmp-vs-truncated needs_update churn; (3) F1 fix overstated C enum split as compile error, corrected to warning-only in C; (4) S3 updated with verified rpc_deinit body (stop only, running/was_ready not cleared; update-after-deinit skips restart, second init restarts without stop); (5) S4 added unclamped players>slots party size; (6) header verdict/counts, coverage-table IDs, cross-file and coverage statements updated to match. False positives removed/downgraded: none (F1-F3 line numbers, evidence, reachability and severities verified against rpc.c/hud.c/main.c). Missed findings added: none as new IDs (churn and players>slots folded into F5/S4). Coverage fixes: none needed, table already tiles 1-37 contiguously; only finding IDs in rows updated. Remaining unverified: hud.c name/address nullability (F2 reachability), USE_RPC configuration, discord_ipc stop/double-start behaviour, Discord payload acceptance, SERVERURL intent.
