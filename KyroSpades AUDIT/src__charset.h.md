# Audit: src/charset.h
- Lines/bytes: 55 lines, 2306 bytes.
- Role: Declaration-only header for the wire-text encoding boundary: CP437-to-UTF-8 conversion, UTF-8 validation/length, printable-ASCII detection, and the `0xff` UTF-8-chat prefix. It contains no executable code except the prefix macro, so its risk is almost entirely contract accuracy for `charset.c` and its callers.
- Overall risk verdict: Low. Guard, includes, declared signatures, and the stated printable range check out against the implementation snippets consulted; the real weaknesses are an internally contradicted `charset_utf8_length` precondition, several undocumented pointer/termination/capacity rules, a code-proven outbound truncation that can split a UTF-8 codepoint (F3), and an inbound path that does not validate UTF-8 despite the protocol description (S1).

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict / finding IDs |
|---|---|---|---|
| 1-18 | Licence comment | GPL notice. | Clean. |
| 19-24 | Include guard and includes | `CHARSET_H` guard; includes `<stdbool.h>`, `<stddef.h>`, `<stdint.h>`, all needed by the declarations. | Clean; Suggestion 1 (`extern "C"`). |
| 25-31 | Protocol comment and `CHARSET_UTF8_PREFIX` | States wire text is CP437 unless `0xff`-prefixed UTF-8, server text is converted inbound, and non-printable-ASCII client text is marked outbound; defines prefix as `0xffu`. | F3, Suspected S1; Suggestion 3. |
| 32-35 | `charset_cp437_glyph` declaration | One CP437 byte to UTF-8 in `out[4]`, returning byte count; bytes below `0x80` encode to themselves. | F2, S2. |
| 36-39 | `charset_utf8_length` declaration | Sequence length from a lead byte, with caller required to have checked well-formedness. | F1. |
| 40-43 | `charset_utf8_well_formed` declaration | Validator said to reject overlong forms, surrogates, codepoints above U+10FFFF, and truncated/bad continuations; implementation snippet matches that list. | Logic clean; F2 for NULL/empty contract, S1 for chat-path non-use. |
| 44-47 | `charset_is_printable_ascii` declaration | True iff all bytes are `0x20`-`0x7E`; implementation snippet uses exactly `c < 0x20 || c >= 0x7f` rejection. | Range clean; F2 for NULL/empty contract. |
| 48-53 | `charset_cp437_to_utf8` declaration | Bounded CP437-to-UTF-8 conversion, bytes below `0x80` copied verbatim for colour codes, never splitting a codepoint, return excluding terminator. | F2, S2; Suggestion 2. |
| 54-55 | `#endif` | Closes include guard. | Clean. |

## Confirmed bugs

### [F1] `charset_utf8_length` precondition is contradicted by an existing caller and leaves invalid-lead results unspecified — Severity: Low; Category: API contract / documentation
- Location: lines 37-39.
- Evidence:
  ```c
  /* Length in bytes of the UTF-8 sequence a lead byte starts, 1 for ASCII. The
     caller must have checked that the sequence is well formed. */
  size_t charset_utf8_length(uint8_t lead);
  ```
  The implementation snippet (`charset.c:69-74`) is total but undocumented for invalid leads: `0x80`-`0xbf` and `0xf5`-`0xff` return 4, while overlong leads `0xc0`/`0xc1` return 2. The caller that needs a total function, `pie_menu_ext.c:201-206` (`trim_incomplete`, called on a possibly truncated tail at `pie_menu_ext.c:267-268`), calls it precisely on a sequence that may be incomplete/invalid, relying on that undocumented behaviour to trim e.g. a lone `0xff` (returns 4, so `i - 1 + want > n` cuts it). The other caller, `store` at `pie_menu_ext.c:40`, operates on UTF-8 already validated by `read_string` (`pie_menu_ext.c:26`), so it does satisfy the precondition.
