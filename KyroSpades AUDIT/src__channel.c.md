# Audit: src/channel.c
- Lines/bytes: 223 lines, 6347 bytes.
- Role: A pthread mutex/condition-variable circular queue (`struct channel`, defined in `channel.h`) that copies fixed-size opaque packets by value. It is the producer/consumer channel for chunk-generation work/results, map-collapse work/results, and ping entries; it grows by doubling when full, shrinks by halving at low occupancy, supports blocking/non-blocking removal, and has no close/backpressure state.
- Overall risk verdict: Core ring-buffer arithmetic and wrap-around relocation look correct for valid create/put/remove/clear sequences (including odd initial lengths). Risk is concentrated in lifecycle/concurrency contract gaps: `channel_clear` cannot release a size-snapshot drainer blocked in `channel_await` (a real ping-worker stall interleaving), failed creation leaves a non-destroy-safe struct, and destroy is neither idempotent nor waiter-safe. No Critical/High issue was confirmed in current callers checked.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict / finding IDs |
|---:|---|---|---|
| 1-28 | License, includes | GPL header; `assert/stdint/stdlib/string`, `channel.h` (pthread/stdbool/stddef, struct), `common.h` (`CHECK_ALLOCATION_ERROR`) | Clean; includes are sufficient for symbols used |
| 29-46 | `channel_sanity_checks` | Asserts queue/object size, index/count/length invariants and the wrapped/non-wrapped count relation | Clean for valid states; assert-only, see S2; does not encode grow/shrink preconditions, see Suggestions |
| 47-76 | `channel_create` | Overflow-checks allocation size, sets fields, `malloc`, inits mutex then cond, unwinds queue/mutex on init failure | F2 (failure/re-create state); S2 |
| 77-85 | `channel_size` | Locks and returns `count` snapshot | Snapshot is inherently stale; part of F1 drain race |
| 86-93 | `channel_destroy` | `free(queue)`, destroys cond then mutex | F3 (order, ignored errors, not idempotent/waiter-safe) |
| 94-123 | `channel_grow` | Overflow-checks doubling, `realloc`, moves wrapped tail segment to new end, updates length, sanity-checks | Clean when called full/as used by `channel_put`; empty-call precondition not asserted (Suggestions); S1/S4 for OOM/hot-path cost |
| 124-158 | `channel_shrink` | Halves length; relocates non-wrapped tail run to start or wrapped tail to new end; `realloc` shrink (failure keeps larger allocation, logically safe); mods indices | Clean under caller precondition `count <= length/4`; precondition not asserted (Suggestions) |
| 159-180 | `channel_put` | Locks, sanity-checks, grows if full (fatal on failure), copies packet in, advances insert/count, signals one waiter, unlocks | Ring logic clean; S1 (unbounded/fatal OOM), S3, S4 |
| 181-190 | `channel_remove_locked` | Copies packet out, advances remove/count, shrinks when `length/2 >= initial_length && count <= length/4`, sanity-checks | Clean given documented caller precondition (lock held, `count > 0`); shrink-to-zero not reachable for valid initial length |
| 191-200 | `channel_await` | Locks, waits in `while(!count)` loop (spurious-wakeup safe), removes one, unlocks | No close/clear wakeup outcome: F1; S3 |
| 201-211 | `channel_try_await` | Locks, removes one iff available, returns availability; leaves output untouched when empty | Clean; this is the safe primitive for snapshot drains in F1 |
| 212-223 | `channel_clear` | Locks, resets count/indices to 0, signals cond, unlocks; does not shrink or release per-packet resources | F1 (signal cannot release awaiter); capacity retention in Suggestions |

## Confirmed bugs
### F1 `channel_clear` signal is dead and size+await drain can stall after a clear — Severity: Medium; Category: concurrency/liveness, API contract; Location: lines 78-85, 192-200, 213-223
- Evidence:
  ```c
  while(!ch->count)
      pthread_cond_wait(&ch->signal, &ch->lock);
  ```
  ```c
  ch->count = 0;
  ch->loc_remove = 0;
  ch->loc_insert = 0;
  pthread_cond_signal(&ch->signal);
  ```
