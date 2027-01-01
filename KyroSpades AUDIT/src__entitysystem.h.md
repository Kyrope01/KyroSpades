# Audit: src/entitysystem.h
- Lines/bytes: 54 lines, 2130 bytes. Role: public interface for a type-erased, growable contiguous entity array (`buffer`/`count`/`length`/`object_size`) with create/destroy/add/iterate, used for grenades, particles, tracers, sound sources, and map collapsing structures. Overall risk: **Low** — the header is self-contained and correctly prototyped, but it documents almost none of its contract, and several semantics (callback return, lifecycle, failure, threading) are traps that the implementation punishes with leaks, crashes, or silent entity loss.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-19 | Blank line + GPL license | Provenance only | OK |
| 20-26 | Include guard `ENTITY_SYSTEM_H`, `<stddef.h>`, `<stdbool.h>` | Self-contained for `size_t`/`bool` | OK; guard name generic (Sug. 6), no `extern "C"` (S3) |
| 27-39 | Threading NOTE comment | Claims main-thread-only use, mutex removed as dead weight | F4 |
| 40-45 | `struct entity_system` | Public mutable `void* buffer; size_t count, length, object_size;` | F5, F6; `count` vs `length` meaning undocumented (F1/F2) |
| 46-48 | `entitysys_create` / `entitysys_destroy` prototypes | Lifecycle entry points, both `void` | F2, F3 |
| 49-50 | `entitysys_add` prototype | Append one type-erased object by value | F2, F3, F5, F6 |
| 51-52 | `entitysys_iterate` prototype | Visit each object via `bool` callback | F1, S1 |
| 53-54 | Blank + `#endif` | Closes guard | OK |

## Confirmed bugs
### [F1] Callback/iteration contract is entirely undocumented: `true` deletes, swap-remove, no early exit, pointer lifetime and reentrancy unspecified — Severity: Low; Category: API contract / logic
- Location: line 52 (also 40-45).
- Evidence: `void entitysys_iterate(struct entity_system* es, void* user, bool (*callback)(void* object, void* user));` — no comment anywhere in the header.
- Why wrong: The implementation (entitysystem.c:48-61) treats a `true` return as "remove this element", fills the hole with the *last* element (`memcpy(obj, ... (es->count - 1) ...)`), decrements `count`, and rechecks the swapped-in element. Nothing in the header says this, that iteration order/identity is therefore unstable, that there is **no way to stop iteration early without deleting the current element**, that the `object` pointer is only valid during the callback (invalidated by removal, by a growing `entitysys_add` realloc, or by destroy), or that callbacks must not add/destroy/re-iterate the same system. Likewise line 50 does not forbid `object` pointing *into* `es->buffer`; if that add triggers growth, realloc frees the source before the copy (entitysystem.c:73-80), a use-after-free read.
- Trigger/specific case: A maintainer writes a search callback returning `true` for "found, stop" (the natural reading) and silently deletes the found entity; or stores `object` pointers across frames; or spawns a particle from a particle-update callback.
- In-game/runtime effect: Entities vanishing on lookup, stale-pointer corruption, render/update order churn from swap-remove, possible UAF.
- Suggested fix: Document in the header, e.g. `/* callback returns true to REMOVE object (swap-with-last, order not preserved, swapped element rechecked); no early-exit; object valid only during callback; callback must not add/destroy/iterate es. entitysys_add copies object_size bytes; object must not alias es->buffer. */` Better, replace `bool` with an enum `{ES_KEEP, ES_REMOVE, ES_STOP}`.

### [F2] Lifecycle/preconditions undocumented; foreseeable misuse leaks or crashes (assert-only checks) — Severity: Low; Category: crash/memory, API contract
- Location: lines 47-52.
- Evidence: bare prototypes, e.g. `void entitysys_create(struct entity_system* es, size_t object_size, size_t initial_size);` — no statement that `es`/`object`/`callback` must be non-NULL, `object_size > 0`, `initial_size > 0` *and is an element count, not bytes*, that create must not be called on a live system, or that add/iterate require a created (not zeroed/destroyed) system.
- Why wrong: Implementation enforces these only via `assert` (entitysystem.c:29, 49, 65), which vanishes under `NDEBUG`, after which NULL derefs follow. Create-on-live overwrites `es->buffer` without freeing (entitysystem.c:31-38): leak, and the old `count` is silently reset. Add-after-destroy/never-created is worse: destroy memsets the struct to 0 (entitysystem.c:45), so add computes `SIZE_MAX / es->object_size` with `object_size == 0` (entitysystem.c:71): integer division by zero, a hard crash. Conversely destroy *is* NULL- and double-call-safe (entitysystem.c:43-45), but the header doesn't say so, inviting inconsistent defensive code.
- Trigger/specific case: Re-create on map reload without destroy; add during shutdown after destroy; `initial_size` passed as bytes.
- In-game/runtime effect: Leak per reload, crash on shutdown-ordering bugs, wildly over-allocated buffer if bytes/count confused.
- Suggested fix: Document preconditions and state machine (`zeroed -> create -> add/iterate -> destroy -> zeroed`), rename `initial_size` to `initial_capacity_elements`, and ideally make create free/ignore a live buffer and add early-return when `object_size == 0` instead of dividing by it.

