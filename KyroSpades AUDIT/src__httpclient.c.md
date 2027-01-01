# Audit: src/httpclient.c
- Lines/bytes: 1706 lines, 58663 bytes. Role: blocking HTTP/HTTPS GET client (mbedTLS, redirects, Content-Length/chunked, memory or file sink, optional SHA-256/progress/abort) used for updater/news/map-search style fetches on worker threads. It is unusually hardened (downgrade-redirect refusal, strict Content-Length, header/body caps, abort slices), but a remotely triggerable use-after-free in header parsing and several stall/resource paths remain.
- Overall risk verdict: **High** — do not trust arbitrary servers until F1 is fixed; plain-HTTP keep-alive and large-chunk handling are also materially broken.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-18 | License | GPL header | OK |
| 19-56 | Includes, socket abstraction | Win32/POSIX socket types, errno, close | F5, S1, S4 |
| 57-77 | mbedTLS includes, limits | Timeouts, caps, chunk/buffer sizes, abort slice | F3, F6 |
| 78-200 | Built-in CA PEM | Five embedded roots for GitHub/news endpoints | S7 |
| 201-232 | set_error, options/response init/free | Error formatting, defaults, body ownership | F19, F21 |
| 233-318 | URL type/free/parse | Scheme/host/port/path split | F12, F13 |
| 319-413 | is_secure, redirect policy, resolve_url | No https→http downgrade; relative resolution | F12, F13 |
| 414-435 | net_start/stop | WSAStartup/Cleanup on Windows | S4 |
| 436-574 | httpclient_connect | DNS, nonblocking connect loop, socket timeouts | F5, F7, F9, F14, F15, S5 |
| 575-605 | TLS type, tls_error, ca_count | Context bundle, error text, root count | OK |
| 606-648 | load_ca | Built-in + system/Android trust store | S7 |
| 649-737 | tls_start | Seed DRBG, verify-required config, SNI, handshake loop | F7, F20, S3, S5 |
| 738-798 | tls_stop/send/recv | close_notify/free; BIO send/recv with slice wait | F4, F6, S1 |
| 799-873 | conn type/init/deadline/abort/wait_readable | Buffered conn, idle deadline, select slice | F5, F6, F7, F15 |
| 874-986 | conn_read/fill/write | Buffered/TLS/plain read, fill, write | F2, F4, F6 |
| 987-1046 | Body sink | File/memory write, SHA update, progress | F3 |
| 1047-1064 | str_ieq | ASCII case-insensitive compare | OK |
| 1065-1130 | read_line | Growable capped line reader over conn buffer | F1 context |
| 1131-1254 | Headers type/free/read_headers | Status + Content-Type/Length, TE, Location | F1, F8, F16, F17, F18 |
| 1255-1275 | read_exact | Exact-length read loop | OK given conn_read |
| 1276-1346 | read_chunked | Chunk sizes/extensions, data, terminator, trailers | F3, F6, F22 |
| 1347-1405 | read_body | Chunked / Content-Length / until-close dispatch | F3, F6, F17, S2, S3 |
| 1406-1411 | is_redirect | 301/302/303/307/308 | OK |
| 1412-1578 | httpclient_run | Defaults, redirect loop, request build, final headers/url | F9, F12, F17-F19 |
| 1579-1600 | sink init/sha start/finish | SHA-256 lifecycle, hex digest | F21 note |
| 1601-1640 | httpclient_get | Memory response wrapper | F3, F9, F21 |
| 1641-1706 | httpclient_download | `.part` temp file, fclose, remove+rename | F10, F11 |

## Confirmed bugs

### [F1] Header line without colon leaves dangling `line` → use-after-free — Severity: Critical; Category: memory/UAF, untrusted input; Location: 1198-1202, 1180-1186, 1067-1075
Evidence: `if(!colon) { free(line); continue; }` — unlike 1177-1178 and 1244-1245 it does not set `line = NULL`. Next iteration calls `httpclient_read_line(conn, &line, ...)` whose allocation test is only `if(!*buffer)`, so it reuses the freed pointer: `memcpy(*buffer + *length, start, take)` / `realloc(*buffer, ...)`.
Why wrong: freed heap chunk is written/reallocated; allocator may have reused it (e.g. for `Location`).
Trigger: any server sends e.g. `HTTP/1.1 200 OK\r\nJunkLine\r\nContent-Length: 0\r\n\r\n`.
Effect: heap corruption/crash, potentially exploitable, from a compromised/MITM-plaintext or malicious endpoint; updater/news worker dies.
Suggested fix: `free(line); line = NULL; continue;` (also reset `line_capacity = 0` for clarity, though read_line resets it when buffer is NULL).

