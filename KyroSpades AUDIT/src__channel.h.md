# Audit: src/channel.h

- Lines: 55; bytes: 1421.
- Role: Public interface for a pthread mutex/condition-variable FIFO queue ("channel") of fixed-size, type-erased objects. Declares the (fully exposed) `struct channel` state and seven functions: create, size, destroy, put, await (blocking pop), try_await (non-blocking pop), clear. Used by chunk, map, and ping work/result queues.
- Risk verdict: **Low (interface-contract risk, not in-file logic).** The header contains no executable logic, is self-contained, and its signatures match the implementation. The real hazards are undocumented contracts: what state a failed `channel_create` leaves behind, indefinite blocking with no close/cancellation, unspecified destroy/clear concurrency, unbounded growth hidden behind a parameter named `length`, and a copyable/mutable struct containing a mutex, condition variable, and owning queue pointer. One current caller race is confirmed (F6, ping size-then-await vs clear); otherwise current callers guard/join correctly, so nothing above Low is confirmed.

## Block-by-block coverage

| Lines | Block | What | Verdict / IDs |
|---|---|---|---|
| 1 | Blank line | Leading empty line | OK |
| 2-19 | License comment | GPLv3 header, KyroSpades/ByteBit | OK |
| 20-22 | Include guard open | `#ifndef CHANNEL_H` / `#define CHANNEL_H` | Generic guard name, collision risk - S4 |
| 23-26 | Includes | `<pthread.h>`, `<stdbool.h>`, `<stddef.h>`; exactly what the declarations need (`pthread_mutex_t`, `pthread_cond_t`, `bool`, `size_t`), so the header is self-contained | OK; unconditional pthread, no C++ linkage guard - S4 |
| 27-38 | `struct channel` | `object_size`, `initial_length`, `length`, `count`, `loc_insert`, `loc_remove` (all `size_t`), `void *queue`, inline `pthread_mutex_t lock`, `pthread_cond_t signal`. No closed/shutdown flag, no per-item cleanup callback, no capacity cap | Exposed/copyable internals - F4; no close state - F2; dropped-item ownership - S5 |
| 39-40 | `channel_create` decl | `bool channel_create(struct channel*, size_t object_size, size_t length)`; `bool` correctly allows failure reporting, but preconditions and post-failure state are undocumented; `length` reads as capacity | F1, F3, F5 |
| 41-42 | `channel_size` decl | `size_t channel_size(struct channel*)`; non-const, undocumented whether it returns count, capacity, or bytes | Snapshot/ambiguity - F6 |
| 43-44 | `channel_destroy` decl | `void`, no statement about waiters, concurrent users, double-destroy, or destroy-after-failed-create | F1, F2, S2 |
| 45-46 | `channel_put` decl | `void channel_put(struct channel*, void *object)`; non-const source, no failure/backpressure channel, buffer-size/type contract undocumented | F3, F5, S3 |
| 47-48 | `channel_await` decl | `void channel_await(struct channel*, void *object)`; blocking pop with no timeout, close, or error return | F2, F5, S3 |
| 49-51 | `channel_try_await` decl + comment | Only documented function: "Remove one item if available, without waiting." `bool` return is the right shape | OK; buffer contract still undocumented - F5 |
| 52-53 | `channel_clear` decl | `void`; undocumented that queued items are discarded, ordering vs concurrent put/await, and wake semantics | F2, S5 |
| 54-55 | Guard close | Blank line, `#endif` (no trailing guard comment) | OK (style only) |

## Confirmed bugs