- Why it is wrong: The header forbids the one in-tree use that needs a total function. A maintainer who "fixes" the implementation to assert, return 1, or return 0 for invalid leads per the stated precondition would silently break truncation trimming and leave invalid tail bytes in expanded pie-menu text; a new caller following the header cannot predict the result for a continuation or `0xf5`-`0xff` byte.
- Trigger/specific case: Any refactor of `charset_utf8_length` for invalid leads, or a new caller passing an unchecked lead byte from server text (continuation `0x80` yields a misleading length of 4).
- In-game / runtime effect: Currently none observed — the undocumented results happen to make trimming work. Risk is regression/mojibake or a caller skipping 4 bytes over a short buffer if it trusts the return without a bounds check.
- Suggested fix: Make the contract total and explicit, e.g. document the return for every byte class (`0x00`-`0x7f`:1, `0xc0`-`0xdf`:2, `0xe0`-`0xef`:3, otherwise:4) and state that this is a lead-byte classification only, not validation; or change `trim_incomplete` to classify invalid leads itself and keep the strict precondition. The first option matches current behaviour with no code change.

### [F2] Pointer, empty-input, termination, capacity, and aliasing contracts are undocumented and inconsistently implemented — Severity: Low; Category: API contract / memory safety hazard
- Location: lines 33-35, 41-43, 45-47, 49-53.
- Evidence:
  ```c
  size_t charset_cp437_glyph(uint8_t byte, char out[4]);
  bool charset_utf8_well_formed(const uint8_t* s, size_t length);
  bool charset_is_printable_ascii(const char* s, size_t length);
  size_t charset_cp437_to_utf8(char* out, size_t capacity, const uint8_t* in, size_t length);
  ```
  From the implementation snippets: `charset_cp437_glyph` writes exactly the returned 1-3 bytes with no NUL terminator (`charset.c:42-63`, via the glyph wrapper at `charset.c:65-67`), but the header never says "not NUL-terminated" and plain `char out[4]` decays to a pointer so the compiler does not enforce the 4-byte destination in C. `charset_cp437_to_utf8` guards `if(!out || !capacity) return 0;` and writes no terminator in that case, and `capacity` includes the terminator (`o + n > capacity - 1`, `charset.c:119-130`), none of which the header states — it only says the return excludes "the terminator". Empty/NULL behaviour is likewise unstated and mixed: `charset_utf8_well_formed(NULL, 0)` and `charset_is_printable_ascii(NULL, 0)` return true and `charset_cp437_to_utf8(buf, cap, NULL, 0)` writes just the terminator, while the same pointers with `length > 0`, and `charset_cp437_glyph(byte, NULL)`, dereference NULL. Aliasing is not forbidden, yet in-place `charset_cp437_to_utf8((char*)in, cap, in, len)` corrupts unread input because output advances up to 3 bytes per input byte.
