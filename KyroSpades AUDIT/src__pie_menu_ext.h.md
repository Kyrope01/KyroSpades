# Audit: src/pie_menu_ext.h
- Lines/bytes: 88 lines, 3913 bytes.
- Role: Declaration-only interface for aosprotocol Pie Menu v1 (extension `0x31`, packet `0x71`, server-to-client): wire/context/flag constants, fixed-size `PieSlice`/`PieMenu`/`PieAim` structs, and parser/state/expansion APIs implemented elsewhere (`pie_menu_ext.c`, consumed by `pie_menu.c`/`network.c`). No executable code, so direct crash surface is nil; risk is concentrated in underspecified contracts around untrusted server strings, menu lifetime (`freeze`/`thaw`), and token expansion.
- Overall risk verdict: **Low** for the header itself; no Critical/High/Medium confirmed defect. Several Low contract defects and plausible runtime issues (notably leak on >64 replacements while frozen, S1) need tests/fixes in the implementation/UI.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-6 | File banner | Protocol provenance, IDs, version 1, server-to-client, licensing | OK; version not codified (S6) |
| 7-11 | Include guard + includes | `PIE_MENU_EXT_H`; `stdbool`/`stddef`/`stdint` — all types used are covered, header is self-contained | OK |
| 12-23 | IDs and size limits | Ext/packet IDs, 6 slices, text 255, label 64, tooltip 128, theme 64, UTF-8 max 765 (=255*3, correct for CP437→UTF-8, all mappings are BMP ≤3 bytes) | Byte-vs-char ambiguity (F3, S2, S5) |
| 24-27 | Slice flags | Bit 0 team/global, bits 1-7 reserved/ignored; no enemy channel | Polarity only implied by name `PIE_FLAG_GLOBAL` (F3) |
| 28-37 | Context bits | Block/teammate/enemy/spectator/dead/sky = bits 0-5, `KNOWN 0x3f`, bits 6-7 reserved | Combination rule unstated (S4) |
| 38-50 | `PieSlice` (452 B) | `flags`, `text_utf8`, raw `text[256]`, decoded `label[65]`, `tooltip[129]`; blank-slice rule | Truncation/termination unstated (F3, S2, S4) |
| 51-56 | `PieMenu` (2778 B) | `contexts`, `theme[65]`, 6 slices | `theme` semantics/encoding entirely undocumented (S2) |
| 57-68 | `PieAim` (60 B) | Snapshot aim: player (-1 none), block, camera ray/dir (unit), hit point; AoS wire coords, z-down, water z=63; token letters %p/%b/%r/%h in comments | Invalid-field/token semantics unstated (S5) |
| 69-72 | Lifecycle/negotiation decls | `reset_connection`, `set_negotiated`, `negotiated` — no comments | Effects/preconditions unstated (F3) |
| 73-80 | Receive/accessors | Atomic apply-or-refuse `receive(data,len)`; `owner` (empty menu counts); `count`; `pie(index)` | Framing/NULL/range/lifetime unstated (F3) |
| 81-84 | `freeze`/`thaw` | Hold applied menu alive across replacement while open | Non-nestable boolean impl, unconditional promise (F1, S1) |
| 85-88 | `expand` + `#endif` | Expand one Text into `out[out_size]`, result never re-scanned | Void: silent truncation (F2, S5) |

## Confirmed bugs
### [F1] Freeze/thaw is a boolean, but the header promises an unconditional hold with no single-owner/non-nesting rule — Severity: Low; Category: API contract / lifetime
- Location: lines 81-84. Evidence: `Hold the applied Menu alive across a replacement... none of it changes while it is held.` + `void pie_menu_ext_freeze(void); void pie_menu_ext_thaw(void);`
- Why wrong: Cross-file, the implementation is a flag, not a counter (`pie_menu_ext.c:99: void pie_menu_ext_freeze(void) { frozen = true; }`), and there is exactly one freeze site (`pie_menu.c:204`) and one thaw site (`pie_menu.c:330`, guarded by `if(server)`). The header neither states "single holder, must not nest" nor "thaw without freeze is a no-op/error", so any future/second holder (or a reopen path that freezes twice) breaks the stated guarantee: first thaw unfreezes while another holder still relies on it.
- Trigger/specific case: freeze → freeze (reopen/nested UI) → thaw → server sends replacement menu → still-open UI dereferences replaced/freed `PieMenu*` (`pie_menu.c:65,299` hold raw pointers).
- In-game/runtime effect: Latent use-after-free / menu changing under the cursor; not reachable via the single current call pair as far as grep shows.
- Suggested fix: Either document single-owner non-nestable contract + assert in freeze/thaw, or make it a refcount (`frozen++` / `if(frozen>0) frozen--`, retire-flush on reaching 0).