- Why it is wrong: A waiter only waits when `count == 0`; clear also leaves `count == 0`, so the signal at line 221 can never let `channel_await` return — it is indistinguishable from a spurious wakeup and the waiter re-waits. There is no generation/closed flag for a waiter to observe that the queue was cleared. `channel_size` likewise returns only a snapshot, so `drain = channel_size(); for (k < drain) channel_await(...)` is not atomic against a concurrent clear (or another consumer).
- Trigger/specific case: Checked caller pattern in `ping.c:191-194` (worker snapshots `drain`, then `channel_await` that many times) racing `ping.c:314-318` (`ping_stop` -> `channel_clear`, no sentinel). If `drain = 3`, the worker consumes 1, main clears the remaining 2, the worker blocks in the second `channel_await` instead of proceeding to the socket-poll/retry code after the drain loop (`ping.c:212-242`). Each later ping entry releases only one stale drain iteration, so in-flight ping replies/timeouts can remain unprocessed until enough new entries are queued (or the deinit sentinel arrives). The same pattern in `map.c:645-649` was not shown to race a clear of that result queue, and `map.c:799-801` drains after join, so the confirmed exposure is the ping queue / any future clearable queue drained this way.
- In-game / runtime effect: Server-list ping worker stalls in the channel; replies already in flight are not read and retries/timeouts do not advance, presenting as dead/stale pings even though the socket path is healthy. No memory corruption; shutdown via clear+sentinel still works because the sentinel makes `count` nonzero.
- Suggested fix: Prefer fixing drain callers to loop on the already-existing `channel_try_await` (bounded by the snapshot) and remove/keep-harmless the clear signal; and/or give the channel a generation counter: `channel_clear` increments `generation` and `pthread_cond_broadcast`s, `channel_await` records the generation before waiting and returns a status (`bool`/enum) if it changed. A status-returning await (also usable for close) is the robust API; changing `void channel_await` callers is the cost.

### F2 Failed or repeated `channel_create` leaves an indistinguishable, non-destroy-safe struct — Severity: Low; Category: error-path state, double-free/UB on cleanup; Location: lines 48-76 (with 87-93)
- Evidence:
  ```c
  if(length > SIZE_MAX / object_size)
      return false;
  ch->object_size = object_size;
  ...
  ch->queue = malloc(object_size * length);
  ...
  if(pthread_mutex_init(&ch->lock, NULL)) {
      free(ch->queue);
      return false;
  }
  if(pthread_cond_init(&ch->signal, NULL)) {
      free(ch->queue);
      pthread_mutex_destroy(&ch->lock);
      return false;
  }
  ```
- Why it is wrong: There is no valid/initialized state marker and failure does not reset the struct to a destroy-safe state. (a) Overflow return leaves `*ch` completely untouched (uninitialized, zeroed, or a previous live channel — caller cannot tell). (b) `malloc` failure sets size/length/count/indices with `queue == NULL` but mutex/cond never initialized. (c) Mutex-init failure frees `queue` but leaves the dangling pointer and an uninitialized cond. (d) Cond-init failure frees `queue` (dangling) and destroys the mutex. A natural cleanup `channel_destroy(ch)` after any of (b)-(d) therefore does `free` on NULL/dangling storage plus `pthread_cond_destroy`/`pthread_mutex_destroy` on uninitialized, failed, or already-destroyed objects — double-free/UB in cases (c)/(d). The same missing state marker means `channel_create` over a still-live channel leaks its queue and re-initializes a live mutex/cond (UB) instead of failing.
- Trigger/specific case: Allocation/init failure during queue creation followed by destroy-in-cleanup, or re-init without destroy. Current callers checked mitigate this: `chunk.c:169-173` and `map.c:763-767` `exit(1)` on create failure; `ping.c:70-73` returns with `ping_initialized` still 0 so `ping_deinit` will not destroy, and a later `ping_init` retry overwrites the struct. Hence Low/latent rather than a demonstrated current-path crash; the ping retry-after-mutex/cond-init-failure still re-initializes sync objects whose prior init failed/was destroyed, which the channel API should define.
- In-game / runtime effect: Only on OOM/init failure or lifecycle misuse: crash/heap corruption during startup cleanup or re-init, masking the original allocation failure.
- Suggested fix: Initialize to a defined empty state first (e.g. `*ch = (struct channel){0}` after any required prior-destroy check), set `ch->queue = NULL` after every `free` in unwind paths, and track which sync objects were initialized (or init mutex/cond before allocating and unwind symmetrically) so every `false` return leaves a struct that `channel_destroy` can safely be called on exactly as documented. Document whether create-over-live/destroyed is allowed; ideally return `false`/assert on create-over-live using the state marker.

