# Audit: src/client_key.c
- Lines/bytes: 251 lines, 8836 bytes. Role: per-server-address Ed25519 client identity (aosprotocol extension 2): loads/stores up to 64 seeds in `client_key.dat`, derives TweetNaCl keypairs deterministically from a seed, and signs a server nonce once per negotiated connection. Overall risk: **Medium** — memory handling is mostly bounded and fail-closed on entropy, but identity/privacy guarantees are weakened by address-as-string handling, a destructive/non-atomic seed store, duplicate-entry handling, and a signature not bound to the server; several caller-dependent risks could not be verified from this file alone. Findings after verification pass 1: 8 confirmed (F1-F8), 5 suspected (S1, S3, S4, S6, S7).

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-19 | Includes, constants, prefix | stdio/stdlib/string, project headers, TweetNaCl, Windows header; file name, max 64, secret length, 16-byte signing prefix | OK; prefix is exactly 16 chars, no NUL needed. See S3 |
| 20-31 | `client_key_entry`, globals | Address+seed entries[64], count, loaded latch, current address, negotiated/answered flags | F2, F4, S1 |
| 32-48 | `pending_seed`, `randombytes` | Deterministic seed injection into TweetNaCl; zero-fill + log if no pending seed | S3 |
| 49-60 | `client_key_derive` | Parks seed, calls `crypto_sign_keypair`, zeroes outputs on failure | F6, S3 |
| 61-67 | `hex_value` | Hex digit to value or -1 | OK |
| 68-76 | `hex_encode` | Lowercase hex + NUL; caller buffers sized 65 | OK for internal len=32 |
| 77-87 | `hex_decode` | Exact-length check, per-digit validation, partial write on late failure | OK in current use; F7 |
| 88-113 | `client_key_entries_load` | One-shot parse of `client_key.dat` lines `address hexseed`, skips blank/`#`, caps at 64 | F2, F3, F4, F7 |
| 114-129 | `client_key_entries_save` | Truncates and rewrites whole store as plaintext hex | F4, F5, S4, S7 |
| 130-154 | `client_key_random` | Windows BCryptGenRandom via dynamic load; POSIX `/dev/urandom`; fail-closed | Mostly OK; minor latch/DLL issues in Suggestions |
| 155-175 | `client_key_entry_for` | Exact-string lookup; creates entry with OS entropy, appends, saves | F2, F4, F5 |
| 176-181 | `client_key_reset_connection` | Clears negotiated/answered/current address | OK; contrast S1 |
| 182-186 | `client_key_set_server` | Sets current address (truncated), clears answered, keeps negotiated | F2, S1 |
| 187-191 | `client_key_set_negotiated` | Sets negotiated, unconditionally clears answered | S1 |
| 192-195 | `client_key_negotiated` | Getter | OK |
| 196-199 | `client_key_enabled` | `settings.client_key_login != 0` | OK |
| 200-204 | `client_key_count` | Loads store, returns count | F4 latch side effect |
| 205-219 | `client_key_forget_server` | Removes first matching entry, zeroes tail slot, saves, clears answered | F3, F5, S1 |
| 220-251 | `client_key_build_response` | Guards, get/create entry, derive, sign prefix+nonce, emit 97-byte response, latch answered | F1, F6, S1, S7 |

## Confirmed bugs

### [F1] Signature is not bound to the server address — relayable response — Severity: Medium; Category: protocol/identity
- Location: lines 231-247 (also prefix at 19).
- Evidence: `memcpy(message, client_key_prefix, sizeof client_key_prefix); memcpy(message + sizeof client_key_prefix, nonce, CLIENT_KEY_NONCE_LEN);` then signs only that.
- Why wrong: The signed bytes contain no server address/identity or channel binding, so a response obtained by server A for a nonce issued by server B is byte-for-byte valid at B for that public key.
- Trigger/case: Malicious/colluding A forwards B's live challenge nonce to a victim who connects to A with the extension enabled; attacker replays victim's A-key response to B. Nuance limiting severity: per-address keys mean this does not impersonate the victim's established B-address key (different keypair); it claims/links the A identity at B, e.g. first-use registration.
- In-game/runtime effect: Cross-server identity linking/claiming despite the per-address design goal stated in the header.
- Suggested fix: Protocol revision: sign prefix + length-prefixed canonical server address + nonce (both sides, versioned prefix e.g. `AoS client key 2`); until then document relay limitation. Do not change unilaterally or interop breaks.

