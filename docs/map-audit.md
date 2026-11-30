# Map review (build lines and the collapse worker)

## Fixed

- **Right-click line building works in every direction again.** `map_cube_line()`
  walks the protocol-space line between the drag anchor and the cursor. Its
  callers all use protocol coordinates — `hud.c` passes `(x, z, 63-y)` for the
  drag preview and the release handler, and `network.c`'s `read_PacketBlockLine()`
  passes the packet's `(sx, sy, sz)` where `sy` is horizontal and `sz` is
  height. Commit `575ca62` ("bug fixes") swapped the two non-x axis bounds:
  the height axis was checked against `map_size_z` (512) and the horizontal
  axis against `map_size_y` (64). Because the horizontal coordinate is the
  map's depth (0..511) and the height is only 0..63, any line that stepped in
  the horizontal direction was cut off at its first step once the anchor sat
  beyond `y == 64` — which is most of the map. A north/south drag produced one
  block, a diagonal produced one or two, and only an east/west or vertical
  drag produced the whole line. The server had built the full line, but the
  client applied only the truncated part of the echoed `PacketBlockLine`, so
  the blocks simply did not appear. The bounds are restored: height against
  `map_size_y`, horizontal against `map_size_z`. The stock prediction and the
  "not enough blocks" preview now count the real line length again.
- **The falling-blocks worker no longer deadlocks the game.** Commit
  `575ca62` also made `map_update_physics_sub()` hold `map_read_lock()` for
  the whole flood fill, and it ran `ht_iterate(..., falling_blocks_pivot)`
  *before* releasing it. `falling_blocks_pivot()` calls `map_set()`, and
  `map_set()` takes `pthread_rwlock_wrlock()` on the same lock. A thread
  cannot upgrade its own read lock to a write lock, so the worker blocked
  forever while still holding the read lock; the main thread's next
  `map_set()` — placing or destroying a block, or applying a server block
  packet — then blocked on the write lock and the client froze for good.
  The freeze was "random" because it needs a collapse to start the flood
  fill: destroy a block under a floating structure and the next block
  change froze the game. The read lock is now released as soon as the flood
  fill is done, before the pivot pass writes anything and before the mesh is
  built.

## Tests

- `tests/map_cube_line_test.py` compiles the real `map_cube_line()` out of
  `src/map.c` and walks lines along x, y and z, in both directions, plus
  diagonals and the exact `(x, z, 63-y)` transform the drag builder uses. It
  checks the point count, the endpoint, 6-connected contiguity and the map
  bounds, and pins the two axis bounds in the source so they cannot be
  swapped again.
- `tests/map_collapse_lock_test.py` extracts the real
  `map_update_physics_sub()` and `falling_blocks_pivot()` from `src/map.c`,
  runs them against a real `pthread_rwlock` on a floating 2x2x2 cube, and
  requires the collapse to finish (the harness arms an alarm, so a deadlock
  fails the test instead of hanging it). It also pins the lock ordering: the
  read lock must be released before the `map_set()` write pass.

## Qualifications

- The line is a 6-connected staircase: the walker moves one cell per step, so
  a line from `(10,300,10)` to `(20,310,20)` is 31 cells, not 11. That is the
  inherited pyspades/AoS `cube_line` behaviour and it is what the server
  builds, so the client's local application and its stock prediction agree
  with the server.
- The flood fill and the write pass are no longer one atomic section: a block
  changed on the main thread between them can still be removed by the
  collapse. That window existed before `575ca62` as well (the old code took
  the lock per probe), and closing it would need a map snapshot.
- The read lock is still held for the duration of the flood fill, so a large
  collapse can delay a concurrent `map_set()` on the main thread. That is a
  stall, not a deadlock, and it is bounded by the size of the collapsing
  structure.
