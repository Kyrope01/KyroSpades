# Audit: src/http.h
- Lines/bytes: 899 lines, 34788 bytes.
- Role: Vendored single-header HTTP/1.0 client (Mattias Gustavsson http.h v1.0, MIT/public-domain licence at 840-899) with local hardening: 8 MiB response ceiling and 30 s deadline (187-197), length-bounded searches (272-292), partial-send handling (618-656). It provides non-blocking `http_get`/`http_post`/`http_process`/`http_release` over plain sockets, no HTTPS. In-tree use found is GET-only (server list, version check, co-op request in hud.c), polled from the frame loop.
- Overall risk verdict: **High for a network-facing parser.** The local hardening is real (body cap, deadline, would-block handling, clamped copies), but the response parser's remaining-length bookkeeping is wrong and reads past the received data, POSIX `FD_SET` is unguarded against high fds, and `send` can raise SIGPIPE. A hostile/compromised plain-HTTP server (or MITM, since there is no TLS) is the relevant attacker. No Critical (no confirmed remote write primitive), three High among 16 confirmed findings.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-46 | Banner, include guard, public API | `http_status_t`, `http_t`, 4 declarations | OK; no `extern "C"` (Suggestions) |
| 47-177 | Documentation + example | Usage, custom-allocator contract, per-function docs | Example busy-loops; docs promise custom allocator broken at F6 |
| 178-197 | Implementation intro, caps | `HTTP_MAX_BODY_SIZE` 8 MiB, `HTTP_TIMEOUT_SECONDS` 30 | OK defaults; macro type caveats in Suggestions |
| 198-240 | Platform includes, socket typedefs, allocator defaults | Winsock vs POSIX headers; `HTTP_MALLOC`/`HTTP_FREE` default to malloc/free | F13, S1, S2 |
| 241-269 | `http_internal_t` | Public struct first (castable), socket, header buffers, data buffer, send offsets, deadline | `address[256]` unused/uninitialised (harmless); `request_header_large` set by callers, not here |
| 270-292 | `http_internal_find`, `http_internal_find_char` | Length-bounded substring/char search | Correct in isolation; callers pass inflated lengths (F1) |
| 293-304 | `http_internal_would_block` | EWOULDBLOCK/EAGAIN/EINPROGRESS/EINTR test | OK |
| 305-350 | `http_internal_parse_url` | Splits `http://host[:port][/resource]` | F7, F12 |
| 351-417 | `http_internal_connect` | getaddrinfo, socket, set non-blocking, start connect | F8, F16; non-static (Suggestions) |
| 418-456 | `http_internal_create` | Allocates internal+POST body space, 64 KiB receive buffer, sets deadline | F11 (size overflow); otherwise error paths free correctly |
| 457-515 | `http_get` | WSAStartup, parse, connect, build GET header (inline or heap) | F7, F12, F13; header sizing verified safe |
| 516-579 | `http_post` | As GET plus Content-Length and body copy | F7, F11, F12, F13 |
| 580-659 | `http_process`: deadline, connect-wait, send | Timeout check, select-for-writable + SO_ERROR, partial header/body send loops | F2, F3, F4, F9, F14 |
| 660-709 | `http_process`: receive + grow | select-for-readable loop, 4 KiB recv, cap check, doubling growth | F2, F6, F14; cap/terminator arithmetic verified |
| 710-817 | `http_process`: parse response at EOF | Header/status/reason/Content-Type extraction, completion, NUL terminator | F1, F5, F10, F15 |
| 818-835 | `http_release` | Close socket, free header/data/internal, WSACleanup | F12, F13 |
| 836-899 | `#endif`, revision history, licence | Vendored licence text | OK |

## Confirmed bugs