### [F2] `expand` cannot report truncation — Severity: Low; Category: API contract / silent data loss
- Location: line 87. Evidence: `void pie_menu_ext_expand(const char* text, const PieAim* aim, char* out, size_t out_size);`
- Why wrong: A stored Text may already be 255 bytes (line 18/46) including a token such as `%p`; expansion into the caller's 256-byte buffer (`pie_menu.c:291-293: char text[PIE_MENU_TEXT_MAX + 1]; ... expand(..., sizeof text)`) can therefore necessarily overflow and be cut, and the `void` return plus no stated truncation/NUL-termination/token-atomicity policy means the caller cannot detect it except by the `strlen(out)==out_size-1` heuristic. Cutting to the chat payload is intended (lines 16-17), but cutting mid-token-expansion (e.g. inside a substituted player name or a `/command` argument) is not addressed.
- Trigger/specific case: Server slice Text near 255 bytes ending in `%p`/`%h` whose expansion exceeds the buffer; chosen slice sends a silently shortened chat/command.
- In-game/runtime effect: Wrong/partial chat text or command argument sent as the player; no crash expected if impl respects `out_size` (not verified here).
- Suggested fix: Return `bool`/`size_t` (bytes needed / truncated flag), document guaranteed NUL termination for `out_size>0`, `out_size==0`/NULL behaviour, and whether a token expansion is emitted whole or not at all.

### [F3] Core contract points are absent from the header (documentation defects verifiable in-file) — Severity: Low; Category: documentation / integration
- Location: lines 25-27, 41-56, 69-80. Evidence: uncommented `reset_connection/set_negotiated/negotiated` (70-72); `bool pie_menu_ext_receive(const uint8_t* data, size_t len);` (75); `const PieMenu* pie_menu_ext_pie(int index);` (80).
- Why wrong: The header never states: (a) whether `receive`'s `data` includes the `0x71` packet-id byte or is payload-only, whether NULL/`len==0` is a clean refusal, or that `true` means applied (caller ignores the return, `network.c:2822`); (b) whether `receive` refuses packets when not negotiated; (c) what `reset_connection`/`set_negotiated(false)` clear (menu? owner? negotiated? frozen state?) and whether reset respects a freeze; (d) `pie()` out-of-range result (impl returns NULL, `pie_menu_ext.c:98` — undocumented) and unfrozen pointer invalidation on receive/reset; (e) that all `char[]` fields are always NUL-terminated and how embedded NULs in wire strings are handled (raw `text` "sent exactly as received", lines 44-46, cannot represent bytes after an embedded NUL in a C string); (f) `PIE_FLAG_GLOBAL` polarity explicitly (1=global is only implied by the name; "team/global bit" alone is ambiguous); (g) any cap on menu count (`count` is `int`, line 79, no `PIE_MENU_MAX_*` constant; each `PieMenu` is 2778 B).
- Trigger/specific case: A new caller/integrator guessing any of (a)-(d) — e.g. passing payload+id, or caching `pie(i)` across a packet — gets silent refusal, stale menu, or dangling pointer.
- In-game/runtime effect: Integration bugs rather than a defect in current callers, which grep shows are consistent.
- Suggested fix: Add 1-2 line contracts per declaration covering the above; add a menu-count cap constant if the parser enforces one.

## Suspected issues / needs runtime test
### [S1] Bounded retired-list leaks on extreme replacement spam while frozen (no UAF) — Severity: Low; Category: lifetime/memory leak (cross-file confirmed, header promise kept by leaking)
- Location: lines 81-84 (promise) vs cross-file `pie_menu_ext.c:60: static PieMenu* retired[64];` and `:62 pie_menu_retire(...)`.
- Why: Deferred freeing while frozen is capped at 64 retired arrays, but overflow does NOT free: `pie_menu_ext.c:64-66` only stores `if(retired_count < 64)` and comments it intentionally keeps the pointer alive rather than freeing one still referenced — i.e. each replacement beyond 64 while frozen leaks its menu array (lost pointer, never freed on thaw). The header's unconditional hold (lines 81-82) is thus kept, at unbounded leak cost under sustained server spam while the pie stays open; that bound/cost is not stated in the header.
- How to test: Open server pie (freeze), send 65-200 valid replacement menus, close/thaw, check LeakSanitizer/valgrind for leaked menu arrays (expect no UAF). Also test `reset_connection` while frozen (disconnect with pie open), not verified here.
- Suggested fix: Document the leak-on-overflow bound in the header, or refuse/queue replacements while frozen / force menu close past a cap instead of leaking.