### [F2] Plain-HTTP `conn_read` waits to fill the whole buffer, then discards partial data on timeout — Severity: High; Category: logic/stall; Location: 915-940, 947-962
Evidence: plain path `while(received < (int) len) { if(wait==0){ ... if(timed_out) return -1; continue; } recv... }`. `httpclient_conn_fill` asks for 16384 bytes, despite its comment (943-946) saying waiting to fill completely would stall.
Why wrong: a complete small response on a kept-alive connection (server ignores `Connection: close`) is never returned to the header parser; after the idle timeout it returns -1 and throws away `received` bytes. Same for a final <16KiB segment followed by a pause, and until-close reads wanting 32KiB.
Trigger: `http://` server returns 500-byte headers+body with correct Content-Length but keeps socket open.
Effect: plain fetches hang for io_timeout (default 30s) then fail as if connection died; HTTPS unaffected because `mbedtls_ssl_read` returns available plaintext.
Suggested fix: plain `conn_read` should do one `recv` after readability (return whatever arrived, like TLS path); let `read_exact` loop for exact counts. If `received>0` and slice times out, return `received`.

### [F3] Chunked body allocates the whole chunk (up to 512MiB); memory body cap is 512MiB — Severity: High; Category: resource exhaustion; Location: 70, 1308-1321, 1013-1032, 1602-1636
Evidence: `if(sink->total + size > HTTPCLIENT_MAX_BODY_SIZE) ...; chunk = malloc((size_t) size); read_exact(chunk,size); sink_write(chunk,size);`
Why wrong: defeats the header's streaming-to-file promise; one 400MiB chunk forces a 400MiB allocation even for `httpclient_download`. For `httpclient_get`, sink capacity doubling can reach ~1GiB for a 512MiB body, plus the chunk copy, before any caller size check.
Trigger: server/CDN sends one huge chunk, or a JSON endpoint returns hundreds of MiB.
Effect: OOM kill / swap thrash, especially Android/low-RAM; download that should stream fails.
Suggested fix: stream each chunk in ≤32KiB sub-reads into sink; add `opts->max_body_size` (small default for `get`) enforced in sink.

### [F4] TLS write loop has no abort/deadline and spins forever on WANT_* / zero — Severity: Medium; Category: hang; Location: 964-985, 753-768
Evidence: `n = mbedtls_ssl_write(...); if(WANT_READ||WANT_WRITE) continue;` with no `should_abort`/deadline check; `written += (size_t)n` also loops forever if `n==0` (plain `send` returning 0 likewise; `httpclient_tls_send` similarly if `send` returns 0).
Why wrong: socket send timeout only bounds one `send`; `tls_send` maps would-block to `WANT_WRITE`, then conn_write retries indefinitely.
Trigger: large request (long signed redirect path/User-Agent) to a peer that stops reading / stalls TCP window.
Effect: worker thread never returns, shutdown-abort ignored.
Suggested fix: deadline+abort check in write loop, wait-for-writable slice on WANT_WRITE, treat `n==0` as error.

### [F5] `FD_SET` with unchecked POSIX fd ≥ FD_SETSIZE — Severity: Medium; Category: memory/portability; Location: 502-512, 860-872
Evidence: `FD_SET(sock, &write_set); select(sock+1,...)` and `FD_SET(fd,&read_set)` with no `fd < FD_SETSIZE` check.
Why wrong: on POSIX `FD_SET` writes past the `fd_set` bit array for fd≥1024 (typical), UB/stack corruption.
Trigger: game process already holds ≥1024 fds (assets, sockets, files) when a fetch starts.
Effect: crash/corruption unrelated-looking to networking.
Suggested fix: use `poll()` on POSIX (and WSA equivalents), or reject fd≥FD_SETSIZE.