### [F2] Address is neither validated nor canonicalised: truncation collisions and store-format injection — Severity: Medium; Category: privacy/data integrity
- Location: lines 99-103, 126, 160, 167, 183-185. `CLIENT_KEY_ADDRESS_LEN` is 64 (header).
- Evidence: `snprintf(current_address, sizeof current_address, "%s", address ? address : "");` and save `file_printf(file, "%s %s\n", entries[i].address, secret);` with load parsing `sscanf(line, "%63s %64s", ...)`.
- Why wrong: (a) Addresses >63 chars are silently truncated in both `current_address` and the entry, so distinct servers sharing a 63-char prefix share one key — direct cross-server correlation, defeating the feature's purpose. (b) An address containing whitespace cannot round-trip (load splits on it; key lost or misparsed each restart). (c) A leading `#` makes the saved line a comment on reload (key silently forgotten). (d) An embedded newline injects extra lines into `client_key.dat`, potentially planting entries for other addresses with chosen seeds. No validation exists in this file; exploitability of (b)-(d) depends on the unverified caller address format.
- Trigger/case: Long hostname/URI >63 chars; address string containing space/`#`/newline reaching `client_key_set_server`.
- In-game/runtime effect: Same identity presented to different servers, identity churn on restart, or planted identity entries.
- Suggested fix: Reject (don't truncate) addresses that are empty, >=64 chars, or contain whitespace/control/`#`-initial; or store a hash/length-prefixed escaped form. Canonicalise (case, trailing dot, default port) at one boundary.

### [F3] Duplicate addresses in store defeat `client_key_forget_server` — Severity: Low; Category: privacy/logic
- Location: lines 95-104 (load), 159-160 (lookup), 209-217 (forget).
- Evidence: Load appends every valid line with no duplicate check; forget removes only the first match and `return true;`.
- Why wrong: With two lines for one address, lookup uses the first, forget deletes only the first and saves the second back to disk. The "forgotten" identity (second seed) remains and is used on the next challenge.
- Trigger/case: Hand-edited/merged/restored `client_key.dat` containing a duplicated address (normal create path cannot produce this, and `client_key_forget_server` currently has no caller in `src/` — see F8 — so this is latent until that API is wired up; hence Low).
- In-game/runtime effect: User believes key is deleted; client keeps identifying with a stored seed for that server.
- Suggested fix: Dedupe on load (keep first, log/drop later duplicates) and make forget remove all matches.

### [F4] Partial/failed load is latched, then next save permanently destroys unloaded entries — Severity: Medium; Category: data loss
- Location: lines 89-95, 112, 115-128, 162-173.
- Evidence: `entries_loaded = true;` is set before `file_load`; load stops at `entry_count < CLIENT_KEY_MAX` with no warning for the remainder; save rewrites the file from memory only.
- Why wrong: Three loss paths: (1) transient `file_load` failure (OOM/permissions) is indistinguishable from "no file" and never retried, yet creating one new key then truncates the real store to that single entry; (2) entries beyond 64 are silently ignored on load and deleted on next save; (3) malformed lines are dropped on load and permanently erased on next save (an embedded NUL likewise hides all later entries from the C-string parser, with the same erasure on save). `client_key_count` (settings screen) also latches the load.
- Trigger/case: >64 stored servers; unreadable-but-existing file at first access followed by joining a new server; one corrupted line plus any create/forget.
- In-game/runtime effect: Irrecoverable loss of server identities (account/whitelist recognition) with no warning in cases (1)/(2).
- Suggested fix: Distinguish missing vs failed load and refuse to save over a store that failed to load; log and preserve overflow/malformed lines, or raise/expire the cap explicitly; only latch `entries_loaded` on success-or-absent.

### [F5] Save is non-atomic and write errors are ignored; create/forget report success anyway — Severity: Medium; Category: data loss/ignored errors
- Location: lines 115-129, 168-174, 211-216. `file_printf`/`file_close` return `void` per `file.h`.
- Evidence: `file_open(CLIENT_KEY_FILE, "w")` truncates in place; no temp file/rename/fsync; `entry_count++; client_key_entries_save(); return entry;` and forget `return true;` regardless of save outcome (only open failure is even logged).
- Why wrong: Crash/power loss/disk-full mid-save can truncate or corrupt all seeds. If saving fails, a newly created key is still used this session then silently changes next restart; a "forgotten" key resurrects next restart.
- Trigger/case: Process kill or disk full during create/forget; write failure (disk full/quota) after open succeeds.
- In-game/runtime effect: Identity loss/churn or undeleted identity, with UI told it succeeded.
- Suggested fix: Write to temp file in same directory, flush/fsync, rename over target; make `file_printf`/`file_close` (or a new API) report errors and propagate failure from save to create/forget callers.

### [F6] Keypair-derivation failure is swallowed; zero public key is sent and `answered` latches — Severity: Low; Category: logic/ignored error
- Location: lines 50-60, 227-249.
- Evidence: `client_key_derive` returns `void` and zeroes outputs on failure; `client_key_build_response` never checks and proceeds to `crypto_sign(...)`, then `answered = true;`.
- Why wrong: On derivation failure the response carries an all-zero public key with a signature made under the zeroed secret, which cannot verify against that public key; the one-answer latch then blocks any retry on this connection. Probability is low (TweetNaCl keypair essentially never fails), hence Low.
- Trigger/case: `crypto_sign_keypair` returns non-zero.
- In-game/runtime effect: Login/identity silently fails for that connection; misleading "Answered the client key Challenge" log.
- Suggested fix: Return `bool` from derive; on failure return 0 before signing without setting `answered` (and don't persist/use a fresh entry until derivation succeeds).

### [F7] Parser accepts overlong/trailing-junk tokens and all-zero seeds — Severity: Low; Category: input validation
- Location: lines 101-102.
- Evidence: `sscanf(line, "%63s %64s", address, secret) == 2 && hex_decode(secret, ...)` — a secret token longer than 64 chars is truncated to its first 64 hex chars and accepted; extra trailing tokens are ignored; an all-zero (publicly known) seed is accepted. Conversely an address token >63 chars leaves its remainder to be parsed as the secret, so such lines are mangled/rejected rather than diagnosed.
- Why wrong: Corrupted/tampered store lines can silently become a different (or known) identity instead of being rejected.
- Trigger/case: Edited file with 65+ hex chars, `addr <64hex> junk`, or zero seed.
- In-game/runtime effect: Wrong/impersonable identity used without warning.
- Suggested fix: Parse with `%63s %64s %c` requiring exactly 2 conversions and token-boundary checks (or manual tokenisation with length checks); warn on all-zero seed.

### [F8] Forget/count API is not wired up — no caller in `src/` — Severity: Low; Category: dead API/UX
- Location: lines 201-219 (API declared `client_key.h:43-47`).
- Evidence: Grep of `src/` finds no caller of `client_key_forget_server`, `client_key_count` (or the `client_key_negotiated` getter) outside `client_key.c`/`client_key.h`, despite the header promising deletion and a settings-screen count.
- Why wrong: The only way to forget a key or remedy a full 64-entry store is hand-editing/deleting `client_key.dat` (as the save-file comment says); the implemented forget path (and its F3 duplicate bug) is unreachable in the shipped client code in this tree.
- Trigger/case: User wants to reset identity for a server, or store is full and a new server cannot be answered.
- In-game/runtime effect: No in-game remedy; identity persists until manual file surgery.
- Suggested fix: Wire forget/count into the settings UI (fixing F3 first), or remove the API and header claims if manual deletion is the intended design.

## Suspected issues / needs runtime test

### [S1] `client_key_set_negotiated` re-arms answering if extension-info is repeated — Severity: Low (suspected); Category: state machine
- Location: lines 177-191, 215, 223, 248.
- Evidence: `client_key_set_negotiated` clears `answered` even if the value is unchanged; `client_key_set_server` clears `answered` but not `negotiated`; forget also clears `answered`. Only `client_key_reset_connection` clears all three.
- Why suspected: Verification narrowed this: `network.c` calls reset before connect attempts (2322, 2444) and on disconnect paths (2196, 2625), set_server only after connect (2288, 2412), and set_negotiated from the extension-info handler (1886); forget currently has no caller (F8), so the stale-address/forget re-arm paths are not reachable as wired. Remaining risk: if a server sends extension-info again after the client answered, set_negotiated(true) re-arms and a second Challenge is answered on the same connection, breaking the once-per-connection contract (same key, so impact is limited). Whether duplicate extension-info packets are processed was not verified.
- How to test: Send duplicate extension-info plus a second Challenge on one connection and count Responses.
- Suggested fix: Clear `answered` only in `client_key_reset_connection` (and on a genuine server change), not on same-value set_negotiated; bind negotiated+address as one per-connection snapshot.

### [S3] Global `randombytes` override: zero entropy for any other caller, pending-seed over-read, thread/reentrancy race — Severity: Medium (suspected); Category: crypto/memory
- Location: lines 33-59.
- Evidence: Non-static `void randombytes(...)` copies `pending_seed` for `(size_t)len` bytes with no length check, else `memset(out, 0, len)` plus a log.
- Why suspected: (a) Any other current/future TweetNaCl user expecting entropy silently gets zeros (predictable keys) — grep found no other `randombytes` calls in `src/`, but `deps/` was not searched and symbol interposition/link collision with another provider is possible. (b) If `crypto_sign_keypair` ever requested !=32 bytes, `memcpy` over-reads the 32-byte seed (or under-fills). (c) "Single threaded" is asserted in a comment, not enforced; concurrent derive/build would race `pending_seed` and could cross seeds between servers. (d) NULL seed/public/secret to the exported derive would crash inside TweetNaCl rather than fail cleanly.
- How to test: Check vendored TweetNaCl `crypto_sign_keypair` randombytes length and all link units for `randombytes`; ASan derive with canary seed; confirm threading model of connection handling.
- Suggested fix: Clamp/verify `len == CLIENT_KEY_SEED_LEN` and fail closed otherwise; prefer a TweetNaCl variant/API taking an explicit seed; add NULL guards in derive; document/enforce single-thread use.

### [S4] Plaintext seeds with no permission restriction in this file — Severity: Medium (suspected); Category: security
- Location: lines 115-127.
- Evidence: Seeds are written as plaintext hex via `file_open(..., "w")`; no chmod/ACL call here.
- Why suspected: Verified: `file_open` (`file.c:228-258`) is plain `fopen` with no chmod/ACL (Android path likewise, and its legacy fallback can even write under `/sdcard/KyroSpades/`), so the file inherits umask/inherited ACLs/shared-storage exposure and other local users/processes may read/copy a seed and impersonate the player; actual exposure depends on platform/umask, hence still suspected. Plaintext at rest may be an accepted design (like SSH keys), but then 0600-equivalent protection is the expected mitigation.
- How to test: Check created file mode/ACL on Linux and Windows, and where the Android fallback actually writes.
- Suggested fix: Create with owner-only permissions (0600 / restricted DACL) in `file_open` or after save; warn if permissions are broader.

### [S6] Address normalisation/fragmentation and `room:` namespace collision — Severity: Low (suspected); Category: identity UX
- Location: lines 160, 183-185, 210.
- Evidence: Identity is exact `strcmp` on the caller-supplied string. Verified caller forms: `"%s:%i"` ip:port (`network.c:2286-2288`, 80-char buffer) and `"room:%s"` room code (`network.c:2410-2412`).
- Why suspected: If `ip` is sometimes a hostname (case variants) and sometimes an IP, the same server gets multiple identities (recognition loss); room-code case sensitivity is likewise unknown — upstream construction of `ip`/`code` was not inspected. Concrete collision shape: connecting to a host literally named `room` on port N yields address `room:N`, identical to joining room code `N`, so those two unrelated contexts would share one key.
- How to test: Enumerate address forms reaching `client_key_set_server` (server list, aos:// URI, favourites, direct IP, room codes); try host `room` vs room code.
- Suggested fix: Namespace both forms (e.g. `ip:`/`room:` prefixes, with migration for existing stores) and canonicalise once (lowercase host, normalised port inclusion); document what constitutes a server identity.

### [S7] Secret wiping may be elided / seed residue in freed and stack buffers — Severity: Low (suspected); Category: security hygiene
- Location: lines 100, 112, 124-126, 239.
- Evidence: `memset(secret_key, 0, sizeof secret_key);` on a dead local may be optimised away; the loaded file buffer containing all seeds is `free(data)` without wiping; hex `secret` stack buffers in load/save are not wiped. (The forget-path wipe of the static entry at line 213 is observable and fine.)
- How to test: Inspect optimised disassembly for the line-239 wipe; core-dump/heap inspection is out of scope for normal threat models.
- Suggested fix: Use `explicit_bzero`/`SecureZeroMemory`/volatile wipe helper for secret_key, hex buffers, and the load buffer before free.

## Gameplay / physics / feel risks
N/A for physics/movement — this file has no gameplay simulation. Player-facing feel risks are identity ones cross-referenced above: silent non-answer when the 64-entry store is full (lines 162-165, log only), identity churn after save/load failures (F4/F5), and undeletable identity (F3/F8). Performance is a non-issue: load once, one derive+sign per connection, save rewrites at most 64 short lines; nothing runs per-frame.

## Suggestions (not bugs)
1. Derive scanf widths from the constants (stringified macros) instead of hardcoded `%63s %64s`, so changing `CLIENT_KEY_ADDRESS_LEN`/`CLIENT_KEY_SEED_LEN` cannot silently overflow `address[64]`/`secret[65]`. Benefit: removes a latent buffer-overflow trap. Effort: small.
2. Windows entropy: retry lookup instead of latching `looked_up` on transient `LoadLibraryA` failure, and load `bcrypt.dll` by system path / `LOAD_LIBRARY_SEARCH_SYSTEM32` to avoid app-directory DLL search. Benefit: robustness/hardening. Effort: small. (POSIX side could use `getrandom`/`getentropy` and loop on `EINTR` short reads instead of failing the Challenge.)
3. Rate-limit/aggregate repeated warnings (malformed line per line, store-full per Challenge) and surface store-full/save-failure in UI, not only log. Benefit: diagnosability. Effort: small-medium.
4. Add eviction or per-server management UI for the 64 cap (currently `client_key_forget_server`/`client_key_count` have no caller in `src/` at all — F8; a full store permanently blocks new servers). Benefit: feature remains usable. Effort: medium.
5. Parser/derive tests: RFC 8032 vectors (already anticipated by header), plus fuzz cases — duplicates, >64 entries, CRLF, no trailing newline, embedded NUL, overlong tokens, whitespace-only lines (currently warned as malformed, as are indented comments). Benefit: locks in F3/F4/F7 fixes. Effort: small.
6. Rename/namespace the entropy hook if the vendored library allows, or add a link-time comment/assert that this TU is the sole `randombytes` provider. Benefit: avoids silent interposition (S3). Effort: small.

## Cross-file checks
- `src/client_key.h` lines 1-49: constants (nonce/public/seed 32, address 64, signature 64, response 97), protocol description confirming F1's signed bytes and per-address intent, API contracts for S1/F8.
- `src/file.h` lines 26-36 and `src/file.c` 191-258 (read in verification): `file_printf`/`file_close` return `void` (F5); `file_load_sized` mallocs size+1 and sets `data[size]=0`, so the parser's C-string use is safe from over-read (former S5 removed; embedded-NUL data loss folded into F4); `file_open` is plain `fopen` with no permission restriction and an Android `/sdcard/KyroSpades/` fallback (S4).
- `src/config.h` line 154: `int client_key_login;` confirms `settings.client_key_login` type for line 198.
- `network.c` callers (read in verification): Challenge handler 1806-1814 checks `len < 1 + CLIENT_KEY_NONCE_LEN` before `client_key_build_response(packet + 1, ...)` (former S2 removed); set_negotiated at 1885-1886 in extension-info handling; reset_connection at 2196/2322/2444/2625; set_server at 2288 (`"%s:%i"` ip:port) and 2412 (`"room:%s"` code) (S1/S6). No caller in `src/` for forget/count/negotiated getter (F8); no other `randombytes`/`crypto_sign*` references in `src/` (S3).
- TweetNaCl under `deps/` is not present in this audit tree, so its keypair randombytes length and return semantics remain unverified (S3/F6).

## Coverage statement
Read every line of `src/client_key.c` (1-251, 8836 bytes) from numbered output, plus the cross-file snippets listed above. Not verified: vendored TweetNaCl implementation/header (absent from tree), upstream construction of `ip`/`code` strings, whether duplicate extension-info packets are processed, threading model, created-file permissions/umask on each platform, and any tests outside `src/`. Findings depending on those are labelled Suspected with a test path; nothing unread is claimed as covered.

## Verification pass 1
- Source lines re-read: 251; findings checked: 14 (F1-F7, S1-S7); corrections: 9 — (1) S2 removed, caller length check verified; (2) S5 removed, `file_load` NUL-termination verified, embedded-NUL residual folded into F4; (3) S1 narrowed to duplicate extension-info and downgraded Medium→Low after verifying reset/set_server/set_negotiated lifecycle in network.c; (4) F3 downgraded Medium→Low (forget has no caller); (5) F8 added, incl. fixing suggestion 4/gameplay wording that implied forget was wired up; (6) S4 evidence updated with verified plain-`fopen` `file_open` incl. Android /sdcard fallback; (7) S6 rewritten with verified ip:port / room:code forms and `room:` namespace collision; (8) F5 trigger wording corrected (write failure after open, not read-only dir); (9) header counts, coverage-table S2/S5 references, cross-file checks and coverage statement updated to match verified state.
- False positives removed/downgraded: S2 and S5 removed (disproved by network.c:1807 and file.c:197-219 respectively); F3 and S1 downgraded as above.
- Missed findings added: F8 (forget/count API has no caller in src/).
- Coverage fixes: table already tiled 1-251 contiguously with correct ranges; only stale S2/S5 verdict references removed.
- Remaining unverified: TweetNaCl deps (absent from tree; S3/F6), upstream ip/code string construction (F2/S6), duplicate extension-info processing (S1), threading (S3), file permissions/umask per platform (S4), tests outside src/ (F8).