### [F3] `void` returns make allocation failure indistinguishable and entity loss silent — Severity: Low; Category: ignored errors
- Location: lines 47, 50.
- Evidence: `void entitysys_create(...)`, `void entitysys_add(struct entity_system* es, void* object);`
- Why wrong: On allocation failure create leaves `length == 0` (entitysystem.c:35-39) and add simply returns, dropping the object (entitysystem.c:71-75). The signature gives callers no way to know. Dropping a particle under OOM is fine graceful degradation; silently dropping a grenade or a map-collapsing structure changes gameplay/physics with no log.
- Trigger/specific case: OOM/fragmentation at create or at a growth realloc during heavy particle/grenade load.
- In-game/runtime effect: Missing grenades/debris/sounds, no diagnostic trail.
- Suggested fix: Return `bool` from create/add (callers may ignore it for particles), or at minimum document "add may silently drop on OOM; create failure leaves a valid empty system that retries growth on first add" — the latter retry behaviour is also currently undocumented.

### [F4] Threading NOTE's central premise is false: the instances are not file-local — Severity: Low; Category: documentation / thread-safety reasoning
- Location: lines 27-39.
- Evidence: "Every instance ... is a file-local global that is never declared `extern` in a header, so no other translation unit ... can ever reach these entitysys_* calls."
- Why wrong: The actual definitions have external linkage — `struct entity_system grenades;` (grenade.c:41), likewise `map_collapsing_structures` (map.c:343), `particles` (particle.c:42), `sound_sources` (sound.c:155), `tracers` (tracer.c:37); none is `static`. Any TU can `extern` declare them, and any TU can include this header and call the functions; main-thread-only is a convention this header does nothing to enforce (no thread-id assert). The conclusion (mutex unneeded) may still hold, but the stated proof does not, and the comment itself names "map collapse physics" as a worker thread while map.c owns one of these systems — exactly the pairing that needs verification, not assertion. Verification: that pairing is in fact safe by channel handoff — the worker (`falling_blocks_worker`, map.c:719-728) only `channel_put`s its result and never touches the entity system, while `map_collapsing_update` (map.c:644-656) receives it and does the add/iterate — so the conclusion holds for map, but the comment's stated proof does not.
- Trigger/specific case: Future worker-thread feature touches e.g. `map_collapsing_structures` trusting this comment's reasoning in reverse, racing `buffer`/`count` realloc vs iterate: heap corruption.
- In-game/runtime effect: None today on evidence seen; latent race if the convention is broken.
- Suggested fix: Make the five definitions `static` (making the comment true), correct the comment, and/or add a debug-build main-thread assert in create/add/iterate.

### [F5] Public mutable invariant fields + type-unsafe, non-const `void*` add — Severity: Low; Category: encapsulation / memory safety
- Location: lines 40-45, 50.
- Evidence: `void* buffer; size_t count; size_t length; size_t object_size;` all writable by every includer; `void entitysys_add(struct entity_system* es, void* object);`
- Why wrong: Nothing ties the type passed to add to the `object_size` given at create: a smaller struct is over-read by the `memcpy` of `object_size` bytes (entitysystem.c:80), a larger one silently truncated. Any includer can set `count > length` or shrink `object_size`, turning iterate/add into OOB access. `object` is not `const void*` although it is only read, forcing const-discarding casts for const sources. Field names compound this: `length` is capacity and `count` is occupancy (entitysystem.c:32-38), the opposite of many readers' guess, and the header never says which is which — yet with no count/clear/reserve accessor, direct field access is the only way to query or reset a system.
- Trigger/specific case: Copy-pasted add of the wrong struct type between the five near-identical systems; `es.length = 0` intended as "clear" actually destroys capacity bookkeeping while `count` stays nonzero.
- In-game/runtime effect: OOB read/write, corrupted entities, crashes far from the mistake.
- Suggested fix: Rename `length` to `capacity` (or document loudly), make `object` `const void*`, add `entitysys_count`/`entitysys_clear` accessors, and consider typed wrapper macros per system (e.g. `grenades_add(struct Grenade)`) to restore type checking.