### [F6] No total transfer deadline; slowloris/trickle holds worker indefinitely — Severity: Medium; Category: DoS/stall; Location: 810-817, 910, 938, 1277-1345, 1379-1404
Evidence: deadline is idle-only and refreshed on every piece (`conn->deadline = time(NULL)+timeout/1000`); trailer loop 1332-1344 has no byte/line cap; tiny (1-byte) chunks each malloc+progress-callback with only the 512MiB total cap.
Why wrong: 1 byte per 29s (TLS), endless trailers, or millions of tiny chunks keep transfer alive for hours/days under all caps. Plain/TLS BIO trickle also delays abort checks because abort is only consulted on slice-timeout/buffer-empty (917-926, 773-797), not while bytes keep arriving to fill a record/buffer.
Trigger: malicious/slow server; callers without `should_abort` (hud/mapsearch, see Cross-file) have no escape except process exit.
Effect: updater/news/map worker permanently occupied; progress appears frozen.
Suggested fix: overall deadline in options (monotonic), trailer total cap, minimum-progress rate, abort check per recv/BIO iteration.

### [F7] Deadlines truncate to whole seconds and use wall clock — Severity: Medium; Category: timing; Location: 498, 701, 841, 910, 938, 845-846
Evidence: `deadline = time(NULL) + timeout_ms/1000;` everywhere; `timed_out` is `time(NULL) >= deadline`.
Why wrong: 1999ms becomes “floor(now)+1”, expiring after as little as ~250ms (one slice) depending on phase; 500ms becomes deadline=now, expiring at first slice check. Conversely connect slice overshoots sub-250ms timeouts. Wall-clock steps forward/backward prematurely kill or extend transfers.
Trigger: caller sets 500/1500/1999ms timeouts; NTP/manual clock change mid-download.
Effect: flaky failures on slow links; hud's 5s/10s can effectively be ~4-5s/9-10s.
Suggested fix: monotonic ms clock (`clock_gettime(CLOCK_MONOTONIC)`/QPC) and ms deadlines.

### [F8] `Transfer-Encoding` value matched case-sensitively — Severity: Medium; Category: protocol; Location: 1234-1237
Evidence: `if(strstr(value, "chunked")) headers->chunked = 1;`
Why wrong: HTTP tokens are case-insensitive; `Transfer-Encoding: Chunked` sets `have_transfer_encoding` but not `chunked`. With no Content-Length, body is read until-close including chunk framing; with CL it is rejected as ambiguous (1249).
Trigger: server/proxy emits `Chunked`/`CHUNKED`.
Effect: corrupt body (JSON parse fail, archive SHA mismatch) or spurious failure.
Suggested fix: case-insensitive token scan splitting on commas; reject unknown encodings explicitly.

### [F9] `err` is never cleared; connect failure reads possibly-uninitialized `err[0]` — Severity: Medium; Category: uninitialized/API contract; Location: 570-572, 1415-1432, 1602-1615
Evidence: `if(sock==INVALID && err && !err[0]) set_error("cannot connect...")`; neither `httpclient_run` nor wrappers initialize `err[0]=0` on entry.
Why wrong: all-addresses-refused path sets no error inside loop, so it consults caller's buffer. Same class at 1319-1323: chunked `httpclient_sink_write` failure returns -1 with no `httpclient_set_error` (unlike CL/until-close paths at 1367-1370/1399-1402), leaving stale/uninitialized `err`. Cross-file caller `mapsearch.c:58` declares `char err[256];` uninitialized.
Trigger: connection refused + uninitialized/non-empty err buffer.
Effect: missing error message; caller logs garbage/unterminated string (OOB read in `%s` logging).
Suggested fix: at entry of get/download/run, `if(err&&err_size) err[0]=0;` and always set connect error (track local `cancelled` flag instead).