### [S2] Label/tooltip/theme caps: bytes-after-decode vs characters, UTF-8 boundary safety, theme meaning — Severity: Medium if confirmed; Category: encoding/UI (suspected)
- Location: lines 16-21, 47-49, 54. Evidence: `No string has a length limit of its own; a client may cut what it draws.` then `LABEL_MAX 64`, `label[65]` decoded CP437→UTF-8; no `LABEL_UTF8_MAX` analogue of line 23, and the `*_MAX` macros for label/tooltip/theme are used nowhere outside this header (impl presumably uses `sizeof`).
- Why suspected: 64 CP437 chars can need 192 UTF-8 bytes (line 22's own 3× rule), so a 65-byte buffer holds as few as ~21 such chars. That is legal if caps are post-decode byte caps, but the header doesn't say so, nor that cutting is codepoint-boundary-safe; a naive byte cut yields invalid UTF-8 to the font (missing glyphs/garbage, possible font-parser stress). `theme[65]` has no stated encoding, vocabulary, case-sensitivity, empty/unknown-theme fallback, or prefix-collision behaviour after truncation.
- How to test: Send label/tooltip of 64/128 CP437 box/block chars (3-byte UTF-8), theme >64 bytes and unknown theme; inspect drawn text for split sequences and theme fallback.
- Suggested fix: State "caps are bytes after decoding, cut on a codepoint boundary" (or size buffers `MAX*3+1` if caps are characters); document theme values/fallback.

### [S4] Context combination rule and invisible-but-selectable slices undefined — Severity: Low; Category: gameplay/UI (suspected)
- Location: lines 29-40. Evidence: aim bits (block/teammate/enemy/sky) are mutually exclusive by construction, but spectator/dead are player-state bits; header doesn't say whether offering is ANY-bit or aim-bit AND state-bit, nor precedence when a dead/spectating player aims at a block. `contexts==0` menus (never offered, but count toward owner/count) vs empty menu are not distinguished. Blank rule (39-40) covers text+label empty, but text-nonempty/label-empty slices are unaddressed: drawn blank yet selectable, or label falls back to raw Text (showing literal `%p`)?
- How to test: Menus with `DEAD|BLOCK`, `SPECTATOR` only, `contexts=0`, and a text-only slice; check offering in each state and what is drawn/selectable.
- Suggested fix: Document the matching formula and the label-empty rendering/selection rule.

### [S5] `PieAim`/token semantics and 0xff payload accounting undefined — Severity: Low; Category: gameplay/encoding (suspected)
- Location: lines 18, 43-46, 58-68, 85-87. Evidence: token letters appear only in field comments (`%p/%b/%r/%h`); no token grammar, `%%` escaping, format/precision, or no-target rendering is specified.
- Why suspected: Unstated cases: `%p` when `player==-1`, `%b` when `!has_block`, `%h` when `!hit`; whether `has_block` can be true for a block behind a player who was met first (lines 61-62 pull both ways); valid `player`/block-coordinate ranges; NaN/Inf/negative-zero in ray/dir/hit floats and locale decimal point in `%r`/`%h` output; mixed encoding when a UTF-8 player name is substituted into CP437 Text (or vice versa, `text_utf8`); and whether `TEXT_MAX 255` includes the `0xff` UTF-8-chat prefix byte — if the chat payload cap includes it, a 255-byte UTF-8 Text overflows by one at send time.
- How to test: Slices using each token with no target/block/hit, player-in-front-of-block, max-length UTF-8 text; capture sent chat bytes.
- Suggested fix: Specify token grammar/formats/no-target output and state whether 255 includes the prefix.

### [S6] Version 1 is comment-only; negotiation accepts any version ≥1 — Severity: Low; Category: protocol/portability (suspected)
- Location: lines 1-3, 13; no `PIE_MENU_EXT_VERSION` macro. Cross-file: `network.c:1865: ... version >= 1` sets support, `:1933` replies with magic `{PIE_MENU_EXT_ID, 1}`.
- Why suspected: A future v2 server would be accepted and parsed as v1; correct only if the spec guarantees backward-compatible framing, which the header doesn't state. Magic `1` duplicated outside the header invites drift.
- How to test: Negotiate with server advertising version 2 and a v1-shaped menu; confirm intended behaviour.
- Suggested fix: Add `PIE_MENU_EXT_VERSION 1`, use it in `network.c`, state the accepted version range.

## Gameplay / physics / feel risks
No physics/movement code. UI/feel risks are S2 (garbled/truncated labels), S4 (wrong context offering, invisible selectable slice, dead/spectator precedence), S5 (token text sent to chat differing from expectation), and F2 (silently truncated sent text). Aim snapshot semantics (lines 58-59, taken at open, never re-read) are clearly stated and sound; z-down/wire-coordinate warning is explicit. Reserved bits are handled well: contexts masked with `PIE_CONTEXT_KNOWN` (`pie_menu_ext.c:130`) and flags masked to `PIE_FLAG_GLOBAL` (`pie_menu_ext.c:147`), matching lines 25-30.

## Suggestions (not bugs)
1. Make constants consistently typed (`PIE_FLAG_GLOBAL 1u`, `0x31u`/`0x71u`) to match context bits and avoid signed/unsigned comparison warnings in future callers. Benefit: hygiene; risk/effort: trivial.
2. Add `_Static_assert`s for struct sizes / `PIE_MENU_UTF8_MAX == 765` and a comment that structs are in-memory only, never wire/memcpy format (padding in `PieAim`: bool+3 pad at offsets 4 and 44). Benefit: prevents layout misuse; effort: trivial.
3. Consider `uint8_t` (or `unsigned char`) for raw `text` to avoid signed-`char` pitfalls (`isprint`/table indexing on bytes ≥0x80) for CP437/UTF-8 payloads. Benefit: portability; effort: moderate (touches callers), only if raw-byte handling grows.
4. Add `extern "C"` guards if any C++ TU may include this header; currently all includers are C. Benefit: future-proofing; effort: trivial.
5. Expose a max-menus constant and note allocation size per menu (2778 B) so UI caps (`pie_menu.c` offered cap) and parser caps can't drift. Benefit: bounded memory from untrusted count; effort: small.
6. Either use or remove `pie_menu_ext_negotiated()` (no caller found; `receive` checks the internal flag itself, `pie_menu_ext.c:106`) to avoid dead API. Effort: trivial.

## Cross-file checks
One batched grep over `src/` for `pie_menu_ext_*`, `PieMenu/PieSlice/PieAim`, `PIE_*` (counts + up to 14 hits/symbol), plus size arithmetic (slice 452 B, menu 2778 B, UTF-8 max 765). Snippets relied on: `pie_menu_ext.c:58,60,62-66` (menu/retired[64]/retire-leaks-on-overflow), `:91-100`, `:106` (receive refuses if not negotiated) (set_negotiated→reset, owner/count/pie-NULL/freeze-bool/thaw), `:105,113,119,130,138-139,147,209,213` (receive/calloc/context+flag masking/expand/none-aim); `pie_menu.c:54-55,65,67,123,131,182,196-197,204,228,235,289-294,299-300,330,377-392` (context table, offered pointers, aim snapshot, owner/count/freeze/thaw, send path with 256-B expand buffer and global flag, UTF-8 buffers); `network.c:1865,1879,1933,2191,2317,2439,2620,2822,2880` (version≥1 negotiation, magic version 1 reply, reset sites, receive forwarder ignoring return, packet dispatch). No other file was read in full; implementation bodies beyond these lines were not verified.

## Coverage statement
Read all 88 lines of `src/pie_menu_ext.h` (3913 bytes) with line numbers; block table tiles lines 1-88 contiguously. Cross-file evidence is limited to the single batched grep above. Verified in pass 1: retired-list overflow leaks rather than frees (`pie_menu_ext.c:64-66`) and `receive` refuses when not negotiated (`pie_menu_ext.c:106`, removing former S3). Could NOT verify: parser validation/truncation internals, token expansion formats, theme handling, or runtime behaviour — hence remaining S1 (downgraded), S2, S4-S6 are labelled as above with tests. No claim is made about code outside the cited snippet lines.

## Verification pass 1
- Source lines re-read: 88; findings checked: 9 (F1-F3, S1-S6; plus 6 suggestions and coverage table, which tiles 1-88 contiguously with correct struct sizes 452/2778/60 B).
- Corrections: (1) S1 rewritten/downgraded High-UAF-suspected -> Low leak: overflow at pie_menu_ext.c:64-66 leaks, does not free, so no UAF and header hold promise is kept; (2) S3 removed (see below); (3) consequent cross-reference updates in coverage rows 69-80, verdict line, suggestion 6, cross-file checks and coverage statement.
- False positives removed/downgraded: S3 removed — disproven by pie_menu_ext.c:106 `if(!negotiated || !data || len < 2) return false;` (header still does not document this, retained under F3(b)); S1 UAF framing downgraded as above.
- Missed findings added: none (header re-scanned block by block; NULL/truncation, lifetime, encoding, context/token and count-cap issues already covered by F1-F3/S2/S4-S6).
- Coverage fixes: none needed.
- Remaining unverified: parser internals, reset_connection while frozen, label/theme decoding boundary-safety (S2), context matching (S4), token formats/no-target output (S5), v2 negotiation intent (S6), runtime behaviour.