### [F6] No ownership/destructor contract, and owning elements leak when add silently drops them — Severity: Low; Category: leaks / API contract
- Location: lines 47-52 (promoted from former S3: element types now inspected).
- Evidence: No destructor hook or ownership statement in the header. `struct map_collapsing` owns a `HashTable voxels`, a display list and a tesselator (map.c:331-340) and needs `map_collapsing_release` (map.c:773-779); `struct Sound_source` owns OpenAL source/filter handles (sound.c:144-153).
- Why wrong: Add shallow-copies bytes, so ownership implicitly transfers only if the element is actually stored. Current removal/destroy paths compensate manually (falling_blocks_update releases before returning `true`, map.c:621-632; deinit releases each element before destroy, map.c:804-806), but a failed add (F3) is silent: at map.c:648-653 the caller hands over `res` received from the result channel and never releases it if the growth realloc fails, and likewise the OpenAL handles in the `Sound_source` added at sound.c:727 are never freed on a dropped add.
- Trigger/specific case: Realloc failure when `count >= length` during a collapse-result drain or sound start under memory pressure.
- In-game/runtime effect: Leaked hash table/mesh/display list or OpenAL voices per dropped element; repeated OOM drops accumulate.
- Suggested fix: Return `bool` from `entitysys_add` so callers can release the element on failure, and document ownership transfer plus the manual-release-before-removal/destroy obligation (or add a destructor callback).

## Suspected issues / needs runtime test
### [S1] Existing callbacks may re-enter the same system (add during iterate) — Severity: Medium (suspected); Category: reentrancy/UAF
- Location: line 52 contract gap (F1); call sites particle.c:257/561, grenade.c:438, map.c:656, tracer.c:196, sound.c:892.
- Why suspected: Update callbacks are the natural place to spawn more of the same entity (particles especially; particle.c has 10 add sites). If a callback adds to the system being iterated and growth reallocs, the loop continues on the new buffer and will also visit newly appended elements — potentially cascading spawns within one frame — and any pointer the callback kept is dangling. No direct `entitysys_add` site lies inside any callback body (add-site list vs callback definitions), but indirect re-entry via helper calls was not exhaustively traced.
- How to test: Inspect each iterate callback for same-system add/destroy; run debug build under ASan with heavy particle emission forcing growth mid-iterate.

### [S2] Over-aligned element types unsupported — Severity: Low (suspected); Category: alignment
- Location: lines 40-52.
- Why suspected: The ownership half of the former S3 is confirmed as F6. Remaining: buffer comes from `malloc` (entitysystem.c:36), guaranteeing only fundamental alignment, so an `_Alignas`-over-aligned element type would be misaligned. No such element type was found among the inspected owners, so this is latent only.
- How to test: Check element type definitions for `_Alignas`/alignment requirements above `alignof(max_align_t)`.

### [S3] No `extern "C"` guard for C++ inclusion — Severity: Low (suspected); Category: portability
- Location: lines 21-54.
- Why suspected: If any C++ TU ever includes this header, declarations get C++ linkage and fail to link against the C implementation. All six current includers found are `.c` files, so this is latent only.
- How to test: `grep -r entitysystem.h` over any C++ sources; or just add the standard `#ifdef __cplusplus` guard prophylactically.

## Gameplay / physics / feel risks
- Swap-remove order churn (F1): particle/tracer/sound iteration order changes whenever one expires, which can visibly alter alpha-blend layering and which sound gets stolen first — subtle flicker/priority jitter rather than a crash.
- Silent OOM drops (F3): grenades or collapsing-structure debris disappearing under memory pressure, with no log to explain it.
- No early-exit iteration (F1) is an API limitation only on current evidence: particle.c:760 `particle_crumb_is` is a delete-all-matching-crumbs pass that must scan the whole array anyway, and sound.c:472-486 `sound_steal_visit` must scan all sources to find the farthest; no current search caller is harmed, but a future one cannot stop early without deleting.
- Spawn-during-update cascade (S1): if present, frame-time spikes and denser-than-intended particle bursts when growth/appends are visited in the same pass.