### [F10] Download deletes existing destination before rename — Severity: Medium; Category: data loss/atomicity; Location: 1692-1699
Evidence: `remove(dest_path); if(rename(temp_path,dest_path)!=0){ ... remove(temp_path); return -1; }`
Why wrong: if rename then fails (permissions/AV lock on Windows; cross-device cannot occur because the temp is `dest_path`+".part" in the same directory), the previously good file is already gone; there is also a window where dest does not exist for concurrent readers. POSIX rename replaces atomically without remove; Windows needs `MoveFileEx(MOVEFILE_REPLACE_EXISTING)`.
Trigger: rename failure after successful download, or crash between remove and rename.
Effect: working news/updater file destroyed by a failed update — opposite of the `.part` design goal. No fsync before rename either, so power loss can leave renamed-but-incomplete file.
Suggested fix: platform replace-rename without pre-remove; `fflush`+fsync temp (and dir where supported) before rename.

### [F11] Predictable shared `.part` temp path follows symlinks / races concurrent downloads — Severity: Medium; Category: security/race; Location: 1652-1665
Evidence: `snprintf(temp_path,...,"%s.part",dest_path); fopen(temp_path,"wb")`.
Why wrong: pre-planted symlink at `dest.part` is followed and its target truncated/written; two concurrent downloads to same dest share/interleave one `.part`, and one failure `remove()`s the other's temp.
Trigger: writable download dir (e.g. `Banner/`) with planted symlink, or duplicate fetch threads.
Effect: overwrite of another user-writable file; corrupt/missing downloads.
Suggested fix: unique temp via `mkstemp`/`O_CREAT|O_EXCL` (Windows `CreateFile` with random name), in dest directory, no-follow.

### [F12] Request-target/User-Agent not validated: space/CR injection from redirect Location — Severity: Medium; Category: injection/protocol; Location: 248-318, 1492-1509
Evidence: path is copied verbatim into `"GET %s HTTP/1.1\r\n...User-Agent: %s\r\n"`; header values can contain spaces and embedded `\r` (only `\n` terminates a line, trailing `\r` stripped at 1112).
Why wrong: `Location: https://valid/x\rInjected: y` or a path with spaces produces a malformed/smuggled request line on the redirected host. Host/port likewise accept spaces/controls (usually then DNS-fails), port accepts service names (`https://h:http/`) and junk up to 7 chars passed to getaddrinfo.
Trigger: malicious/compromised redirector; caller-supplied URL/User-Agent with CRLF.
Effect: request smuggling to target, 400s, header injection.
Suggested fix: reject bytes ≤0x20/0x7f in URL/host/port/User-Agent; validate port numeric 1-65535; percent-encode or reject spaces in path.

### [F13] URL grammar gaps: IPv6, userinfo, fragment, scheme case, relative-resolution with query — Severity: Low; Category: correctness; Location: 252-316, 338-412
Evidence: host scan stops at first `:` so `[::1]` parses host=`[`, port=`:1]`; `user@host` becomes host; `https://h#frag` yields path=`#frag` (`GET #frag ...`) and fragments are sent to server generally; `HTTPS://` rejected/treated as relative path in redirects; resolve_url relative path uses `strrchr(path_start,'/')` including slashes inside query/fragment, and query-only resolution breaks when base has no `/` but has `?`.
Trigger: IPv6-literal endpoints, fragment-bearing redirects, `https://h/a/b?x=/y` + relative `c`.
Effect: valid URLs fail or fetch wrong resource; fragment leakage to server/logs.
Suggested fix: proper authority parsing (brackets, userinfo reject), strip fragment, case-insensitive scheme, RFC3986 merge/dot-segment removal.

### [F14] DNS unbounded and each address gets a full connect timeout — Severity: Medium; Category: stall; Location: 448-461, 464-535
Evidence: blocking `getaddrinfo` with abort only checked before/after; deadline recomputed per `addrinfo` at 498 inside loop.
Why wrong: resolver hang (dead DNS, captive portal) ignores connect_timeout and abort for potentially minutes; N addresses × 15s multiplies connect budget. No happy-eyeballs, so broken IPv6 first entry stalls before IPv4.
Trigger: flaky DNS / dual-stack host with dead first family.
Effect: worker stuck far beyond advertised timeouts; shutdown delayed.
Suggested fix: document/enforce overall connect deadline across addresses; consider async resolver or racing families; at minimum share one deadline.