- Why it is wrong: A caller cannot infer a uniform policy from the header. The plausible mistakes are treating the glyph buffer as a C string (reading uninitialised bytes past the returned length, potentially past the 4-byte array), reading `out[0]` after a `capacity == 0` conversion expecting a terminator that was never written, or assuming NULL-with-zero-length is either always safe or always forbidden.
- Trigger/specific case: `char g[4]; charset_cp437_glyph(0x81, g); puts(g);` or `charset_cp437_to_utf8(buf, 0, in, len); use(buf[0]);`.
- In-game / runtime effect: No current caller found by the symbol grep does this — `pie_menu_ext.c:44-48` uses the glyph length, `network.c:248` passes `sizeof body`, and buffers are distinct — so this is a latent crash/garbage-output hazard for future callers, not an observed in-game bug.
- Suggested fix: Document per function: glyph output is not NUL-terminated and `out` must hold 4 bytes (declare `char out[static 4]` where the project's C standard allows); `capacity` includes the terminator and `capacity == 0`/`out == NULL` writes nothing and returns 0; input pointers may be NULL only when `length == 0` (or forbid NULL entirely while keeping the `!out || !capacity` guard, which is still needed so `capacity == 0` writes nothing); `in` and `out` must not overlap (or add `restrict`).

### [F3] Outbound chat truncation can split a UTF-8 codepoint and emit it under the UTF-8 prefix — Severity: Low; Category: protocol / truncation (promoted from S1)
- Location: lines 26-30 (protocol description); integration at `network.c:2135-2148`.
- Evidence:
  ```c
  size_t length = strlen(text);
  const size_t capacity = sizeof(((struct PacketChatMessage*)0)->message) - 1; /* 254 */
  if(length > capacity) length = capacity;
  bool prefix = !charset_is_printable_ascii(text, length);
  if(prefix && length == capacity) length = capacity - 1; /* 253 */
  ```
  followed by prefixing `CHARSET_UTF8_PREFIX` and `memcpy(packet + offset, text, length)` (`network.c:2144-2146`). The cut to 253 is by bytes, with no codepoint-boundary adjustment; `message` is `char[255]` (`network.h:368`).
- Why it is wrong: When a multi-byte character ends exactly at byte 254, reducing `length` to 253 keeps its lead byte (and, for 3-/4-byte characters, some continuations) but drops the final continuation, so the packet claims UTF-8 via `0xff` yet contains a truncated sequence. This is provable from the code alone, unlike the downstream renderer effect left in S1.
- Trigger/specific case: A chat line of 252 ASCII bytes plus one 2-byte character (254 bytes total), or the same prefix followed by further text so the initial cap to 254 lands at that boundary.
- In-game / runtime effect: The server and receiving clients get invalid UTF-8; expected mojibake, a replacement glyph, or a dropped tail on receivers. No local memory unsafety: the packet write itself stays in bounds.
- Suggested fix: After capping and reserving the prefix byte, truncate back to a codepoint boundary (the `trim_incomplete` pattern at `pie_menu_ext.c:201-206`, applied to validated local UTF-8) before prefixing, and state the requirement in the header comment.

## Suspected issues / needs runtime test

### [S1] Protocol comment omits UTF-8 validation, and the inbound chat path does not validate — Severity: Medium (suspected); Category: untrusted input / integration
- Location: lines 26-30 (protocol description), with the validator declared at lines 41-43.
- Evidence: The header says server text is converted on the way in and client text is marked when not printable ASCII, but does not state that `0xff`-prefixed payloads must pass `charset_utf8_well_formed`. In the snippets consulted, inbound chat (`network.c:241-246`) strips `0xff` and `memcpy`s the rest into `body` with no validation before popup/chat use. The symbol grep found `charset_utf8_well_formed` used only in `pie_menu_ext.c:26`, not in the chat path. (The outbound codepoint-split half of the original S1 is code-proven and is now F3.)
- Why it may be wrong: A server can send `0xff` followed by an overlong/surrogate/truncated sequence and it reaches the font/chat renderer as-is.
- Trigger/specific case: Malicious/buggy server chat body `ff c0 80` or `ff f5 80 80 80` (body length comes from the packet length at `network.c:232-233`, so such bytes are not filtered by NUL termination).
- In-game / runtime effect: Unknown without testing the font decoder — at minimum mojibake/replacement glyphs or a dropped tail; a decoder that trusts lead-byte length without bounds checks could read past the string. That decoder was not in scope, hence suspected rather than confirmed.
- How to test / suggested fix: Send the malformed bodies from a test server under ASan, observing popup/chat rendering. Fix by validating inbound prefixed chat with `charset_utf8_well_formed` (falling back to CP437 or sanitising on failure) and stating that requirement in the header comment.

### [S2] Verbatim pass-through of NUL and non-colour control bytes in converted output — Severity: Low (suspected); Category: untrusted input / string handling
- Location: lines 33-35 and 49-52.
- Evidence: "A byte below 0x80 encodes to itself" / "Bytes below 0x80 are copied as they are, so the chat colour codes keep their meaning." Colour codes are only `1`-`7` in the snippets consulted (`chatlog.c:345-353`, `main.c:2053-2059`), but the conversion also copies `0x00`, `0x08`-`0x1f` (including ESC and newline), and `0x7f`. An input of `{'A', 0x00, 'B'}` therefore returns 3 with an embedded NUL, while C-string consumers — including the inbound chat caller at `network.c:248`, which ignores the return value — see only `"A"`.
- Why it may be wrong: Embedded NUL silently truncates converted server text for every length-ignorant consumer, and ESC/newline pass-through can spoof line breaks in chat/popups or escape sequences if the text is ever written to a terminal/log. The header gives downstream code no warning that "converted" output may contain controls beyond colour codes `1`-`7`.
- Trigger/specific case: Server CP437 chat/kick-reason body containing `41 00 42`, `1b 5b 33 31 6d`, or an embedded `0x0a`.
- In-game / runtime effect: Truncated or multi-line-looking system/chat text is plausible; terminal/log injection depends on sinks not inspected here. It is also possible the wire format already treats the first NUL as the terminator, making truncation correct — hence suspected.
- How to test / suggested fix: Send the above bodies from a test server and check popup, chat, kick reason, and any log file. If not intended, map `0x00` and controls other than `1`-`7` (and any deliberately allowed `\n`/`\t`) to a replacement/space in conversion, or document in the header that callers must sanitise and must use the returned length.

## Gameplay / physics / feel risks
No physics, timing, or collision code is declared here, so those categories do not apply. Text-feel risks are the malformed-UTF-8 mojibake in S1, the confirmed outbound codepoint split in F3, and the silent truncation/control pass-through in S2. One inherent protocol ambiguity is worth noting for feel only: a legacy CP437 message whose first byte is `0xff` (non-breaking space) is indistinguishable from the UTF-8 prefix under lines 26-27, so it will be stripped and the remainder read as UTF-8; that is the documented design, not counted as a bug.

## Suggestions (not bugs)
1. Wrap declarations in `#ifdef __cplusplus extern "C" { ... } #endif`. Benefit: header becomes includable from a C++ translation unit without link-time name-mangling failures. Risk/effort: negligible; the tree currently appears C-only (87 `.c`, 93 `.h`, no C++ sources found), so this is purely future-proofing.
2. Give `charset_cp437_to_utf8` a truncation signal or required-size query (e.g. return the would-be length snprintf-style, or document that `out == NULL, capacity == 0` returns the needed size instead of the current 0). Benefit: callers can distinguish exact fit from silent truncation, which the current return cannot when it equals `capacity - 1` or when a single glyph does not fit. Risk/effort: small API change; existing callers ignoring the return are unaffected if semantics are added carefully.
3. Document that the prefix must only be compared against unsigned bytes, casting a `char` operand to `unsigned char` first. Benefit: avoids the trap where comparison against a signed `char` holding `0xff` (value -1) is never equal. Typing the macro as `((uint8_t)0xff)` would not fix that trap, because integer promotion converts it to `int` 255, still unequal to -1. Current uses are safe: `network.c:241` compares `unsigned char raw[0]`, and `network.c:2145` only assigns the macro. Risk/effort: trivial.
4. Add boundary test vectors for the declared contracts: CP437 bytes `0x00`, `0x1f`, `0x20`, `0x7e`, `0x7f`, `0x80`, `0xff`; UTF-8 overlong `c0 80`, surrogate `ed a0 80`, `f4 90 80 80` (above U+10FFFF), truncated `e2 82`; conversion capacities 0, 1, and exact-fit. Benefit: locks in F1's total-function table and F2's documented edge cases against regression. Risk/effort: low, test-only.

## Cross-file checks
- Symbol grep for `charset_cp437_glyph|charset_utf8_length|charset_utf8_well_formed|charset_is_printable_ascii|charset_cp437_to_utf8|CHARSET_UTF8_PREFIX|charset.h` across `src/`: definitions in `charset.c`, callers only in `network.c` and `pie_menu_ext.c` — used to confirm no other callers and that signatures match.
- `src/charset.c:40-63` — `utf8_encode` writes no terminator (F2).
- `src/charset.c:60-119` — glyph/length/validator/printable implementations vs header claims (F1, F2, block verdicts).
- `src/charset.c:119-131` — conversion capacity/terminator/guard behaviour (F2, S2).
- `src/network.c:230-260` — inbound chat prefix handling and conversion call (S1, S2).
- `src/network.c:2125-2160` — outbound chat truncation and prefix decision (F3).
- `src/pie_menu_ext.c:15-55` — validated UTF-8 read and glyph/length use in `store` (F1, F2).
- `src/pie_menu_ext.c:190-220` and `src/pie_menu_ext.c:240-271` — `trim_incomplete` definition and call on truncated output (F1); plus a grep for `trim_incomplete` confirming those are its only occurrences.
- `src/main.c:2045-2075` and `src/chatlog.c:340-365` — colour codes are `1`-`7` and other controls are rejected/stripped elsewhere (S2); reached via a colour-code grep.
- `src/network.h:360-375` — `PacketChatMessage.message[255]` sizing for the S1 truncation case; reached via a `PacketChatMessage` grep.
- Extension/guard-collision check across `src/`: 87 `.c` / 93 `.h` files and no other `CHARSET_H` definition (Suggestion 1, guard verdict).

## Coverage statement
Read the entire assigned file myself as one numbered chunk, lines 1-55 (55 lines, 2306 bytes, trailing newline present), and built the block map above from that reading; every line is covered by the tiling table with no gaps. Cross-file reading was limited to the logged snippets (each at most ~60 lines) needed to resolve the header's contracts. I did not read the CP437 mapping table itself, the font/chat renderer's UTF-8 decoder, the UTF-8 Chat extension specification referenced at line 27, or any log/terminal sink, so renderer behaviour on malformed UTF-8 (S1) and control-byte effects downstream (S2) remain unverified and are labelled suspected accordingly.

## Verification pass 1
- Source lines re-read: 55; findings checked: 8 (F1, F2, S1, S2, Suggestions 1-4; F3 created by promotion below).
- Corrections: (1) F1 now notes the second `charset_utf8_length` caller `store` at `pie_menu_ext.c:40` satisfies the precondition via validation at `pie_menu_ext.c:26`, so only `trim_incomplete` needs the total function; (2) F2 glyph/encoder citation corrected to `charset.c:42-63` plus wrapper `65-67`; (3) F2 fix no longer suggests removing the `!out || !capacity` guard, which `capacity == 0` still needs; (4) Suggestion 3 corrected — `((uint8_t)0xff)` does not fix signed-`char` comparison because of integer promotion to `int` 255, so the fix is casting the operand to `unsigned char`. Header verdict, coverage-table label, gameplay note, and cross-file label updated to match the promotion below.
- False positives removed/downgraded: none. F1 and F2 re-verified against `charset.c` and both callers and kept at Low; S2 kept suspected because pass-through is proven but whether embedded-NUL truncation is unintended depends on wire-format intent.
- Missed findings added: none new. Promoted: the outbound codepoint-split half of S1 to confirmed F3 (Low), since `network.c:2135-2148` proves invalid UTF-8 is emitted at the 254-to-253 byte cut; S1 narrowed to the inbound validation gap, whose effect remains renderer-dependent.
- Coverage fixes: none needed — the table already tiles 1-55 contiguously with ranges matching the source; only the 25-31 verdict label gained F3.
- Remaining unverified: font/chat renderer behaviour on malformed UTF-8 (S1), log/terminal sinks for control bytes (S2), the UTF-8 Chat extension specification, individual CP437 table entries in `charset.c` (only its `unsigned short` type, hence the 3-byte glyph maximum, was rechecked), and the `main.c:2053-2059` colour-code snippet (the `chatlog.c:345-353` 1..7 range was re-verified).