### F3 `channel_destroy` is not waiter-safe, not idempotent, and frees storage before destroying synchronization — Severity: Low; Category: lifecycle, UAF/UB if raced or repeated; Location: lines 87-93 (with 192-200)
- Evidence:
  ```c
  free(ch->queue);
  pthread_cond_destroy(&ch->signal);
  pthread_mutex_destroy(&ch->lock);
  ```
- Why it is wrong: Destroy takes no lock, sets no closed flag, does not broadcast, does not NULL `queue`, and ignores `pthread_cond_destroy`/`pthread_mutex_destroy` return values (e.g. `EBUSY` with waiters/a locked mutex). If any thread is in `channel_put`/`channel_await`/`channel_try_await`/`channel_size`, this is use-after-free of `queue` and destruction of in-use sync objects (POSIX UB); a thread blocked in `channel_await` is never released by destroy itself. A second `channel_destroy` double-frees `queue` and re-destroys mutex/cond. The header (`channel.h:40-53`) states no quiescence/idempotence contract.
- Trigger/specific case: Destroy racing a producer/consumer, destroy with a blocked awaiter and no sentinel, or double deinit. Current callers checked follow clear + sentinel + `pthread_join` before destroy (`chunk.c:243-269`, `map.c:781-808`, `ping.c:120-142`), and ping additionally guards with `ping_initialized`; no current double-destroy/race was found. Hence Low/latent, with high impact if the unstated contract is broken.
- In-game / runtime effect: Shutdown/re-init crash, heap corruption, or a worker left blocked forever if a future caller relies on destroy to stop consumers.
- Suggested fix: Document and enforce the contract: either (minimal) state "caller must join/stop all producers and consumers first; destroy once", NULL `queue` and reset count/length after freeing, and check/report destroy return values; or (robust) add a `closed` flag under the lock, broadcast on close/destroy, make await/put return status, and only free after waiters have left. At minimum do not `free` before attempting sync-object destruction if error returns are to mean anything.

## Suspected issues / needs runtime test
### S1 Unbounded growth makes producer/consumer imbalance an eventual fatal `exit(1)` under the lock — Severity: Medium (suspected); Category: backpressure/OOM, ignored recoverable error; Location: lines 160-180, 96-105
- Evidence: `channel_put` grows whenever `count >= length` with no capacity cap or blocking, and on grow failure `CHECK_ALLOCATION_ERROR(grown)` (macro at `common.h:204-208`) logs and `exit(1)` while `ch->lock` is held (locked at line 163). The in-code comment acknowledges the tradeoff: dropping an item "silently corrupts work/results and shutdown" (line 167).
- Why it may be wrong: If a consumer stalls/dies or a producer is network/UI driven faster than the consumer drains, the queue doubles until `realloc` fails, then the whole game exits abruptly from whichever thread was producing, with no chance to drop/coalesce non-critical work (e.g. a ping entry or superseded chunk work), apply backpressure, or run orderly shutdown. Holding the channel lock across `exit(1)` also means any `atexit` handler touching that channel would deadlock (none was verified).
- Trigger/test: Stall a consumer (e.g. pause chunk workers) while driving producers, or fault-inject `realloc` failure in `channel_grow`; measure queue growth and confirm process exit vs graceful degradation. Current producers have some external bounds (map pending-set comment/cap at `map.c:313-320`; chunk work is finite per rebuild), so reachability/size in normal play is unproven — hence suspected.
- Suggested fix: Per-queue policy: a max capacity with put returning status (drop/coalesce for work/ping, never drop shutdown sentinels — reserve a sentinel slot), or blocking put with close support. If fatal-on-OOM is retained deliberately, document it in `channel.h` so callers do not treat `channel_put` as infallible-but-harmless.