### [F15] select errors treated as slice timeout (busy-spin); socket setup errors ignored — Severity: Low; Category: robustness/perf; Location: 476-482, 509-525, 549-566, 860-872
Evidence: connect loop only distinguishes `ready==1`; `wait_readable` returns 0 for timeout and error alike; `ioctlsocket`/`fcntl`/`setsockopt` results unchecked (POSIX `flags` can be -1 from failed F_GETFL, then `flags & ~O_NONBLOCK` sets many bits at 556-557).
Why wrong: persistent select error (EBADF/EINVAL) returns instantly and loops until deadline/abort — CPU spin for up to io_timeout; failed timeout setsockopt silently removes send bound (compounds F4).
Trigger: fd closed under it, signal/error storms, exotic platform failures.
Effect: CPU burn, hangs that timeouts were meant to prevent.
Suggested fix: distinguish `ready<0` (retry only EINTR), check fcntl/ioctl/setsockopt and fail connect on error.

### [F16] Status line parsed with `atoi` — overflow UB, any protocol accepted — Severity: Low; Category: untrusted input; Location: 1169-1176
Evidence: `space=strchr(line,' '); status_code=atoi(space+1);` with no `HTTP/` check or range validation.
Why wrong: `HTTP/1.1 99999999999999999999` is atoi overflow UB; `XYZ 200` and `HTTP/1.1 200abc` accepted.
Trigger: malicious/broken server status line.
Effect: UB/wrapped status, possibly treating error as success branch input.
Suggested fix: `strtol` with endptr/errno and 100-599 range; validate `HTTP/` prefix. (Also sanitize status line before embedding in `err` at 1172 — CR/escape log injection, and signed URLs in parse errors at 259/268/281 can leak tokens into logs.)

### [F17] 1xx responses treated as final; 204 can wait for body — Severity: Low; Category: protocol; Location: 1523-1560, 1348-1405
Evidence: redirect check, then `if(status<200||status>=300) error`; 2xx always goes to `read_body`.
Why wrong: `103 Early Hints`/`100 Continue` header blocks must be skipped and the real response read; `204 No Content` without CL falls into until-close body read.
Trigger: CDN sending 103 (increasingly common), 204 keep-alive endpoint.
Effect: spurious “HTTP 103” failure, or stall until close/timeout.
Suggested fix: loop `read_headers` while 100-199 (except 101); skip body for 204/304-style statuses.

### [F18] Redirect rejected for irrelevant body-framing headers — Severity: Low; Category: interop; Location: 1248-1252, 1520-1523
Evidence: `read_headers` fails on bad CL or CL+TE before `run` ever sees the 3xx/Location.
Why wrong: redirect/error bodies are discarded with connection close, so framing ambiguity is harmless there; some CDNs send both headers on 302.
Trigger: 302 with `Content-Length` + `Transfer-Encoding: chunked`.
Effect: update/news fetch fails instead of following redirect.
Suggested fix: return headers+framing-error flag; enforce framing only when body will be read (2xx).

### [F19] Explicit zero options cannot disable redirects/timeouts — Severity: Low; Category: API semantics; Location: 1424-1431
Evidence: `if(max_redirects<=0) max_redirects=5;` and same for both timeouts.
Why wrong: header documents `max_redirects` as “how many redirects to follow”, but 0 (follow none) is impossible; likewise no “no timeout” sentinel. Zero-initialized opts getting defaults is convenient, but conflates unset with explicit.
Trigger: caller wanting to inspect 302 itself / pin to first host.
Effect: unexpected redirect following (SSRF surface) or timeouts.
Suggested fix: only default when opts is NULL / use -1 sentinel, or add flags; document current behaviour in header if intended.

### [F20] DRBG personalization length reads past string literal — Severity: Low; Category: OOB read/UB; Location: 666
Evidence: `mbedtls_ctr_drbg_seed(..., (const unsigned char*)"kyrospades", 12)` — literal is 10 chars + NUL = 11 bytes.
Why wrong: reads 1 byte beyond the literal array; UB, feeds adjacent rodata into seed personalization (not secret, but still).
Trigger: every TLS connection.
Effect: sanitizer failure; theoretically crash if literal ends a page.
Suggested fix: length `sizeof("kyrospades")-1` (10).