### [F1] Response parser inflates remaining length, searches read past received data — Severity: High; Category: OOB read / untrusted input; Location: 733-793
- Evidence: `status_line = http_internal_find_char( status_line, status_size, ' ' );` … `++status_line; --status_size;` (733-740); `status_line = reason_phrase_end + 1; status_size -= reason_phrase_len + 1;` (778-779) where `reason_phrase_len` was clamped at 774-775.
- Why wrong: Three compounding errors. (1) Advancing past the version token subtracts only 1 from `status_size`, not the offset of the space (8 for `HTTP/1.0`), so every later search is licensed to read ~8 bytes past `data_size`. (2) The reason-phrase step advances `status_line` by the *unclamped* distance (`reason_phrase_end + 1`, itself one short of skipping `\r\n`) but subtracts the *clamped* length (max 1023): a reason phrase of length L>1023 inflates `status_size` by roughly L-1023, arbitrarily large. (3) The Content-Type length fix at 791-793 is correct arithmetic on an already-inflated `status_size`, so it does not restore safety.
- Trigger: Any response; crash needs the over-read to cross the allocation, e.g. response length just under a capacity boundary (capacity starts 64 KiB, doubles; `data_size == data_capacity-1` is reachable), or a multi-KiB reason phrase making the Content-Type search scan far into unmapped heap.
- Runtime effect: Heap OOB read in `http_internal_find`/`find_char`; possible crash (ASan-detectable), and `Content-Type: ` bytes found in heap slack beyond the response can be copied into `content_type` (information disclosure into a field the game may log/display). This negates the stated purpose of the bounded searches (272-274, 712-715).
- Suggested fix: Track one cursor+remaining pair and always subtract the exact pointer delta: `size_t adv = (status_line_new - status_line_old); status_size -= adv;` Keep the unclamped reason length for bookkeeping, clamp only the `memcpy`. Also bound all header searches to `header_size`, not the whole buffer (see F10).

### [F2] `FD_SET` with fd >= FD_SETSIZE corrupts the stack (POSIX) — Severity: High; Category: memory corruption; Location: 603, 666
- Evidence: `FD_SET( internal->socket, &sockets_to_check );` with no range check, in both the connect-wait and receive paths.
- Why wrong: On POSIX `fd_set` is a fixed 1024-bit (FD_SETSIZE) stack object; `FD_SET` with fd >= 1024 writes past it. Nothing in `http_internal_connect` constrains the fd value.
- Trigger: Game process already holding >=1024 open fds (assets, sockets, recorder, IPC…) when a request is made; the new socket gets a high fd and the first `http_process` call smashes the stack frame.
- Runtime effect: Stack corruption/crash, potentially exploitable; intermittent and load-dependent, so it looks like a random crash after long sessions. Windows is unaffected (count-based fd_set, single socket).
- Suggested fix: Replace select with `poll()` (one `struct pollfd`, POLLOUT/POLLIN) on POSIX, or at minimum `if (socket >= FD_SETSIZE) fail`. poll also removes the fd_set/timeout reuse question (S4).

### [F3] `send` without MSG_NOSIGNAL can kill the process with SIGPIPE (POSIX) — Severity: High; Category: crash; Location: 630-631, 645-646
- Evidence: `send( internal->socket, ..., 0 )` — flags 0 on all platforms.
- Why wrong: Writing to a socket whose peer has RST/closed raises SIGPIPE; default disposition terminates the process. Cross-file check found SIGPIPE protection only inside discord_ipc.c for its own socket, no global ignore in src.
- Trigger: Server accepts then immediately resets (or a middlebox kills the connection) before/during header send; first `send` may succeed into the void, the next raises SIGPIPE. Easiest with a large POST body (second send loop), possible for GET on a fast RST.
- Runtime effect: Whole game exits instantly with no error path — e.g. version/server-list fetch against a flaky host kills the client.
- Suggested fix: `send(..., MSG_NOSIGNAL)` where defined; on macOS set `SO_NOSIGPIPE` on the socket in `http_internal_connect` (pattern already used in discord_ipc.c:433-435).

### [F4] Connection refusal is never reported; request hangs PENDING for the full 30 s — Severity: Medium; Category: logic / stuck state; Location: 607-616
- Evidence: `select( ..., NULL, &sockets_to_check, NULL, &timeout )` (607) watches only writefds (exceptfds is NULL), and `if( getsockopt( ..., SO_ERROR, ...) >= 0 && opt == 0 ) internal->connect_pending = 0;` — any other outcome (opt != 0, getsockopt error, select returning -1/0) simply falls through to `if( internal->connect_pending ) return http->status;`.
- Why wrong: On POSIX a refused/failed non-blocking connect makes the socket writable with SO_ERROR = ECONNREFUSED; the code treats that identically to "still connecting" and retries every poll until the deadline. On Windows a failed non-blocking connect is reported in exceptfds, not writefds, so with exceptfds=NULL the zero-timeout select simply returns 0 every poll and SO_ERROR is never even read — same 30 s hang, by a second mechanism.
- Trigger: Server down / port closed / host unreachable — the common failure mode for a version check or server-list fetch.
- Runtime effect: UI sits in "fetching…" for 30 s instead of failing immediately; indistinguishable from a slow server. select errors (EINTR, EBADF) are likewise swallowed into the same 30 s wait.
- Suggested fix: Watch exceptfds as well as writefds (or use poll POLLOUT|POLLERR). If select reports writable/exceptional: `if (getsockopt fails || opt != 0) { status = FAILED; return; }`. If select returns -1 and not EINTR, fail.