### S2 Assert-only argument validation becomes division-by-zero/NULL deref if built with `NDEBUG` — Severity: Low (suspected); Category: edge cases, portability/build config; Location: lines 29-49, 51, 161, 173, 185, 193, 203, 214
- Evidence: `channel_create` only `assert(object_size > 0 && length > 0)` before `SIZE_MAX / object_size` at line 51 despite already returning `bool` for other failures; `channel_put/await/try_await` only assert non-NULL `ch`/`object` before locking/`memcpy`; index updates do `% ch->length`. Sanity checks are likewise assert-only.
- Why it may be wrong: With `NDEBUG`, `object_size == 0` divides by zero in create, `length == 0` can produce a zero-length channel that later divides by zero at lines 173/185 or in shrink lines 154-155, and NULL arguments segfault instead of a clean failure. No `NDEBUG` definition was found under `src/` in the grep performed, and all checked callers pass nonzero constants/`sizeof` and stack objects, so this is a build-config/programmer-error exposure, not a demonstrated path.
- Trigger/test: Build a harness with `-DNDEBUG` and call `channel_create(&ch, 0, 16)`, `channel_create(&ch, 16, 0)`, `channel_put(&ch, NULL)`; observe crash vs `false`/no-op.
- Suggested fix: Cheap real checks in `channel_create` (`if (!ch || object_size == 0 || length == 0) return false;`); keep asserts for the void functions but document preconditions in `channel.h`.

### S3 Ignored pthread return values can turn sync failure into data race or busy-spin — Severity: Low (suspected); Category: ignored errors; Location: lines 81-83, 91-92, 163, 178-179, 194-199, 204-209, 216-222
- Evidence: Every `pthread_mutex_lock/unlock`, `pthread_cond_signal`, and `pthread_cond_wait` return value is discarded; only mutex/cond init are checked (lines 64, 69).
- Why it may be wrong: In valid use these calls should not fail with default mutex attributes, but if the channel is used after destroy/failed create (F2/F3) or the mutex/cond is corrupted, `channel_await`'s `while(!count) pthread_cond_wait(...)` can spin at 100% CPU if wait returns an error immediately without blocking, and a failed lock in put/remove would proceed to mutate the ring unsynchronized. This amplifies F2/F3 rather than being an independent likely bug.
- Trigger/test: Fault-inject/corrupt a cond or call await on a destroyed channel in a harness and observe CPU/return behavior; not testable from source alone.
- Suggested fix: At least handle `pthread_cond_wait` error by breaking/returning status (requires API change as in F1); for lock/unlock/signal, assert/log in debug builds. Do not add per-call error branches on the hot path without measuring.

### S4 Grow/shrink `realloc`+copy under the lock can hitch producers/consumers, including the main thread — Severity: Low (suspected); Category: performance/frame feel; Location: lines 96-123, 126-158, 163-174, 183-189
- Evidence: `channel_put` holds the mutex across `channel_grow` (`realloc` of the whole queue plus moving the wrapped tail, lines 103-114); removal holds it across `channel_shrink` (`memmove` plus `realloc`, lines 134-153). Packet types copied this way include sizable structs by value (e.g. `chunk_result_packet` with an embedded `tesselator`, `chunk.c:132-139`; `map_collapsing` with hash table/display list/tesselator, `map.c:331-341`).
- Why it may be wrong: The thread that happens to cross a grow/shrink threshold pays allocation + O(queue bytes) copy while every other producer/consumer blocks on the mutex. If that is the main thread putting chunk work or draining results with `channel_try_await`, it is a one-frame hitch; hysteresis (grow at 100% to 50% full, shrink at 25% to 50% full) correctly prevents repeated thrash at one boundary, so this should be rare and amortized.
- Trigger/test: Profile frame times while forcing queues past initial capacity (chunk queues start at `CHUNKS_PER_DIM * CHUNKS_PER_DIM`, map queues at 16, ping at 64) and while draining a grown queue through the shrink threshold; attribute spikes to `channel_grow/shrink`.
- Suggested fix: Pre-size queues to realistic peaks, cap growth (S1), or reserve capacity at init/rebuild time off the frame path. Only restructure allocation outside the lock if profiling shows it matters — that complicates the ring relocation.