### [F21] Empty-body OOM still returns success with NULL body; SHA context not freed on failure — Severity: Low; Category: API/memory hygiene; Location: 1629-1638, 1616-1622, 1676-1690
Evidence: `res->body=malloc(1); if(res->body) res->body[0]=0;` then `return 0` regardless. On transfer failure neither wrapper calls `mbedtls_sha256_free` (finish only on success); download also leaves computed `sha256` populated when fclose/rename later fails (1677 vs 1681-1698), unlike get which clears it.
Why wrong: violates “empty body still gets a valid buffer” guarantee; callers dereferencing `body` on success crash under OOM. SHA context is stack state (no heap in typical mbedTLS), so this is hygiene/API inconsistency, not a heap leak.
Trigger: OOM on empty 200; rename failure after hashed download.
Effect: NULL deref risk; stale digest trusted by caller checking only `sha256[0]`.
Suggested fix: fail get if malloc(1) fails; always `sha_free` on exit paths; clear sha256 on any download failure.

### [F22] Chunk-size/terminator framing not validated — truncated body can succeed — Severity: Low; Category: protocol/untrusted input; Location: 1294-1306, 1325-1328
Evidence: `size=strtoull(line,&end,16); malformed=(end==line);` — no `errno` check and no check that `*end` is NUL/`;extension`; terminator bytes at 1326-1328 are read into `terminator[2]` but never compared to CRLF.
Why wrong: `0x5` parses as size 0 (end at `x`), so it is taken as the final chunk; the real chunk data/`0` lines are then consumed as trailers until the empty line and the transfer returns success with a truncated/empty body. `5junk` (junk not hex/`;`) and a non-CRLF terminator are likewise accepted, desynchronising framing instead of failing it. (`-1` wraps via strtoull but is then caught by the size cap.)
Trigger: chunked response `0x5\r\nhello\r\n0\r\n\r\n`, or chunk data followed by `XX` instead of CRLF.
Effect: silently truncated body reported as complete (empty JSON/archive; SHA is of the truncated bytes, so only a caller-side expected digest catches it).
Suggested fix: require `errno==0`, a hex digit, and `*end=='\0' || *end==';'` (validate extension to end-of-line); verify terminator is exactly `\r\n`.

## Suspected issues / needs runtime test

### [S1] SIGPIPE may kill process on send to closed peer — Severity: Medium (suspected); Category: crash/portability; Location: 757, 975, 742-743
Evidence: POSIX `send(...,0)` everywhere, no `MSG_NOSIGNAL`, no signal handling in file; `tls_stop` close_notify sends to possibly-dead peer.
Why suspected: verified no `SIGPIPE`/`MSG_NOSIGNAL` handling in `src/httpclient.c` and no `signal(SIGPIPE,SIG_IGN)` in any `src/*.c|h` (only `discord_ipc.c` per-socket `SO_NOSIGPIPE`/`MSG_NOSIGNAL`); disposition could still be set by SDL/a library, so runtime-dependent.
Test: check SDL/library init disposition; runtime: server RSTs then client sends request/close_notify under default disposition.
Fix if confirmed: `MSG_NOSIGNAL` where available + ignore SIGPIPE at startup.

### [S2] 32-bit Content-Length truncation — Severity: Medium (suspected, platform-dependent); Category: overflow; Location: 1352-1357, 1558
Evidence: `size_t remaining=(size_t)headers->content_length; if(remaining>MAX)` — cap checked after cast.
Why suspected: on 32-bit size_t, CL=4294967301 truncates to 5, passes cap, reads 5 bytes and reports success with truncated body. Chunked path checks in 64-bit before cast, so it is safe except near-2^64 wrap to malloc failure.
Test: build/run 32-bit (Win32/armeabi) against CL=2^32+5 response.
Fix: compare `content_length > (long long)MAX` before casting; same for `sink->expected`.