### [F5] Completion only on connection close; Content-Length/chunked/keep-alive ignored — Severity: Medium; Category: protocol logic; Location: 669-812 (parse runs only in the `size == 0` branch, 710)
- Evidence: No reference to `Content-Length`, `Transfer-Encoding`, or `Connection` anywhere; body is everything after `\r\n\r\n` up to EOF; `http->status = http->status_code < 300 ? COMPLETED : FAILED;` (805).
- Why wrong: HTTP/1.0 request usually gets close-delimited replies, but servers/proxies may answer `Connection: keep-alive` with Content-Length, or chunked encoding; then the full body arrives yet the request stays PENDING until the 30 s deadline flips it to FAILED and discards the body (`response_data` never set). Chunked bodies, if the server does close, are returned with chunk-size framing embedded, corrupting JSON parsing. Redirects (301/302/307/308, e.g. http→https or trailing-slash) are FAILED with no follow and no Location exposure. Bytes beyond a declared Content-Length are likewise included in the body, and an interim 1xx response (e.g. 100 Continue) followed by the real response is parsed as the final one (100 < 300 at 805), with the second response's headers embedded in the body.
- Trigger: Any CDN/proxy-fronted endpoint, or the plain-HTTP host starting to redirect.
- Runtime effect: Intermittent 30 s stalls then "fetch failed" despite a healthy server; or silently unparseable server-list data.
- Suggested fix: Parse Content-Length and complete when `data_size - header_size >= content_length`; reject or de-chunk `Transfer-Encoding: chunked`; optionally follow up to N redirects or at least surface Location. Minimum viable: Content-Length completion + chunked rejection.

### [F6] Custom allocator support does not compile: bare `memctx` in receive-growth path — Severity: Medium; Category: broken documented feature; Location: 697, 704
- Evidence: `void* new_data = HTTP_MALLOC( memctx, internal->data_capacity );` / `HTTP_FREE( memctx, internal->data );` inside `http_process`, which has no `memctx` variable/parameter (it is `internal->memctx`).
- Why wrong: It compiles only because the default macro `( malloc( size ) )` (238) textually discards the ctx argument. With the documented custom allocator (109-112) the expansion references an undeclared identifier. In-tree build uses default allocator + NULL memctx, so the game build is unaffected; the documented API is broken for any response exceeding 64 KiB (first growth) — actually the compile error occurs regardless of runtime size. Related trap: `<stdlib.h>` is included only inside the default-allocator branch (237) and the Windows branch (213-215) does not include it, yet `atoi` is used at 764, so a Windows custom-allocator build also relies on transitive header leakage for that declaration (POSIX includes stdlib unconditionally at 219).
- Trigger: Define HTTP_MALLOC/HTTP_FREE per docs and include the implementation.
- Runtime effect: Build failure for downstream/custom-allocator users; silent trap if someone later wires a tracking allocator into http.c.
- Suggested fix: `HTTP_MALLOC( internal->memctx, ... )` and `HTTP_FREE( internal->memctx, ... )`; include `<stdlib.h>` unconditionally.