### [F1] Failed `channel_create` leaves an unspecified, unsafe-to-clean-up object - Severity Low
- Category: Memory / API contract (double-free, use of uninitialised synchronisation primitives).
- Location: lines 40, 44 (absence of any contract); implementation behaviour checked in `channel.c` create/destroy.
- Evidence: Header declares `bool channel_create(...)` and `void channel_destroy(...)` with no comment. Except for the overflow check (`length > SIZE_MAX / object_size`, channel.c:51-52), which returns `false` before writing any field, the implementation writes `object_size`/`initial_length`/`length`/`count`/`loc_*` before allocating, and on allocation/mutex/cond-init failure returns `false` after `free(ch->queue)` in some paths **without nulling `ch->queue`**, and with `lock`/`signal` uninitialised or already destroyed depending on which step failed. `channel_destroy` unconditionally does `free(ch->queue)`, `pthread_cond_destroy`, `pthread_mutex_destroy`.
- Why wrong: The natural caller pattern "on failure, call destroy to clean up" (or retry create, or destroy a partially created pair of queues) is neither promised safe nor forbidden. After a mutex/cond-init failure it double-frees `queue` and destroys uninitialised/destroyed pthread objects (undefined behaviour). After a malloc failure it destroys never-initialised `lock`/`signal`.
- Trigger: `malloc`/`pthread_mutex_init`/`pthread_cond_init` failure during create, followed by cleanup via `channel_destroy`. No current caller does this (verified): chunk.c:169-172 and map.c:763-766 `exit(1)` on create failure, and ping.c:70-72 returns with `ping_initialized` unset so the `ping_deinit` guard (ping.c:121-122) prevents destroy. Reachable only for a future caller following the natural cleanup pattern, hence Low.
- Effect: Double-free / UB crash during an already-degraded startup or shutdown path.
- Suggested fix (patch sketch): Document and enforce one contract in the header, e.g.
  ```c
  /* On false, *ch is zeroed and channel_destroy(ch) is a safe no-op.
     ch must not already hold a live channel. object_size > 0, initial_length > 0. */
  bool channel_create(struct channel *ch, size_t object_size, size_t initial_length);
  ```
  with the implementation nulling `queue` and zeroing state on every failure path.

### [F2] No close/cancellation state; blocking await + unspecified destroy/clear concurrency - Severity Low
- Category: Concurrency / lifecycle (hang, use-after-free, lost shutdown).
- Location: lines 28-38 (no `closed` flag), 44 (`channel_destroy`), 48 (`channel_await`), 53 (`channel_clear`).
- Evidence: `channel_await` returns `void` and (per implementation) waits in `while (!count) pthread_cond_wait(...)` with no exit condition other than an item arriving. `channel_destroy` frees the queue and destroys the cond/mutex without taking the lock or broadcasting. `channel_clear` empties the queue and signals one waiter, which simply re-checks and keeps waiting - it cannot release waiters. The header states no thread-safety matrix at all.
- Why wrong: There is no API-supported way to shut a channel down: a consumer blocked in `channel_await` can only be released by putting a sentinel item, a convention the header never states. Destroying (or clearing-then-destroying) while another thread is in put/await/size is use-after-free / destroying a busy mutex+cond (UB), and a `channel_clear` racing a sentinel `channel_put` can silently discard the sentinel, hanging shutdown forever.
- Trigger: Shutdown/error path that destroys a queue while a worker is blocked awaiting, or clears after the stop sentinel is queued. Current callers are correct (verified in context): clear-then-put-stop then join before destroy (chunk.c:244-250,268-269; map.c:783-786,807-808; ping.c:126-129,142). That ordering requirement exists nowhere in this header, so the next caller has no way to know it; hence Low, not Medium.
- Effect: Hang on exit, or crash/UB if destroy races a waiter.
- Suggested fix (patch sketch): Either document the sentinel protocol and "destroy only when no thread is in any channel function", or add real close semantics:
  ```c
  /* Wakes all waiters; subsequent awaits return false. Destroy still
     requires that no thread is inside any channel_* call. */
  void channel_close(struct channel *ch);
  bool channel_await(struct channel *ch, void *object); /* false if closed+empty */
  ```
  (requires a `bool closed` field in lines 28-38 and broadcast in close/clear).