### [S3] TLS until-close truncation and IP-literal verification unclear — Severity: Low (suspected); Category: TLS semantics; Location: 892-912, 693, 1376-1404
Evidence: `MBEDTLS_ERR_SSL_CONN_EOF` returns 0 (clean EOF) for until-close bodies; BIO recv returns 0 on plain TCP EOF at 793-794.
Why suspected: depending on mbedTLS version, TCP close without close_notify may surface as CONN_EOF, accepting truncated no-CL bodies as complete. Also `mbedtls_ssl_set_hostname` with IP literal: iPAddress SAN verification/SNI behaviour is version-dependent (and F13 breaks IPv6 anyway).
Test: TLS server sends partial no-CL body then closes TCP without close_notify; IP-SAN cert test.
Fix: require CL/chunked for TLS success, or track close_notify receipt.

### [S4] WSAStartup/Cleanup per redirect vs concurrent users; stack frame size — Severity: Low (suspected); Category: concurrency/portability; Location: 417-435, 1443-1483, 1358/1378
Evidence: every redirect iteration start/stops Winsock; `run` frame holds 16KiB conn buffer + TLS contexts, nested `read_body` adds 32KiB stack buffer.
Why suspected: balanced refcounts make concurrent httpclient calls safe, but if other subsystems assume Winsock stays up without their own WSAStartup, cleanup-to-zero races them. ~50KiB+ stack may matter on small worker-thread stacks (Android/Windows defaults usually OK).
Test: concurrent downloads + game socket use on Windows; measure stack high-water on smallest thread.
Fix: once-init Winsock; heap-allocate conn/body buffers if stack is tight.

### [S5] getaddrinfo error+abort freeaddrinfo; mbedTLS timeout config is a no-op — Severity: Low (suspected); Category: portability; Location: 449-461, 684, 699, 726
Evidence: abort check (with `freeaddrinfo(results)`) runs before `error!=0` check; `mbedtls_ssl_conf_read_timeout` set but `mbedtls_ssl_set_bio(...,NULL)` passes no recv_timeout callback.
Why suspected: POSIX leaves `results` undefined on getaddrinfo failure (initialized NULL here, most libcs leave it, but not guaranteed). Read-timeout config only affects `mbedtls_net_recv_timeout`, so comments at 681-726 overstate; actual slicing is in `tls_recv`, so function is mostly unaffected. Deprecated `mbedtls_sha256_starts` return ignored (1587) may warn/fail on newer mbedTLS.
Test: abort during failing DNS under ASan/valgrind; build against target mbedTLS version with -Werror.
Fix: check `error` first; drop or correctly wire read-timeout; check sha256 return values.

### [S6] Redirect SSRF to private network; Content-Encoding ignored — Severity: Low (suspected, deployment-dependent); Category: security/interop; Location: 1523-1542, 1498-1509
Evidence: only downgrade is refused; redirects to localhost/LAN (http from http, https with valid cert) are followed; no `Accept-Encoding: identity`, and `Content-Encoding` header is not parsed.
Why suspected: initial URLs are first-party (GitHub/news), so exploit needs compromised redirector or server-controlled base URL. A CDN sending gzip despite no Accept-Encoding yields compressed “body”.
Test: redirect chain to 127.0.0.1 service; gzip-encoded 200 response.
Fix: optional private-IP blocklist for updater; send `Accept-Encoding: identity` and reject non-identity encoding.

### [S7] Trust-store availability: per-connection reparse, first-bundle break, no Windows store — Severity: Low (suspected); Category: availability/perf; Location: 607-648, 662
Evidence: built-in + system bundle parsed on every connection/redirect; bundle loop breaks on first `parse_file>=0` even if that file yielded few/no roots; Windows/Android rely on 5 embedded roots (Android also parse_path, return ignored).
Why suspected: GitHub CA rotation beyond embedded roots breaks Windows/Android updating (the very path needed to fix it); parsing a full system bundle (100+ certs) per redirect adds latency/CPU and delays abort.
Test: time tls_start on each platform; simulate bundle file present-but-empty before a good one.
Fix: cache parsed CA chain process-wide (thread-safe once-init); load Windows system store; continue bundle search until ca_count grows.