### [F7] URL parsing accepts malformed/injection URLs and rejects or mangles valid ones — Severity: Medium; Category: input validation / request injection; Location: 307-350, 512, 571-572
- Evidence: Address ends only at `:` or `/` (317-319); resource is whatever remains (347) and is interpolated raw: `sprintf( request_header, "GET %s HTTP/1.0\r\nHost: %s%s%s\r\n\r\n", resource, address, ... )`.
- Why wrong / cases: (a) `http://host` (no path) → resource `""` → request line `GET  HTTP/1.0` (double space), many servers 400. (b) `http://host?x=1` → `?x=1` swallowed into address, DNS lookup of `host?x=1` fails. (c) IPv6 literal `http://[::1]/` → address `[`, port `:1]` garbage. (d) Fragments (`#…`) and userinfo (`user@host`) are sent verbatim / break host parsing; query/fragment directly after a port (`http://host:80?x=1`) is swallowed into the port string and resolution fails; an uppercase scheme (`HTTP://…`, valid — schemes are case-insensitive) is rejected at 311. (e) CR/LF or spaces in the resource are copied into the request header unescaped → header/request injection if that part of the URL is server- or user-controlled (in-tree, server-list/co-op URLs are variables, not literals — see Cross-file checks); CR/LF in address/port is likewise unvalidated but in practice fails earlier in getaddrinfo, so the reachable injection vector is the resource. (f) Empty host (`http:///path`, `http://:80/`) and empty/non-numeric port (`http://host:/`) are passed to getaddrinfo instead of being rejected.
- Runtime effect: Requests that should work fail; malformed requests on the wire; potential request smuggling against the target server from crafted URLs.
- Suggested fix: Default resource to `/`; stop address at `/ ? #`; reject control chars/space in URL (or percent-encode resource); validate host non-empty and port all-digits 1-65535; support bracketed IPv6 or explicitly reject `[`.

### [F8] Blocking DNS inside http_get/http_post, and only the first resolved address is tried — Severity: Medium; Category: frame stall / connectivity; Location: 353-417
- Evidence: `getaddrinfo( address, port, &hints, &addri )` (365) called synchronously from `http_get`/`http_post`; only `addri->ai_family/ai_addr` (369, 396) ever used, list freed without iteration.
- Why wrong: The API is sold as non-blocking for game loops (156-158), but name resolution blocks the calling thread for as long as DNS takes (seconds on a dead resolver), and the 30 s deadline is only set afterwards in `http_internal_create` (435), so it does not bound this. Separately, dual-stack hosts whose first result is an unreachable IPv6 (or dead IPv4) address never fall back to the next result.
- Trigger: Slow/absent DNS at menu load; host publishing AAAA without working IPv6 route.
- Runtime effect: Visible frame hitch/freeze on fetch; or total fetch failure on networks where a browser would succeed via the second address.
- Suggested fix: Resolve on a worker thread (as hud.c comments suggest requests already involve threads — verify which side), or cache; iterate addrinfo results, trying each connect (with per-attempt timeout) before giving up.

### [F9] Re-polling a COMPLETED request after the deadline flips it to FAILED — Severity: Low; Category: state machine; Location: 586-595
- Evidence: Only `HTTP_STATUS_FAILED` early-returns (586); COMPLETED falls into the deadline check, which overwrites status with FAILED. Before the deadline it re-enters the recv loop and re-parses on each poll (peer already closed).
- Trigger: Caller keeps the handle and polls again >30 s after creation (in-tree callers release on COMPLETED, so currently latent).
- Runtime effect: A successful result retroactively becomes failure; `response_data` still points at the body, so state is inconsistent.
- Suggested fix: `if( http->status != HTTP_STATUS_PENDING ) return http->status;`

### [F10] Status/header parsing accepts garbage and misses valid variants — Severity: Low; Category: protocol parsing; Location: 720-805
- Evidence: Searches run over the whole buffer, not just headers; `http->status_code = atoi( status_code );` (764); exact-case `http_internal_find( ..., "Content-Type: " )` (782); header end requires `\r\n\r\n` (720).
- Cases: Non-numeric/empty/negative status (`HTTP/1.0 abc OK`, double space, `-5`) → atoi 0/negative → `< 300` → COMPLETED with body. Valid `HTTP/1.0 200\r\n` (no reason phrase) → searches for next space into headers/body, likely FAILED or misparsed. LF-only (`\n\n`) responses FAILED. Lowercase `content-type:` or `Content-Type:text/html` (no space) → empty content_type. If headers lack Content-Type, one inside the body is picked up. Status/reason similarly can be read out of the body for malformed responses.
- Runtime effect: Mostly benign for JSON endpoints that ignore content_type, but malformed/hostile responses are reported as success, and metadata is unreliable.
- Suggested fix: Bound searches to `header_size`; validate status code is exactly 3 digits 100-599; case-insensitive header-name match with optional whitespace; accept reason-phrase absence.