### [F3] `length` parameter implies a bounded channel; queue actually grows without bound and `put` cannot report failure - Severity Low
- Category: Logic / API semantics; resource exhaustion.
- Location: lines 30-31 (`initial_length` vs `length` fields), 40 (`length` parameter), 46 (`void channel_put`).
- Evidence: The struct distinguishes `initial_length` from current `length`, but the create parameter is just `length`, and nothing in the header says the queue auto-grows. The implementation doubles the buffer when full, and `channel_put` returns `void`, so there is no blocking, dropping, or error-reporting backpressure; allocation failure on grow is delegated to `CHECK_ALLOCATION_ERROR`, which is `log_fatal` + `exit(1)` (common.h:204-208) - behaviour not visible from this header.
- Why wrong: A reader reasonably expects `channel_create(&ch, sizeof(x), 16)` to bound the queue at 16 (map.c:763-764 passes 16, ping.c:70 passes 64). Instead memory use is unbounded under a fast producer/stalled consumer, and that `channel_put` exits the process on grow-OOM is undocumented at the API boundary.
- Trigger: Producer flood (e.g. chunk/map work generation outpacing workers, or a wedged consumer) -> repeated doubling realloc plus memcpy of the wrapped segment only (channel.c:109-114); shrink-on-drain does not bound the peak.
- Effect: Memory blow-up, latency spikes from large realloc/memcpy on the putting thread, and process `exit(1)` on grow-OOM instead of backpressure.
- Suggested fix (patch sketch):
  ```c
  /* initial_length is only the starting capacity: the queue grows
     (doubling) without bound; channel_put never blocks and cannot fail
     visibly. Callers needing a bound must gate producers themselves. */
  bool channel_create(struct channel *ch, size_t object_size, size_t initial_length);
  ```

### [F4] Fully exposed, copyable struct containing owning pointer + mutex + cond - Severity Low
- Category: Memory safety / encapsulation.
- Location: lines 28-38.
- Evidence: All invariants the implementation asserts (`count <= length`, `loc_insert/loc_remove < length`, `length >= initial_length`, `queue != NULL`, `object_size > 0`) live in public, writable fields. A struct assignment/`memcpy` duplicates `queue`, `lock`, and `signal`; copying or moving an initialised pthread mutex/cond is UB, and destroying both copies double-frees `queue`.
- Why wrong: Nothing in the header says "do not copy, move, or touch fields", and C provides no protection. Any includer can also corrupt `count`/`length`/`loc_*` and turn the implementation's `memcpy` offsets into out-of-bounds reads/writes.
- Trigger: Passing/returning a channel by value, storing channels in a realloc'd array (move after init), or "helpfully" peeking/resetting `count`. No such use was found: the only definitions found are file-scope globals (chunk.c:65-66, map.c:326-327, ping.c:40) used by address.
- Effect: Double-free, OOB memcpy, deadlock - if ever triggered.
- Suggested fix (patch sketch): Minimum: `/* Treat as opaque: do not copy, move, or access fields directly. */` above line 28. Proper fix is an opaque `struct channel;` with heap allocation, but that changes all callers' storage, so it is a deliberate API break to schedule, not a drive-by.