## Gameplay / physics / feel risks
- No physics, dt, collision, coordinate, or interpolation code exists in this file, so those classes do not apply directly.
- Indirect feel risks are F1 (ping/server-list worker stall), S1 (abrupt exit if a work/result queue grows to OOM instead of degrading), and S4 (rare grow/shrink copy under the lock delaying chunk streaming/map-collapse/ping threads, potentially a frame hitch if the main thread crosses the threshold). Chunk/map correctness itself depends on callers' sentinel/generation logic, which is outside this file; the channel preserves FIFO order for valid sequences.

## Suggestions (not bugs)
1. Assert internal preconditions that are currently only comments: `channel_grow` requires `count == length` (growing an empty queue with `loc_insert == loc_remove != 0` breaks the sanity invariant — verified in the model simulation below), `channel_shrink` requires `count <= length/4` and `length >= 2`, `channel_remove_locked` requires `count > 0`. Benefit: catches future caller/helper misuse at the exact boundary. Risk/effort: negligible, debug-only.
2. Document the contract in `channel.h`: `object_size` must equal the packet `sizeof`, put/await objects must not alias storage inside the queue (grow `realloc` would invalidate a source pointer into the old queue; shrink could overwrite an in-queue destination), packets are shallow-copied so ownership of embedded pointers transfers, `channel_clear` drops packets without releasing embedded resources (only safe for plain packets such as the checked work/ping queues — result packets owning heap data must be drained with `channel_try_await`), `channel_size` is a stale snapshot, and destroy requires quiescence (F3). Benefit: prevents the aliasing/ownership/clear mistakes the `void*` API cannot type-check. Risk/effort: comments only.
3. Make `channel_put` take `const void*` and consider renaming/documenting `channel_size` as a count snapshot. Benefit: const-correctness at call sites, fewer size-vs-capacity misreadings. Risk/effort: trivial signature change, all callers pass mutable objects today.
4. Add typed wrapper macros/inline helpers per queue (packet type baked in) or at least a create-time size check against the expected type at call sites. Benefit: eliminates silent packet-size mismatch OOB read/write through the `void*`+`object_size` API. Risk/effort: small boilerplate per queue; no runtime cost.
5. Consider shrinking toward `initial_length` on `channel_clear` when `length` is far above it (with hysteresis), since clear currently retains peak capacity indefinitely and remove-driven shrink only halves once per removal, so a cleared/emptied queue can retain at least half its peak. Benefit: returns memory after bursts (e.g. ping stop). Risk/effort: extra `realloc` on a path that often immediately refills (chunk rebuild clear-then-refill), so make it opt-in or thresholded, not unconditional.
6. Distinguish `channel_create` failure causes (overflow vs `malloc` vs pthread init) via `errno`-style out-param or logging at the failure site. Benefit: startup OOM diagnosis; current callers only know "could not allocate". Risk/effort: minor API/log change.