### [F11] POST size overflow/truncation and NULL-data memcpy — Severity: Low; Category: integer overflow; Location: 422, 571-576
- Evidence: `HTTP_MALLOC( memctx, sizeof( http_internal_t ) + request_data_size )` (422) unchecked addition; `Content-Length: %d` with `(int) size` (571-572); `memcpy( internal->request_data, data, size )` (576) with no NULL check.
- Cases: `size` near SIZE_MAX wraps the allocation small, then memcpy overflows it; `size` > 2 GiB truncates Content-Length to negative/wrong while the full body is still sent (server hangs or desyncs); `data == NULL, size > 0` crashes; `data == NULL, size == 0` is UB-adjacent memcpy. No in-tree http_post caller was found, hence Low.
- Suggested fix: Reject `size > some cap` (e.g. 64 MiB) and `!data && size`; print length with `%zu`/PRIuSIZE; check addition overflow.

### [F12] NULL arguments crash instead of failing cleanly — Severity: Low; Category: null deref; Location: 311, 584-586, 822-826
- Evidence: `strncmp( url, "http://", 7 )` (311) with url NULL; `http_process(NULL)` derefs at 586; `http_release(NULL)` derefs at 824/826. Docs say invalid request returns NULL from get/post but do not state process/release tolerate NULL; in-tree callers NULL-check and NULL-out after release (hud.c patterns), so latent.
- Runtime effect: Crash on a plausible caller mistake (releasing a failed request without checking).
- Suggested fix: Guard all three entry points (`if (!url) return NULL; if (!http) return FAILED / return;`).

### [F13] Winsock startup/cleanup imbalance on failure paths — Severity: Low; Category: resource accounting; Location: 461-474, 498-507, 520-533, 557-566, 832-834
- Evidence: `WSAStartup` runs on every get/post; `WSACleanup` runs only in `http_release`. Every early `return NULL` after startup (parse fail, connect fail, alloc fail, header alloc fail) leaks one startup reference.
- Runtime effect: Winsock never fully uninitialises after failed requests; benign in practice (refcount just stays >0) but makes shutdown/re-init semantics wrong and masks real pairing bugs. Balanced only on the success path, including with multiple concurrent requests.
- Suggested fix: WSACleanup on each post-startup failure return, or startup once via a static refcount/once-init.

### [F14] Unbounded work inside a single http_process call — Severity: Low; Category: frame-time jank; Location: 627-656, 669-709
- Evidence: Send loops run until would-block (a fast loopback/LAN peer can absorb a multi-MB POST body in one call); receive loop `while( select(...) == 1 )` drains until would-block/close, up to the 8 MiB cap, with doubling realloc+memcpy, all in one call. Recv chunk is 4 KiB with a select per chunk (~2048 select+recv pairs for 8 MiB).
- Runtime effect: One frame can absorb the entire transfer+copies — a hitch proportional to response size, defeating the poll-per-frame design. Bounded (8 MiB) for receive; unbounded for POST body size.
- Suggested fix: Budget per call (e.g. max 256 KiB or ~1 ms via clock check) and return PENDING; raise recv buffer to 16-64 KiB.

### [F15] Oversized numeric status code overflows `atoi` — Severity: Low; Category: integer overflow / untrusted input; Location: 754-764
- Evidence: Status-code token length is only rejected at `>= sizeof( status_code )` (16), so up to 15 digits reach `http->status_code = atoi( status_code );` (764).
- Why wrong: A 10-15 digit value (e.g. `HTTP/1.0 9999999999 X\r\n\r\n`) exceeds INT_MAX; `atoi` overflow is undefined behaviour (in practice it wraps/clamps, and a wrapped-negative result then satisfies `< 300` at 805 and is reported COMPLETED). Distinct from F10's non-numeric cases: this token is well-formed digits.
- Trigger: Hostile/compromised plain-HTTP server (or MITM) sends a long digit status token; header-end and space delimiters are otherwise valid, so parsing reaches 764.
- Runtime effect: UB in a network parser; practically a bogus status_code and possibly a malformed response reported as success. Sanitizer builds may abort.
- Suggested fix: Validate exactly 3 digits / range 100-599 before conversion (as in F10), or use `strtol` with range checking; do not feed unbounded digit strings to `atoi`.