## Gameplay / physics / feel risks
N/A for physics/rendering — no dt, collision, or GL state. Feel/UX risks are worker-thread stalls and update reliability: F2/F4/F6/F7/F14 freeze progress or delay shutdown-abort; F10 can delete a known-good news/archive file; F1 crashes the process from server input. Progress `expected` is 0 for chunked/unknown length (1558), so UI must handle indeterminate totals.

## Suggestions (not bugs)
1. Cache parsed CA chain + use ALPN `http/1.1` — benefit: faster redirects, avoids S7 latency; risk: thread-safe once-init complexity. Effort: medium.
2. Replace select with poll/WSAPoll — benefit: removes F5 class and error ambiguity; risk: platform ifdefs. Effort: low-medium.
3. Structured error codes alongside `err` text (cancelled/timeout/http-status distinct) — benefit: UI can retry 429/5xx, show cancellations silently; risk: API change. Effort: medium.
4. Redact signed query strings from error/log paths and cap `final_url` truncation with an explicit flag (1555-1556 silently truncates at 2048) — benefit: no token leakage, no silently wrong URL; risk: none. Effort: low.
5. `httpclient_response_free` clear status/content_type/sha256/final_url too, and document that reusing a response without free leaks — benefit: stale-field misuse harder; risk: none. Effort: low.
6. Drop `TCP_NODELAY` for bulk download (565-566) or make it conditional — benefit: fewer tiny TLS records/segments on slow links; risk: negligible latency. Effort: low.
7. Add a local fake-server test suite (junk header line, Chunked case, 103, keep-alive small body, huge chunk, trickle, redirect matrix) under ASan — benefit: locks in F1/F2/F8/F17 fixes; risk: test harness upkeep. Effort: medium.

## Cross-file checks
- `src/httpclient.h:25-92` — contract: blocking worker-thread client, defaults 5 redirects/15s/30s, `sha256[65]`, `final_url[2048]`, streaming claim used for F3/F19.
- `src/hud.c:6333-6388` — news fetch: `err[256]={0}`, timeouts 5000/10000ms, no `should_abort` anywhere in file (grep), downloads to `Banner/news.json`; supports F6/F7 impact.
- `src/mapsearch.c:51-65` — `char err[256];` uninitialized, no abort callback, caller size-checks body only after `httpclient_get` returns; supports F3/F9. Its comment claims body is not NUL-terminated, but 1635 does terminate — stale comment, not this file's bug.
- `src/updater.c:287-314,349-354,1689-1697` — sets abort callback, progress, `want_sha256=1` for archive download; supports F4/F6 shutdown relevance and F21 digest reliance.
- Arithmetic checks: `len("kyrospades")==10` (F20); request template fixed overhead 73 bytes + optional colon < 128 slack at 1492, so request sizing itself is sound.

## Coverage statement
Read lines 1-1706 in full (1-1600, then 1601-1706), plus the header and grep-context snippets listed above; no other files read wholesale. Could not verify: mbedTLS version-specific semantics (S3/S5), global SIGPIPE disposition (S1), 32-bit builds (S2), Windows/Android runtime behaviour (S4/S7), embedded certificate validity beyond visual inspection, and whether callers beyond grep hits set options differently. Line numbers verified against numbered output.

## Verification pass 1
- Source lines re-read: 1706; findings checked: 28 (F1-F21, S1-S7) plus suggestions/coverage/cross-file claims; corrections: (1) F9 added chunked sink_write err-unset path 1319-1323, (2) F10 removed impossible cross-device rename claim (temp is in dest directory), (3) S1 evidence updated with src-wide SIGPIPE grep (kept suspected: SDL/library disposition unknown), (4) cross-file removed incorrect claim that header progress comment mislabels `total` (it correctly describes the expected-size parameter); false positives removed/downgraded: none; promoted: none; downgraded: none; missed findings added: F22 chunk-size/terminator framing not validated; coverage fixes: table already tiled 1-1706 contiguously, added F22 to 1276-1346 row; remaining unverified: mbedTLS version-specific semantics (S3/S5), SDL/library SIGPIPE disposition (S1), 32-bit builds (S2), Windows/Android runtime (S4/S7), embedded certificate validity beyond visual inspection.