## Cross-file checks
- Grep across `/mnt/data/game_src_audit/src` for exact symbols `struct channel`, `CHECK_ALLOCATION_ERROR`, `channel_create`, `channel_put`, `channel_await`, `channel_try_await`, `channel_clear`, `channel_destroy`, `channel_size` to find the struct definition, macro, and all call sites (chunk/map/ping queues); no other file was read whole.
- `src/channel.h:1-55` — struct fields, pthread/stdbool/stddef includes, API declarations and absence of contract comments (F1-F3, S2).
- `src/common.h:1-60` and `src/common.h:180-210` — locate `CHECK_ALLOCATION_ERROR` definition at lines 204-208 (log + `exit(1)`), used at `channel.c:169` (S1).
- `src/chunk.c:160-275` — chunk queue creation failure exits (169-173) and deinit clear + per-worker sentinel + join + try-await drain + destroy (243-269) (F2/F3 mitigation).
- `src/map.c:755-810` — map queue creation failure exits (763-767), stop-worker clear+sentinel+join (781-795), deinit size+await drain after join and destroy (797-808) (F1/F2/F3).
- `src/ping.c:60-145` — ping create failure returns uninitialized-flagged (70-73), destroy on socket/thread init failure (82, 113), deinit clear+sentinel+join+destroy (120-142) (F2/F3).
- `src/ping.c:180-215`, `src/map.c:635-665`, `src/chunk.c:500-530` — consumer patterns: size-snapshot drain with `channel_await` (ping 191-194, map 645-649) vs blocking worker await (chunk 514) (F1).
- `src/ping.c:212-260` — socket poll/retry code runs after the drain loop, confirming a blocked drain stalls polling (F1).
- `src/chunk.c:1560-1600` — `chunk_rebuild_all` clear-then-refill of work queue; `src/ping.c:300-318` — `ping_stop` clear with no sentinel (F1, Suggestion 5).
- Packet struct definitions via grep snippets: `src/chunk.c:98-105` (work packet), `src/chunk.c:132-139` (result packet owns `minimap_data`/tesselator), `src/map.c:309-311` (work packet), `src/map.c:331-341` (collapsing result), `src/ping.h:26-31` (ping entry) — ownership/shallow-copy and packet-size reasoning (S4, Suggestion 2).
- Grep for `chunk_deinit`/`map_deinit`/`chunk_init`/`map_init` call sites and for `NDEBUG`/`log_fatal` under `src/` (excluding lodepng); `src/log.h:33` is the `log_fatal` macro. No `NDEBUG` definition found in that grep (S2).

## Coverage statement
- Read every line of `src/channel.c` (1-223) in one numbered dump (223 lines, 6347 bytes), then re-checked each block above against that numbering; coverage table tiles lines 1-223 contiguously with no gaps.
- Verified ring logic beyond reading: mirrored grow/shrink/put/remove/clear exactly in a Python model and ran randomized sequences against a deque model for initial lengths 1,2,3,4,5,6,7,8,15,16,17,64,100 (300 trials x 2000 ops each, sanity invariant checked per op) — all passed, including odd initial lengths and clear; the same model showed grow-on-empty breaks the invariant, supporting Suggestion 1. This is a model of the code as read, not execution of the C binary.
- Could NOT verify: no C compiler is available in this environment (`cc`/`gcc`/`clang`/`tcc` all absent), so the actual C file was not compiled or run under ASan/TSan, pthread error/EBUSY behavior (S3) and build flags/`NDEBUG` outside `src/` (S2) were not confirmed, caller bounds on queue growth (S1) and frame-time impact (S4) were not profiled, and `log_fatal`/atexit behavior during the fatal-OOM exit was not traced beyond the macro definition.

## Verification pass 1
- Source lines re-read: 223; findings checked: 7 (F1-F3, S1-S4); corrections: None; false positives removed/downgraded: None; missed findings added: None; coverage fixes: None (table tiles 1-223 contiguously, blank separator lines included in adjacent blocks).
- Independent re-check: re-derived grow/shrink relocation for full, wrapped, non-wrapped, empty (including equal indices), `loc_insert == new length` on shrink, odd initial lengths, overflow guards, and shrink-`realloc`-failure retention; no additional memory/OOB/overflow/stuck-state bug found beyond F1-F3/S1-S4 and the existing suggestions. Cross-file grep verified the ping size-snapshot drain (`ping.c:191-194`) racing `ping_stop` clear (`ping.c:317`), map/chunk create-failure and clear/sentinel/join/destroy patterns, `CHECK_ALLOCATION_ERROR` log+`exit(1)` at `common.h:204-208`, `channel.h` declarations, initial capacities (chunk `CHUNKS_PER_DIM*CHUNKS_PER_DIM`, map 16, ping 64), and no `NDEBUG` under `src/`.
- Remaining unverified: actual C compilation/runtime (ASan/TSan, pthread EBUSY/error behavior), build flags outside `src/`, queue-growth bounds and frame-time impact (S1/S4), and caller details outside the grep contexts above (exact deinit guards, packet ownership, ping socket-poll span).