### [F16] `connect` interrupted by a signal (EINTR) is treated as fatal — Severity: Low; Category: logic / spurious failure; Location: 396-412
- Evidence: The non-blocking-connect error branch accepts only WSAEWOULDBLOCK/WSAEINPROGRESS (399) or EWOULDBLOCK/EINPROGRESS/EAGAIN (406); EINTR/WSAEINTR falls into the close-and-return-INVALID path, even though `http_internal_would_block` (300-302) treats EINTR as retryable for send/recv.
- Why wrong: A signal interrupting `connect` does not mean the connection failed; establishment may be proceeding asynchronously and its outcome is exactly what the existing connect_pending select+SO_ERROR path (597-616) determines. Closing the socket discards a possibly-healthy connection.
- Trigger: Process receives a handled signal (e.g. SIGCHLD/SIGWINCH without SA_RESTART) at the moment http_get/http_post connects.
- Runtime effect: Spurious NULL return ("invalid request") for a reachable server; intermittent and timing-dependent.
- Suggested fix: Treat EINTR (and WSAEINTR) like EINPROGRESS: keep the socket and let connect_pending/SO_ERROR decide (subject to F4's fix so a real failure is reported promptly).

## Suspected issues / needs runtime test

### [S1] WSAStartup(MAKEWORD(1,0)) vs Winsock2 APIs — Severity: Low (suspected); Location: 463, 522
- `getaddrinfo`/`freeaddrinfo` are Winsock2; requesting version 1.0 may still work because ws2_32 is linked, but this is outside the documented contract. Test: on Windows, run a GET against a local server with a fresh process and check getaddrinfo success; fix pre-emptively to MAKEWORD(2,2) regardless (zero downside).

### [S2] `u_long` on POSIX — Severity: Low (suspected); Location: 377
- `u_long nonblocking` is declared on POSIX too (only used in the _WIN32 branch at 379), relying on sys/types.h providing it (true on glibc/macOS, not guaranteed everywhere). The `AI_PASSIVE` hint at 359 was checked and dropped as an issue: with a non-NULL node it is ignored. Test: build on target platforms; fix by moving the declaration into the _WIN32 branch (and optionally clearing ai_flags for clarity).

### [S3] Deadline uses wall-clock `time()` at 1 s granularity — Severity: Low (suspected); Location: 435, 591
- NTP correction or user clock change can instantly fail a healthy request or extend a dead one; `> deadline` makes the effective timeout 30-31 s. Test: set system clock forward mid-request. Fix: monotonic clock (clock_gettime(CLOCK_MONOTONIC)/QueryPerformanceCounter) if precision matters.

### [S4] fd_set/timeval reuse across select iterations — Severity: Low (suspected); Location: 662-669
- The receive loop builds `sockets_to_check`/`timeout` once; POSIX select may modify both. In practice the ready fd stays set and a zero timeout stays zero on Linux/macOS/Windows, so it works, but it relies on that. Test: none needed if F2's poll() rewrite lands; otherwise re-FD_ZERO/FD_SET and reset timeout each iteration.

## Gameplay / physics / feel risks
No physics/collision code. Feel risks are the network ones already filed: menu/UI stalls from blocking DNS (F8), 30 s "fetching" hangs on refused/dead servers (F4, F5), single-frame transfer hitches (F14), and a hard process exit if the server resets mid-send (F3). Plain HTTP (documented, 53-96) means server-list/version/co-op responses are MITM-modifiable; combined with F1/F10 the parser should be treated as handling fully hostile input.

## Suggestions (not bugs)
1. Make `http_internal_connect` static (353) — currently an exported symbol that can collide at link time; zero-risk.
2. Add `extern "C"` guards around declarations for C/C++ mixed builds; rename include guard `http_hpp` (14) to something file-specific to avoid colliding with a real http.hpp.
3. Replace `sprintf` header building with `snprintf` + length assert. Current sizing is verified safe (64-byte slack vs 27 fixed bytes GET / 57 POST incl. 11-digit length and NUL), but snprintf makes it self-evidently safe under future edits.
4. Close the socket and set a human-readable `reason_phrase` on terminal failure (timeout/oversize/refused) instead of leaving status_code 0 and the socket open until release; callers currently cannot distinguish failure causes.
5. On oversize (685-689) and malformed responses, still expose status_code/partial data or a distinct error so UI can say "response too large" vs "no connection".
6. Remove unused `address[256]` field (252) and the repeated unconditional `_CRT_*` defines (17-18, 200-201, 235-236) that warn if the including TU defined them first.
7. Guard the half-custom allocator case: `#if defined(HTTP_MALLOC) != defined(HTTP_FREE)` → `#error`, instead of a confusing undefined-macro compile error at first use.
8. Type the caps as size_t (`(8u*1024u*1024u)`) and sanity-check user overrides, since comparisons at 685/695 mix int macro with size_t; a negative or tiny override silently breaks growth/terminator logic. Note the 8 MiB cap at 685 bounds the whole response including headers, not the body its name (`HTTP_MAX_BODY_SIZE`) promises — rename or account for header_size.
9. Document that `response_data`/`reason_phrase`/`content_type` die at `http_release`, that one handle is not thread-safe, and that polling must stop at terminal status (until F9 is fixed).
10. After the request finishes sending, `http_process` returns PENDING (657-658) instead of falling through to the receive check, adding up to one poll/frame of latency to every request; fall through (within F14's per-call budget). The documented example loop (71-77) also busy-spins with no sleep/yield — show a wait.

## Cross-file checks
- Grep of src (excluding http.h) for http_get/http_post/http_process/http_release/HTTP_IMPLEMENTATION/HTTP_MALLOC/HTTP_FREE/HTTP_MAX_BODY/HTTP_TIMEOUT/SIGPIPE/MSG_NOSIGNAL: 21 hits.
- http.c:21,29 — defines HTTP_IMPLEMENTATION and includes http.h; no custom allocator macros (so F6 is latent, default malloc discards ctx).
- hud.c:73 include; 6211-6222, 6489-6563, 7398-7419, 7805-7890 — GET-only callers (server list URL variable, `http://butter.penguins.win/api/version[32]/` literals, co-op URL variable), NULL-checked, released and NULLed on terminal status (mitigates F9/F12 in-tree). No http_post caller found (F11 latent).
- discord_ipc.c:433-435,587-590 — SIGPIPE protection exists only for the Discord IPC socket; no global SIGPIPE ignore found in src (supports F3).
- Arithmetic check: GET fixed header bytes+NUL = 27, POST = 57 with 11-digit length; both < 64-byte slack at 489/548, so header sprintf cannot overflow its inline/heap buffer. `HTTP/1.0` first space at offset 8, confirming F1's minimum over-read.

## Coverage statement
Read all 899 lines in one numbered pass. Verified by arithmetic: header-buffer sizing, receive-cap + NUL-terminator capacity invariant (growth ensures capacity >= data_size+1; cap check at 685 bounds data_size <= 8 MiB). Could not verify: Windows runtime behaviour (S1, F13 impact), resolver behaviour for AI_PASSIVE/empty host/empty port on each target platform (F7f, S2), whether hud.c calls http_get from a worker thread (affects F8 severity in-game), and actual fd counts in long sessions (F2 trigger likelihood). No other files were read beyond the grep context lines listed above.

## Verification pass 1
- Source lines re-read: 899; findings checked: 18 (F1-F14, S1-S4) plus coverage table and suggestions; corrections: (1) F4 extended with the Windows exceptfds mechanism and fix (failed non-blocking connect is not reported via writefds there); (2) F5 extended with bytes-beyond-Content-Length and interim-1xx parsing; (3) F6 extended with the Windows custom-allocator `<stdlib.h>`/`atoi` declaration trap; (4) F7 corrected/refined (IPv6 port text, query-after-port and uppercase-scheme cases, reachable injection vector is the resource not address/port); (5) header count and coverage rows updated for F15/F16, Suggestions 8/10 clarified/extended; false positives removed/downgraded: S2's AI_PASSIVE half removed (ignored with non-NULL node; u_long half kept as suspected), no confirmed finding removed or severity-changed; missed findings added: F15 (atoi overflow on 10-15 digit status code), F16 (connect EINTR treated as fatal); coverage fixes: none needed to ranges (table already tiles 1-899 contiguously), only finding-ID cells for F15/F16; remaining unverified: Windows/Winsock runtime behaviour (S1, F4 exceptfds, F13 impact), resolver behaviour for empty host/port per platform, whether hud.c http_get callers run on the main thread (F8 in-game severity), fd counts in long sessions (F2 trigger likelihood), signal-handler setup in-tree (F16 trigger likelihood).