## Suggestions (not bugs)
1. Add a compact contract comment block covering F1/F2/F3 semantics. Benefit: removes most traps at zero runtime cost. Risk/effort: trivial.
2. Rename `length`→`capacity`, `initial_size`→`initial_capacity`; add `entitysys_count`/`entitysys_clear`/`entitysys_reserve`. Benefit: self-documenting, fewer direct field writes. Effort: small — `length` is referenced only in entitysystem.h/.c (no external `.length` accesses); direct `.count`/`.buffer` accesses exist in map.c, particle.c and sound.c if accessors replace those.
3. Return `bool` from create/add. Benefit: callers that care (grenade, map) can log/react; others may ignore. Effort: small; check `-Wunused-result` settings.
4. Make the five system definitions `static` and correct the threading NOTE; optionally a debug main-thread assert. Benefit: comment becomes true, symbols leave the global namespace. Effort: trivial, unless something secretly externs them (linker will say).
5. `const void*` for add's object; typed per-system wrapper macros. Benefit: const-correctness and compile-time type/size checking. Effort: small.
6. Rename include guard to something project-unique (e.g. `KYROSPADES_ENTITYSYSTEM_H`) and add `extern "C"` guards. Benefit: avoids collision with any other `ENTITY_SYSTEM_H` and C++ link surprises. Effort: trivial.

## Cross-file checks
- src/entitysystem.c:28-81 (whole implementation, 81 lines) — consulted to determine the actual contract behind each prototype: assert-only preconditions, OOM behaviour, swap-remove callback semantics, destroy zeroing, add growth/aliasing. Findings F1-F3, F5 rest on this.
- Symbol grep over src/ for `entitysys_create/destroy/add/iterate`, `entity_system`, `entitysystem.h`: 5 systems (grenade.c:41, map.c:343, particle.c:42, sound.c:155, tracer.c:37 — all non-`static`, basis for F4); create call sites pass element counts (32/256/`PLAYERS_MAX`) with matching `sizeof` types; 13 iterate and 14 add call sites (10 of the adds in particle.c). Map worker verified: falling_blocks_worker (map.c:719-728) hands results over via channel and never touches the entity system; map_collapsing_update (map.c:644-656) does the add/iterate. Owning element types and their manual-release paths checked for F6. Indirect callback re-entry via helpers not exhaustively traced (S1).

## Coverage statement
Read all 54 lines of src/entitysystem.h (2130 bytes) with line numbers, plus the cross-file snippets above. Not verified: indirect re-entry from iterate callbacks via helper calls, element-type alignment requirements, and runtime behaviour under OOM or sanitizers. Map-collapse threading and owning element types were verified in pass 1 (see F4/F6). No claim is made about those beyond the labelled suspected items.

## Verification pass 1
- Source lines re-read: 54; findings checked: 9 (F1-F5, S1-S4); corrections: (1) F1 severity Medium->Low (latent contract trap, all current callbacks already encode delete-on-true); (2) F2 severity Medium->Low and overall risk Medium-low->Low (no reachable current misuse trigger); (3) F4 updated with verified map channel handoff and former S2 removed as disproved; (4) former S3 ownership slice promoted to F6, alignment remainder renumbered S2, former S4 renumbered S3; (5) add call-site count 13->14; (6) gameplay bullet corrected: particle_crumb_is is delete-all, not a harmed search use; (7) Suggestion 2 rename scope corrected (length only in entitysystem.h/.c); (8) S1 narrowed: no direct entitysys_add inside any callback body.
- False positives removed/downgraded: former S2 (map-collapse worker touching map_collapsing_structures) removed — worker only channel_puts results (map.c:719-728), add/iterate are in map_collapsing_update (map.c:644-656); F1/F2 downgraded in severity (not removed).
- Missed findings added: none separate; F6 added by promotion from former S3.
- Coverage fixes: none to line ranges (table already tiles 1-54 contiguously); finding-ID references in coverage/cross-file/coverage-statement updated for renumbering.
- Remaining unverified: indirect callback re-entry via helpers (S1), over-aligned element types (S2), runtime OOM/sanitizer behaviour, historical mutex-overhead claim in the threading NOTE.
