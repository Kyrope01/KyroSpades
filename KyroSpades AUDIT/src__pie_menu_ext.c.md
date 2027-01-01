# Audit: src/pie_menu_ext.c
- Lines/bytes: 271 lines, 10588 bytes.
- Role: Parses/stores the server-owned aosprotocol Pie Menu v1 packet (untrusted server input): pies, contexts, theme, and per-slice flags/text/label/tooltip, converting CP437/0xff-prefixed UTF-8 strings. It also holds a replaced menu alive while the radial UI is open (freeze/retired list) and expands `%p/%b/%h/%r/%%` tokens in slice Text against a captured aim. Overall risk: **Medium** — parsing bounds/all-or-nothing application are generally careful, but a malicious/buggy server can leak unbounded memory while a menu is held open, and silent truncation can alter the chat/command actually sent.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-11 | Header/includes | Provenance, stdio/stdlib/string, charset/log/own header | OK |
| 12-29 | `read_string` | Scans NUL-terminated string within packet, strips 0xff UTF-8 prefix, validates UTF-8 well-formedness | OK; whole-packet reject on bad UTF-8: S6 |
| 30-53 | `store` | Copies string to fixed buffer, CP437-decodes or copies UTF-8, never splits a codepoint, NUL-terminates | F3, S4; dead `decode=false` path |
| 54-74 | Globals, `pie_menu_retire`, `pie_menu_free_retired` | Current menu, up-to-64 retired menus, count/owner/negotiated/frozen state | F1, S8 |
| 75-103 | Reset/negotiation/getters/freeze/thaw | Connection reset, negotiated flag, owner/count/pie accessors, freeze/thaw retired release | S1, S5 |
| 104-198 | `pie_menu_ext_receive` | Validates sub-id/count, calloc's pies, parses theme + 6 slices/pie, rejects trailing bytes, applies whole or not at all | F1-F3, F5, F6, S2, S6, S7 |
| 199-207 | `trim_incomplete` | Backs a cut output up to last whole UTF-8 codepoint | OK for valid UTF-8; S4 otherwise |
| 208-271 | `pie_menu_ext_expand` | One-pass `%p/%b/%h/%r/%%`/unknown-`%` expansion into bounded out, truncates + trims incomplete tail | F2, S3, S8 |