### [F5] Preconditions and type-erasure contract undocumented; enforcement is assert-only - Severity Low
- Category: Edge cases / memory (null, zero, buffer-size mismatch).
- Location: lines 40, 46, 48, 51.
- Evidence: No comment states `ch != NULL`, `object != NULL`, `object_size > 0`, `length > 0`, that put/await buffers must be at least `object_size` bytes, that all items on one channel must be the same type, or that the channel must be successfully created before use. The implementation checks these only with `assert` (and sanity asserts), which vanish under `NDEBUG`; e.g. under `NDEBUG`, `object_size == 0` reaches `SIZE_MAX / object_size` in create (channel.c:51), `length == 0` gives a zero-capacity queue whose grow/`CHECK_ALLOCATION_ERROR` path may exit before the modulo-by-`length` in put/remove (exact trap is allocator/macro-dependent), and a too-small await buffer is overflowed by an `object_size`-byte `memcpy`.
- Why wrong: The header is the contract; a caller cannot discover these requirements from it. Type erasure via `void*` + a size captured at create means a mismatched packet type on put/await compiles cleanly and corrupts memory at runtime.
- Trigger: Zero/negative-converted-to-`size_t` length, NULL object, or putting/awaiting a different struct than the queue was created with (work vs result packet mix-ups are the realistic version here). Current create sites pass `sizeof(...)` and literals 16/64 or `CHUNKS_PER_DIM * CHUNKS_PER_DIM` (chunk.c:169-170; that macro's value was not verified), and put/await variable names match their queues in grep output.
- Effect: Division-by-zero trap, null deref, or silent heap/stack buffer overflow in release builds.
- Suggested fix (patch sketch): Document preconditions on each declaration and add compiler help where portable:
  ```c
  /* object must point to >= object_size readable bytes of the created type. */
  void channel_put(struct channel *ch, const void *object);
  /* object must point to >= object_size writable bytes of the created type. */
  void channel_await(struct channel *ch, void *object);
  ```

### [F6] `channel_size` snapshot + `channel_await` + `channel_clear` race stalls the ping worker - Severity Low
- Category: Concurrency / API semantics (promoted from former S1; interleaving proven from caller code).
- Location: line 42 (`channel_size`), 48 (`channel_await`), 53 (`channel_clear`); caller ping.c:191-194 vs ping.c:314-317.
- Evidence: Name could mean count, capacity (`length`), or bytes; implementation returns `count` under the lock, then releases it - so the value is stale immediately. The ping worker does `drain = channel_size(&ping_queue); for (k<drain) channel_await(...)` (ping.c:191-194) while `ping_stop()`/`ping_start()` on another thread call `channel_clear(&ping_queue)` with no interlock (ping.c:308-317, called from hud.c:6524,6538). Map's size-then-await uses (map.c:645-649,799-801) have no clear on the result queue and are not shown reachable this way.
- Why wrong: If clear lands after `channel_size` returns n>0, the worker blocks in `channel_await` for items that no longer exist. It stays stuck in the drain loop until n further puts arrive; a few new ping entries are consumed into the stale drain count and not processed until the remainder arrive. The header never warns that size is a snapshot or that size-then-await is unsafe against clear/other consumers; `channel_try_await` is the safe primitive.
- Trigger: Leaving/re-entering the server list (`ping_stop`/`ping_start`) while the ping worker is between `channel_size` and finishing its drain awaits.
- Effect: Ping worker stalls / pings not sent or processed until enough new entries arrive. Shutdown still works: `ping_deinit` clear+put-stop (ping.c:126-128) releases one await with the port-0 sentinel and the worker returns (ping.c:195-197), so this is a feature stall, not a hang-on-exit or crash.
- Suggested fix (patch sketch): Document `channel_size` as an instantaneous count snapshot ("may change immediately; never size a blocking-await loop from it - use `channel_try_await`"), rename to `channel_count`, and change the ping worker drain loop to `while (channel_try_await(...))`.

## Suspected issues / needs runtime test

### [S2] Destroy is not idempotent and re-create on a live channel leaks - neither is stated - Severity Low
- Category: Memory / lifecycle.
- Location: lines 40, 44.
- Evidence: Implementation destroy frees `queue` without nulling it or resetting state; create overwrites all fields without freeing an existing queue or destroying existing sync primitives. ping.c's three destroy sites are mutually exclusive (verified): 82/113 are init-failure paths after a successful create with `ping_initialized` never set (so `ping_deinit`'s guard at 121-122 prevents a second destroy, and a later `ping_init` re-creates over the destroyed struct), and 142 is in `ping_deinit` after clearing `ping_initialized` (123).
- Why suspected: Double-destroy = double-free + destroying destroyed mutex/cond; create-on-live = leaked queue + re-initialising in-use mutex/cond (UB). No caller was confirmed to do either.
- How to test: ASan/UBSan harness: create->destroy->destroy, and create->create without destroy; (ping destroy-path exclusivity already verified - see Evidence).
- Suggested fix: Document "destroy exactly once, only on a successfully created channel; create only on a fresh/destroyed channel" and have destroy zero the struct so a second destroy is a no-op (also fixes F1).