## Confirmed bugs
### [F1] Retired-menu overflow leaks unboundedly while menu is open — Severity: High; Category: memory leak / server DoS
- Location: lines 58-67, 188-193 (also 83-84).
- Evidence: `if(retired_count < 64) retired[retired_count++] = old;` — beyond 64 the pointer is simply dropped, never stored and never freed; comment admits keeping it "alive" by leaking.
- Why wrong: Avoiding UAF does not require losing the pointer forever. `PieMenu` is 2778 bytes (1+65 + 6*(1+1+256+65+129), all char/bool alignment) so a 255-pie menu is 708,390 bytes (~0.68 MiB), yet its minimum wire size is only 2+255*33=8417 bytes (~80x amplification, fixed buffers calloc'd regardless of string lengths). First 64 retired alone can pin ~43 MiB.
- Trigger: Player holds server radial menu open (`frozen`), server sends 65+ replacement Menus with count=255 and minimal empty strings (the 65th replacement is the first to leak its predecessor). Every further replacement leaks the previous ~0.68 MiB allocation permanently; closing/thawing only frees the first 64. 10k such packets (~84 MB traffic) leak ~6.8 GB.
- In-game/runtime effect: Progressive RAM growth, swap/OOM crash, unrecoverable for process lifetime.
- Suggested fix: Bound it without UAF. Simplest preserving semantics: if `frozen && menu && retired_count==64`, refuse the new menu (free `fresh`, return false) before applying. Better: note only the generation handed out at open can be referenced, so intermediate never-exposed generations can be freed immediately / use a refcounted menu; or a dynamic retired array. Add a regression test: freeze, receive 200 menus, thaw, assert no leak (ASan/LSan).

### [F2] Expansion/store truncation can silently change the target/coordinate sent — Severity: Medium; Category: logic / gameplay command corruption
- Location: lines 160, 257-265; caller expands into `char text[PIE_MENU_TEXT_MAX+1]` (256).
- Evidence: `if(o + n > out_size - 1) { n = out_size - 1 - o; cut = true; } memcpy(...piece, n);` — a token piece is cut mid-number and the result is still sent.
- Why wrong: Truncating prose is acceptable; truncating a substituted identifier/coordinate creates a *different valid-looking* command rather than a missing one.
- Trigger: Text = 253 chars + `%p` (stored length exactly 255), aimed player 123. Expansion piece `#123` is cut to `#1`, so e.g. a kick/report/heal command targets player 1. Same for `%b/%h/%r` digits. Relatedly, Text of 254 chars + `%p` is stored truncated to `...%` at line 160, so a trailing lone `%` is sent instead of the player.
- In-game/runtime effect: Wrong player/coordinate acted on, with no indication to the user.
- Suggested fix: Never emit a partial token piece: if a `%`-piece does not fully fit, emit none of it (and stop), or make expand return a truncation status and have the caller refuse to send. Ideally also avoid storing a Text ending in a split token.

### [F3] CP437 Text is decoded then truncated to 255 bytes, losing up to ~2/3 of it — Severity: Medium; Category: protocol/encoding logic
- Location: lines 154-160 with `store` 33-52; header `text[PIE_MENU_TEXT_MAX+1]`.
- Evidence: Comment claims decoding means "every non-ASCII slice survives the trip", but `store(slice->text, sizeof slice->text, bytes, n, utf8, true);` decodes CP437 (up to 3 UTF-8 bytes/char) into a 256-byte buffer.
- Why wrong: A CP437 Text that would fit the chat payload as received does not survive decoding. E.g. 100 CP437 `0xB0` chars (U+2591, 3 bytes each in UTF-8) become 300 bytes and are cut to 85 chars; anything after — including a `%p` token or command argument — is silently dropped before expansion. Header likewise says Text is "sent exactly as received", which this contradicts.
- Trigger: Server sends a long non-ASCII CP437 slice Text (>~85-127 such chars, depending on glyph widths).
- In-game/runtime effect: Truncated/mangled chat or command sent; slice appears fine in label/tooltip, which are truncated separately.
- Suggested fix: Decide one contract: either keep CP437 Text as received (and send it as CP437), or size decoded storage for it (header already defines `PIE_MENU_UTF8_MAX` = 255*3) and enforce the real chat-payload limit at send/expand time with F2's no-partial-token rule. At minimum fix the comment/header to state the loss.

### [F5] Unknown sub-packet of length 1 is treated as an error, contrary to comment — Severity: Low; Category: protocol forward-compat
- Location: lines 105-110.
- Evidence: `if(!negotiated || !data || len < 2) return false;` runs before the `data[0] != 0` "a newer one is not an error" check, so a future 1-byte sub-packet (sub-id only) returns false.
- Why wrong: Inconsistent with the stated intent. Currently no runtime effect: the sole caller ignores the return value (network.c:2822), so this is an API-contract bug only; if a caller ever treats false as fatal/disconnect, a newer server breaks the client.
- Suggested fix: Check `len < 1`, then unknown sub-id -> return true, then require `len >= 2` for sub-id 0.

### [F6] Full menu allocation happens before any length sanity check — Severity: Low; Category: DoS / hot-path waste
- Location: lines 111-127.
- Evidence: `PieMenu* fresh = count ? calloc(count, sizeof *fresh) : NULL;` precedes all bounds checks.
- Why wrong: A 2-byte packet claiming count=255 calloc's/zeroes ~0.68 MiB, then fails at the first pie. Repeated malformed packets force large allocation churn. Minimum valid size is known exactly: 2 + count*33 bytes (per pie 2 header + theme NUL + 6*(2 + 3 string NULs)).
- Trigger: Server spams tiny packets with count=255.
- In-game/runtime effect: CPU/memory-bandwidth jank proportional to packet rate; bounded, unlike F1.
- Suggested fix: `if(len < 2 + (size_t)count * 33) refuse;` before calloc. Optionally also cap count to something the UI can offer.

## Suspected issues / needs runtime test
### [S1] Freeze/thaw is a bare bool and reset leaves `frozen` set — Severity: Medium (suspected); Category: UAF / stuck state
- Location: lines 74, 76-103. `pie_menu_ext_freeze`/`thaw` have no refcount; `reset_connection` retires the menu if frozen but does not clear `frozen` or free retired, relying on a later thaw.
- Evidence for intended pairing: pie_menu.c:181 guards re-open while open, :204 freezes only after taking offered pies, :330 thaws on close. What could not be verified from consulted snippets: that disconnect-while-open always reaches that close/thaw, and in what order relative to the four `pie_menu_ext_reset_connection` call sites in network.c.
- Failure modes if pairing breaks: thaw never called -> every subsequent replacement is retired (accelerates F1, menu state stuck frozen across connections); thaw called while pies still held (double-close/reopen race) -> retired freed under the open UI, UAF on draw/choose.
- How to test: Open server menu, force disconnect/reconnect, send replacement menus, close/reopen; run under ASan and check retired is freed exactly once and new menu is offered. Consider a freeze refcount or an explicit `pie_menu_ext_force_thaw` on disconnect after UI close.

### [S2] Trailing bytes reject the whole menu, unlike other forward-compat handling — Severity: Low (suspected); Category: protocol compat
- Location: lines 182-186 `if(pos != len) refuse`.
- Reserved context/flag bits and reserved message IDs are ignored (128-147) and unknown sub-packets ignored (107-110), but a v1.x extension appending bytes to sub-id 0 would refuse the entire menu, leaving the previous one standing. May be exactly what the spec demands (all-or-nothing is documented in the header); needs spec confirmation. Test: append one byte to a valid Menu and confirm intended behaviour against extensions/pie-menu.md.

### [S3] `snprintf` result cast/clamp mishandles huge floats and negative returns — Severity: Low (suspected); Category: formatting robustness
- Location: lines 232-257. `n = (size_t)snprintf(piece, sizeof piece, ...)` then `if(n > sizeof piece - 1) n = sizeof piece - 1;`
- Huge finite aim values overflow the 96-byte piece: e.g. `%h` with hit coords ~1e30 needs ~104 chars, so the third coordinate is cut mid-number and following literal text is appended with `cut` never set — malformed coordinates sent. Aim values are documented as world/wire coordinates and a unit direction, so this should be unreachable in normal play. Formally, a negative `snprintf` return cast to `size_t` also clamps to 95 and memcpy's uninitialised `piece` into the output (chat); glibc `%d/%f` should not fail here.
- How to test/fix: Unit-test expand with 1e30/NaN/Inf aim; clamp using the signed return (`int r=snprintf(...); n = r<0?0:min((size_t)r,sizeof piece-1)`) and treat piece truncation like F2 (drop/refuse).

### [S4] UTF-8 helpers assume pre-validated input; invalid input to expand/store is unguarded — Severity: Low (suspected); Category: input contract
- Location: lines 33-52, 200-207, 267-270.
- `trim_incomplete` returns `n` unchanged if the output is all continuation bytes (`if(!i) return n;`), keeping orphan continuations; `store` trusts `charset_utf8_length` (header: "caller must have checked that the sequence is well formed") and `cap>=1` (`cap-1` underflows if cap==0, then `dst[o]=0` is OOB). In-file callers satisfy both: strings are validated in `read_string`, caps are `sizeof` fixed buffers, expand's caller passes stored (decoded/validated) text plus ASCII expansions — so no in-tree trigger was found.
- How to test/fix: Fuzz expand with raw CP437/invalid UTF-8 text and a small out buffer; document/assert the contracts or guard `cap==0` and all-continuation tails.

### [S5] `set_negotiated` unconditionally resets, wiping an applied menu — Severity: Low (suspected); Category: state lifecycle
- Location: lines 91-94. Every call, even with the same value, clears menu/owner/count via reset. Sole call site found is network.c:1879 during extension negotiation; whether negotiation can repeat after a Menu was applied (renegotiation, duplicate extension list) was not verified. If it can, the server menu silently vanishes and the built-in menu returns until the server resends. Test: apply menu, re-run negotiation with same result, check `pie_menu_ext_owner()`. Fix if needed: no-op when value unchanged, or only reset on an actual transition/disconnect.

### [S6] One bad/oversized string poisons or silently alters the whole menu — Severity: Low (suspected); Category: spec conformance
- Location: lines 26, 132-179. Invalid UTF-8 behind 0xff in any theme/text/label/tooltip refuses the entire Menu (previous stands — safe, and header-documented all-or-nothing, but one bad tooltip kills all pies). Theme is CP437-decoded and truncated to 64 bytes (137): a theme *name* is a lookup key, not drawn text, so decoding/truncation may make it silently miss the intended theme and fall back. Label/tooltip truncation to 64/128 is consistent with "a client may cut what it draws". Needs spec/runtime check with a >64-byte or non-ASCII theme name and a menu with one invalid tooltip.

### [S7] No rate limiting on applied menus or log lines — Severity: Low (suspected); Category: spam / performance
- Location: lines 108, 115-196. Every valid Menu logs `log_info` (196), every refusal `log_warn`, every unknown sub-packet `log_debug`; every receive also calloc's/frees up to ~0.68 MiB. Whether network packet rate or the log layer already throttles this was not verified. A server sending valid 255-pie menus at high rate (not frozen, so no F1 leak) still forces repeated large calloc/parse/free plus log flooding. Test: flood menus and measure frame time/log growth. Fix if needed: coalesce/rate-limit the info log, cap count, or ignore menus arriving faster than X.

### [S8] Thread-safety and locale assumptions unverified — Severity: Low (suspected); Category: portability
- Location: globals 58-74; locale comment 245-248. No locking anywhere: receive/reset mutate `menu/menu_count/server_owned` while `pie_menu_ext_pie`/expand read them, safe only if network and UI run on one thread (caller threading not verified). The `%r/%h` decimal-point claim was checked as far as possible: grep found no `setlocale` call in src (only the comment at line 246), but a library (e.g. SDL) calling it was not excluded. Test: confirm receive is only called from the main loop; run under a comma-decimal locale if any dependency sets one.

## Gameplay / physics / feel risks
- No physics/movement code here; aim values are only formatted. Relevant feel risks are F2 (wrong player/coordinate sent), F3 (long non-ASCII command silently shortened), and token-missing semantics at lines 230-243: `%p/%b/%h` with no argument expand to empty, leaving e.g. `/kick ` with a missing argument — per in-code comment this is specified ("leaves its argument missing"), but a server offering such a slice in the wrong context (e.g. sky) can produce a command that acts on a default/self target. Client follows spec; noted for server-content testing, not counted as a bug.
- `-0.00` can be emitted for small negative hit/dir components (241, 247); harmless if the server parser accepts it, worth one runtime check.
- Menu replacement while open correctly does not change the open pies (retired mechanism), except for F1's cost; a newly applied menu only appears on next open, which matches the header contract.

## Suggestions (not bugs)
1. Add parser/expand unit tests + a small fuzzer harness: truncated at every byte offset, count=255 minimal packet, invalid UTF-8 in each string slot, empty menu, freeze+200 replacements (F1), token-at-255 boundary (F2), CP437 long text (F3). Benefit: locks in the careful bounds logic; effort: low-medium, no runtime risk.
2. Remove the dead `decode` parameter/branch in `store` (all callers pass true) and update its comment (31-32), which still describes the old drawn-only decoding. Benefit: one less encoding path to misread; risk: none.
3. Use `CHARSET_UTF8_PREFIX` instead of literal `0xff` (line 22) so the prefix has one definition. Benefit: consistency; risk: none.
4. Make expand return `bool`/truncated status even if caller initially ignores it, enabling the F2/F3 fixes and telemetry. Benefit: silent corruption becomes detectable; effort: small API change, one caller.
5. Normalise `-0.00` to `0.00` in `%h/%r` (add `+0.0` after rounding check or post-fix string). Benefit: cleaner server-side parsing/logging; risk: negligible.
6. Consider capping accepted `count` to a UI-offerable maximum and/or pre-checking minimum length (F6) before calloc. Benefit: bounds per-packet work; risk: must not reject spec-legal menus the UI pages through — confirm offered/page limits first.

## Cross-file checks
- `pie_menu_ext.h:13-88` — constants (6 slices; text/label/tooltip/theme caps 255/64/128/64; `PIE_MENU_UTF8_MAX`), struct sizes used in F1/F3 arithmetic, "sent exactly as received" comment (F3); `text_utf8` documented at :43 as the wire form, all-or-nothing and freeze contracts (S1/S2/S6), PieAim field types/ranges (S3).
- `charset.h:26-43` — 0xff prefix meaning, CP437 glyph writes at most 4 bytes, `charset_utf8_length` caller-must-validate contract, well-formed rejects overlong/surrogate/>U+10FFFF (S4).
- `charset.c:65-77` (grep context) — glyph/length/well-formed entry points exist as declared; full implementation not audited here.
- `network.c:1879` — sole `pie_menu_ext_set_negotiated` call, in extension negotiation (S5). `network.c:2191,2317,2439,2620` — four `pie_menu_ext_reset_connection` sites (S1). `network.c:2820-2823` — sole receive caller, ignores return value, guards `len>0 && data` (F5).
- `pie_menu.c:180-204` — open guard, owner/count/pie use, freeze after taking offered pies; `pie_menu.c:291-294` — expand into 256-byte buffer then `send_chat` (F2; send_chat's prefix logic itself not consulted); `pie_menu.c:328-330` — thaw on close if server menu (S1).
- Greps: `text_utf8` — declared pie_menu_ext.h:43 as the wire form, assigned :159, read :173 for the empty-label fallback (no other reader); `setlocale` — no call in src, only the comment at pie_menu_ext.c:246 (S8).

## Coverage statement
Read all 271 lines of src/pie_menu_ext.c (numbered, single chunk) and the cross-file snippets listed above; every block in the table was checked. Not verified: the aosprotocol pie-menu spec itself (S2/S6 conformance is inferred from in-code comments/header), `send_chat`/`network_send_chat` prefix and payload-limit behaviour (F3 impact at the wire), pie-menu close-on-disconnect ordering (S1), negotiation repeatability (S5), packet size/rate limits in the network layer and log throttling (S7), caller threading (S8), and charset.c internals beyond the grep context. No runtime/ASan test was run; severities for F1-F3 follow from code arithmetic and the concrete triggers given.

## Verification pass 1
- Source lines re-read: 271; findings checked: 14 (F1-F6, S1-S8); corrections: 4 — (1) removed F4 and its table/cross-file/suggestion references (see below); (2) coverage-table ID mapping: receive row now F1-F3/F5/F6, S8 added to globals and expand rows; (3) S8/cross-file setlocale wording corrected to "no call, only the line-246 comment"; (4) F1 trigger sharpened to 65+ replacements (65th first leaks). Struct-size/min-wire-size/F2-boundary/F3-85-char arithmetic and caller lines (pie_menu.c:204,291-294,330; network.c:1879,2822) re-verified.
- False positives removed/downgraded: F4 removed — `text_utf8` is documented at pie_menu_ext.h:43 as "the Text arrived behind the 0xff prefix" (wire form, not stored form) and is read at line 173 to decode the empty-label fallback, so it is neither dead nor misleading as claimed. No downgrades; no suspected item promoted (S1/S3/S5 remain runtime/spec-dependent).
- Missed findings added: None (block-by-block re-scan of read_string/store/retired/reset/receive/trim/expand found no further reachable bug beyond F1-F3, F5, F6, S1-S8).
- Coverage fixes: Ranges already tiled 1-271 contiguously with matching block names; only the finding-ID mapping in (2) above was fixed. IDs F5/F6 kept stable, leaving a gap at F4.
- Remaining unverified: aosprotocol spec conformance (S2/S6), send_chat payload/prefix behaviour, disconnect-vs-thaw ordering (S1), negotiation repeatability (S5), packet-rate/log throttling (S7), caller threading and library setlocale (S8), charset.c internals; no runtime/ASan test run.