### [S3] Aliasing between `object` and the channel's internal queue is unaddressed - Severity Low
- Category: Memory (overlapping memcpy / realloc invalidation).
- Location: lines 46, 48, 51 (no `restrict`, no comment).
- Evidence: Put copies from `object` after possibly growing (realloc'ing) the queue; await copies into `object` from the queue. If `object` points into the queue storage itself, grow can free/move the source before the copy, and the copies can overlap (`memcpy` UB). No caller was found doing this; all grep-visible puts pass stack/compound-literal packets.
- How to test: Harness that fills a channel, then `channel_put`s an element pointer obtained via the exposed `queue` field (F4 makes this reachable); run under ASan.
- Suggested fix: Document "object must not point into the channel's storage"; `restrict` alone does not express this, so the comment is the fix.

### [S4] Portability: unconditional `<pthread.h>`, no C++ linkage guard, generic include guard - Severity Low
- Category: Portability.
- Location: lines 21-24, 55.
- Evidence: `#include <pthread.h>` with no platform conditional; no `#ifdef __cplusplus extern "C"` wrapper, so including from C++ mangles the seven function names and fails to link against the C implementation; guard macro `CHANNEL_H` is generic enough to collide with another header or a `-DCHANNEL_H`, silently producing an empty header.
- Why suspected: All includers found are C files (channel.c, chunk.c, map.c, ping.c) in what appears to be a POSIX/pthread codebase, so this may be entirely theoretical.
- How to test: Compile a C++ TU including the header and link; compile with `-DCHANNEL_H`; check target platform list for non-pthread builds.
- Suggested fix: Unique guard (`KYROSPADES_CHANNEL_H`), `extern "C"` wrapper, `#endif /* KYROSPADES_CHANNEL_H */`.

### [S5] `channel_clear`/`channel_destroy` silently discard queued items with no cleanup hook - Severity Low
- Category: Memory leak (conditional on packet contents).
- Location: lines 28-38 (no destructor field), 44, 53.
- Evidence: Clear resets count/indices; destroy frees the queue buffer. Neither runs per-item cleanup, and the struct has no callback slot to register one. Packet types now checked: clear is only called on queues with plain/non-owning packets (map_work x/y/z map.c:309-311; ping_entry ping.h:26-31; chunk_work scalars + `chunk*` + plain snapshot chunk.c:86-105), while the owning result packets (`chunk_result_packet` tesselator/`minimap_data` chunk.c:132-139; `map_collapsing` voxels/displaylist/mesh map.c:331-339) are never cleared and are drained and released before destroy (chunk.c:253-255,268; map.c:799-802,807-808).
- Why suspected: No current leak found - owning packets are drained first (above). The remaining trap is undocumented shallow-copy ownership transfer: `channel_put` copies an owning packet by value and `channel_await` hands it out, but the header never says the caller must not free it after put, the receiver must release it after await, or that clear/destroy would discard it without cleanup if a future caller clears an owning queue.
- How to test: Packet ownership already inspected (above); valgrind a clear-with-pending-owning-items scenario only if a new owning packet type or a clear on a result queue is introduced.
- Suggested fix: Document "queued items are discarded without cleanup; packet types must be plain-old-data or drained before clear/destroy", or add an optional item-destructor callback.

## Gameplay / physics / feel risks

No direct gameplay/physics code in this header - no dt, collision, interpolation, or input handling. Indirect risk only, via the chunk/map/ping queues it serves: a blocking `channel_await` (F2) on a frame thread would stall rendering; unbounded growth/realloc on put (F3) can cause hitches and memory pressure during chunk streaming; `channel_clear` discarding queued work (S5) can drop chunk/map jobs, showing up as missing/delayed chunks or un-collapsed map sections; a lost shutdown sentinel (F2) hangs exit. The ping clear/size race (F6) can stall ping processing; `chunk_rebuild_all`'s clear (chunk.c:1575) intentionally drops stale work and re-queues it. No evidence was gathered that await is called on the frame thread, so the rest are cross-references to F2/F3/S5, not separate findings.

## Suggestions (not bugs)

1. Const-correctness: `channel_put` source should be `const void *` (line 46); currently callers with const packets must cast away const. `channel_size` locking means it cannot honestly be const without mutable-cast tricks - leave it, but document that it locks.
2. `warn_unused_result`-style attributes (via a portability macro) on `channel_create` and `channel_try_await`, plus `nonnull` parameter attributes; all grep-visible callers already check both returns, so this is regression-proofing.
3. Naming: `channel_size` -> `channel_count`, create's `length` -> `initial_length` (F3/F6), `loc_insert`/`loc_remove` -> `tail`/`head`, `signal` -> `not_empty`. Pure readability; the current names actively mislead in two cases.
4. Typed wrapper macros per queue (e.g. generating `chunk_work_put(struct chunk_work_packet*)`) to recover the type/size checking that `void*` erases (F5), without changing the core implementation.
5. Hot-path/layout: every operation takes the mutex, including `channel_size`; an atomic count could make size lock-free for polling callers (only with `_Atomic` and updating every access, including under the lock - not a drop-in). The inline mutex+cond also mean the struct is large and its hot fields share cache lines with the sync primitives - worth a look only if profiling shows contention between producer/consumer threads on these globals.
6. Extend the good example at line 50: one-line contract comments on all seven declarations (blocking behaviour, thread-safety, ownership), per F1/F2/F5. Also consider `channel_try_put`/timeout variants only if a caller actually needs backpressure - do not add speculatively.

## Cross-file checks

- One batched grep over `src/` for all seven function names, `struct channel`, and `channel.h` includes, plus signature/contract inspection of the implementation file.
- Signatures in `channel.h` (lines 40-53) match the definitions in `channel.c` (create:48, size:78, destroy:87, put:160, await:192, try_await:202, clear:213). No declaration/definition drift.
- Includers: `channel.c`, `chunk.c`, `map.c`, `ping.c` only. Channel instances are file-scope globals: chunk.c:65-66, map.c:326-327, ping.c:40; all uses found pass them by address.
- `channel_create` results are checked at all call sites found (chunk.c:169-170, map.c:763-764, ping.c:70) with `sizeof(packet)` and lengths `CHUNKS_PER_DIM*CHUNKS_PER_DIM`, 16, 64 respectively. `channel_try_await` results are checked (chunk.c:253, 1492).
- Caller contexts read around create/clear/destroy/size sites: chunk/map `exit(1)` on create failure, ping guards destroy with `ping_initialized`, all three clear-then-put-stop and join before destroy (F1/F2/S2), result queues drained+released before destroy (S5), and ping_stop clear races the worker's size-then-await drain (F6). `CHECK_ALLOCATION_ERROR` is log_fatal+exit(1) (common.h:204-208).
- Implementation facts relied on above: assert-only precondition checks; create failure paths leave dangling `queue`/uninitialised sync primitives (F1); grow doubles capacity (F3); await waits on count only, destroy frees/destroys without locking or broadcast, clear signals one waiter (F2); size returns count under lock (S1); destroy does not reset state (S2).
- Not checked: `CHUNKS_PER_DIM` value (F5), build flags (`NDEBUG`, C standard, target platforms; S4), and whether `chunk*` in a cleared work packet is ever packet-owned (drain paths suggest not).

## Coverage statement

Read the assigned file in full: lines 1-55 of 55 (1421 bytes), every block accounted for in the table above with no gaps. Cross-file work was limited to the single batched grep and implementation-contract inspection described under Cross-file checks; no other file was audited. Unverified items are listed there and in S2-S5 (build configuration, `CHUNKS_PER_DIM`). Findings F1-F6 are confirmed interface/contract defects from the header plus implementation/caller behaviour; F6 is triggered by a current caller interleaving, F1/F2/F4 are explicitly not triggered by current callers. No coverage is claimed beyond lines 1-55 of `src/channel.h` and the grep hits cited.

## Verification pass 1
- Source lines re-read: 55; findings checked: 10 (F1-F5, S1-S5, plus 6 suggestions); corrections: (1) verdict Medium->Low and current-caller sentence corrected for F6; (2) F1 severity Medium->Low, overflow-check nuance added, trigger corrected - chunk/map exit(1) and ping guard prevent destroy-after-failed-create; (3) F2 severity Medium->Low, current clear/put-stop/join-before-destroy ordering verified; (4) F3 CHECK_ALLOCATION_ERROR is log_fatal+exit(1) (common.h:204-208), grow memcpy is wrapped-segment only; (5) F5 zero object_size/length trap path corrected; (6) S1 promoted to confirmed F6 with ping.c:191-194 vs 314-317 interleaving, map uses not shown reachable; (7) S2 ping destroy sites verified mutually exclusive via ping_initialized; (8) S5 packet ownership checked - owning result packets drained/released before destroy, clear only on plain-packet queues, reframed as shallow-copy ownership-transfer trap. Cross-file/coverage/suggestion references updated to match.
- False positives removed/downgraded: none removed; severity downgrades F1, F2 (Medium->Low).
- Missed findings added: none (F6 is the promotion of S1, not a new missed finding).
- Coverage fixes: none needed - table tiles 1-55 contiguously with correct ranges; only the S1->F6 reference updated.
- Remaining unverified: CHUNKS_PER_DIM value; NDEBUG/C-standard/target-platform build configuration (S4); whether chunk* in cleared work packets is ever packet-owned; real-world timing frequency of the F6 ping race.
