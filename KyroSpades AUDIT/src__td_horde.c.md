# Audit: src/td_horde.c
- Lines/bytes: 2059 lines, 59249 bytes. Role: server-side horde brain for a 512x512x64 voxel map: builds standing-surface Dijkstra fields (legs/dig/hunt/veto) from the core, scouts/ranks spawn anchors, places waves, runs prep/wave/intermission/victory/defeat phases, and answers next-step/route/build-veto queries. Overall risk: **Medium-High** — no obvious in-bounds memory corruption on the happy path (bounds checks are generally careful), but lifecycle/null derefs, stale-field veto decisions after map edits, and several path-advice inconsistencies can crash the host or silently break waves/sealing rules.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-24 | License/intro comment | Port provenance | OK |
| 25-67 | Includes, macros, all static state | Columns, surfaces, 4 dist fields, heap, phase/wave/anchors/pending/RNG | F1, F12 |
| 68-85 | `h_rand`, `h_bits01`, `h_cell` | xorshift64*, [0,1) double, cell index | OK; S6 |
| 86-118 | `td_horde_config_default` | Default core/spawns/prices/timings | OK |
| 119-162 | `h_fill_surfaces`, surf count, `h_surface`, ground | Lazy per-column standable surfaces (headroom 3) | F1, F2, S5 |
| 163-212 | `td_horde_stand_floor`, dig reads, column/solid | Clearing-checked floor; raw column access | F1, F2 |
| 213-253 | `h_best_state`, `h_best_dig_state`, `h_near_state` | Best/nearest reached surface in a cell | F1 |
| 254-324 | Heap grow/push/pop | Binary heap over (dist,state) | S1 |
| 325-558 | `h_held_out`, `h_flood` | Dijkstra over surfaces; core/hunt seeding; dig vs legs prices; wall-shy | F2, F3, F16, S1, S8 |
| 559-612 | `h_reach_spawn`, `h_recompute` | Spawn-ring reachability; invalidate surfaces, reflood legs+dig | F2, perf Sugg.1 |
| 613-671 | distance reads, near-core, `h_cross_price` | Field queries; per-crossing price | F1, F3 |
| 672-743 | `td_horde_next_step` | Greedy downhill step + straight-line fallback | F4, F5, S6 |
| 744-857 | hunt step/follow/reach | Same greedy step on hunt field; reflood on move/refresh | F1, F2, F5, F16 |
| 858-931 | `td_horde_next_step_foot` | Foot-z-aware variant returning tz | F4, F5 |
| 932-971 | `td_horde_next_dig_step` | Downhill step on dig field | S7 |
| 972-1063 | `td_horde_trace_route`, `td_horde_trace_dig` | Greedy downhill route traces | S2, S6, S7 |
| 1064-1117 | `td_horde_can_build`, `can_build_line` | Build veto: reflood with column(s) held out | F1, F2, F6, S9 |
| 1118-1184 | `h_roam` | Random ring spawn centres by sector | OK |
| 1185-1234 | `h_draw_lot` | Named-pool front selection by lot, cached per wave | F10 |
| 1235-1453 | `h_scout_pass`, `h_scout` | Ring scan for anchors, frontier/named pick, ranking by traced arrival | F10, F15, S2 |
| 1454-1657 | `h_place_wave` | Clearing search on route, birthplace rings, pending spawn schedule | F9, F15, S2, S3 |
| 1658-1730 | `h_begin_wave`, `td_horde_tick`, `td_horde_take_due` | Phase machine, safety deadline, due-spawn drain | F12, S3 |
| 1731-1807 | killed/core-damaged/clear-wave/fronts/ranked/pool/anchor | Host event counters and front queries | F10, F13 |
| 1808-1849 | wave target/points/pack/zombies | Wave-size arithmetic | F14 |
| 1850-1923 | State getters, ball/hold, spawn site, phase-left | Host reads; core-max-hp upgrade | F13 |
| 1924-2059 | start/stop/map-edit/move-core/set-scale/restart | Allocation, column load, lifecycle | F1, F2, F12, F14, F16 |

## Confirmed bugs
### [F1] Public API dereferences freed/never-allocated fields before start/after stop — Severity: High; Category: crash/null-deref/lifecycle; Location: 144-151, 169-190, 201-205, 616-639, 672-743, 832-845, 859-970, 1067-1117, 2046-2059
Evidence: `if(h_surf_n[i] < 0)` (148), `return h_cols[h_cell(x, y)];` (204), `h_flood(h_veto_dist, x, y, ...)` (1072), `h_recompute();` in restart (2058) — none check `h_on`/NULL, unlike `td_horde_tick` (1678), `td_horde_map_edit` (2014) and `td_horde_hunt_reach` (853, explicitly checks `h_hunt_dist == NULL`). `td_horde_stop` (1989-2011) frees and NULLs every array.
Why wrong: the guard pattern exists in-file, so unguarded entry points are inconsistent, not a documented precondition enforced anywhere in this file.
Trigger: call `td_horde_ground/column/distance/next_step/can_build/hunt_follow/restart` before a successful `td_horde_start`, after `td_horde_stop`, or after a failed start (malloc/load failure paths 1940-1954 call stop). Cross-file grep shows some callers guard with `td_horde_running()` (can_build at td_server.c:5083) but others shown without an obvious guard in the hit line (ground 6601, hunt_follow 9721).
Effect: null deref crash of the server process. Relatedly `td_horde_take_due` (1717) has no `h_on` check and will still dispense pending spawns after stop.
Suggested fix: at top of each public entry, `if(!h_on) return <neutral>;` (0/-1/UNREACHABLE); make restart a no-op when stopped; clear pending in stop.

### [F2] Map edits/core moves leave surface cache, scout anchors and hunt field stale — veto decides on old geometry — Severity: High; Category: stale state/logic; Location: 2013-2037, 600-612, 1067-1117, 1445-1453, 832-857
Evidence: `td_horde_map_edit` updates `h_cols` and only sets `h_dirty = 1;` (2023); it does not reset `h_surf_n[cell]` nor `h_scouted`. `td_horde_surf_count` returns the cached count if `>= 0` (148-150). Tick only recomputes when `now - h_field_at >= h_cfg.field_period` (1680, default 2.0s).
Why wrong: `td_horde_can_build[_line]` floods *immediately* (1072/1110) but the flood reads surfaces via the stale cache, so a just-placed/removed block that created/destroyed a floor is invisible to the veto; only wall-shy column bits are fresh. Likewise `h_scout` (1446) recomputes only if dirty — but if `h_scouted` is still 1, tick/place never call scout until the periodic recompute clears it (608), so anchors/ranks/lot describe the pre-edit map. `h_recompute` only stales `h_hunt_at` (611); `td_horde_hunt_step` never checks freshness, so hunters follow the old hunt field on new geometry until a `hunt_follow` actually refloods (a same-cell follow within `TD_H_HUNT_REFRESH` after an edit, before any recompute, does not).
Trigger: place/remove a floor-forming block, then within `field_period` place a sealing block (veto reads old surfaces), or start a wave (anchors stale), or move the core (2030-2037, same pattern).
Effect: players can seal the last route in (veto fail-open on stale data) or be falsely vetoed; waves spawn at anchors that no longer exist/are buried; hunters path through new walls.
Suggested fix: in map_edit, invalidate that column (`h_surf_n[cell] = -1`) at minimum, and clear `h_scouted`; for the veto either force `h_recompute()` when dirty before flooding or invalidate all surfaces. Clear/refresh hunt field validity flag checked by hunt_step/reach.

### [F3] `h_cross_price` does not reproduce the flood's price, despite the comment claiming it does — Severity: Medium; Category: pathfinding logic; Location: 537-547 vs 653-670, 682-701
Evidence: flood prices landing shoulders `td_horde_column(nx, ny + 1)` with `room = ... << (z2 - TD_H_STAND_HEAD)` (540-542) plus a free core-stair level (`lvl = 0`, 518-530). `h_cross_price` uses `room = ... << (z - TD_H_STAND_HEAD)` (662, source z, not nz), callers pass the *current* cell's side columns (`side_ax = td_horde_column(x, y + 1)`, 682), and there is no core-stair exemption.
Why wrong: comment at 650-652 says "the same arithmetic the flood priced". With LEVEL_SHY=8/WALL_SHY=2 (header), score `nd + price` (699) can exceed `here` for the true predecessor, and `if(here >= 0 && score > here) continue;` (700) then rejects every optimal step — most reliably on the final ±1 stair into a named core layer, where the flood charged 0 level-shy but the step advice charges 8.
Trigger: zombie on a 1-block stair at/above `core_top_z`, or beside walls where source/landing shoulders differ.
Effect: `bx < 0` fallback (straight-line, F5) or a worse neighbour wins; zombies mill at the core stair/walls instead of taking the priced route. Same defect in hunt_step and next_step_foot (shared helper).
Suggested fix: pass landing cell + nz into h_cross_price, compute shoulders from (nx,ny) exactly as 541-542, and replicate the core-stair `lvl=0` rule.

### [F4] `td_horde_next_step_foot` returns success without writing `*tz` on fallback paths; step APIs deref output pointers unchecked — Severity: Medium; Category: uninitialized output/null-deref; Location: 859-931 (910-924), 672, 753, 933
Evidence: fallback branches set `*tx`/`*ty` and `return 1;` (911-913, 916-918, 921-923) but never `*tz`; only the main path sets `*tz = bz;` (929). No function checks `tx/ty/tz` for NULL before writing (724, 806, 911, 965), unlike trace (977) and take_due (1719).
Trigger: off-field zombie (here unreachable / all scores rejected per F3) taking the straight-line fallback; caller reads its `tz` variable.
Effect: caller steers/places by a stale or uninitialized z (whatever the previous call left), causing wrong-height movement/digging; NULL out-pointer crashes.
Suggested fix: set `*tz` in fallback (e.g. surface z of target cell or current z) and `if(!tx||!ty||!tz) return 0;` in all four step functions.

### [F5] Straight-line fallback is asymmetric, ignores height, and steps sideways when aligned — Severity: Medium; Category: gameplay/pathfinding; Location: 711-738, 794-820, 899-925 (three copies)
Evidence: `int sx = ax >= ay ? ... : 0; int sy = sx == 0 ? ... : 0;` then primary try, then `if(sy != 0 && ...)` (dead when sx was primary), then alternate only `if(sx != 0 && td_horde_surf_count(x, y + (cy > y ? 1 : -1)) > 0)`. Only `surf_count > 0` is checked — no dz/climb limit.
Why wrong: (a) if the y-axis is primary and blocked, the x alternate is never tried (third branch requires sx!=0); (b) if `cy == y` and x is blocked, it steps to `y-1` — away from the target row for no reason; (c) "terrain permitting" (712) is not enforced: a neighbour whose only surface is a 30-block cliff/drop qualifies.
Effect: off-field zombies/hunters get permanently stuck against walls in one orientation but not the other, or press into cliffs/fall into pits instead of waiting/digging.
Suggested fix: try both axis steps in dominance order with a dz check against current surface; skip the sideways step when the other axis delta is 0.

### [F6] `td_horde_can_build_line` silently truncates lines over 1024 cells and fails open for the whole line if any cell is off-map — Severity: Medium; Category: veto bypass; Location: 1080-1117
Evidence: `int32_t held[512 * 2];` and loop `for(i = 0; i < n && hn < 1024; ++i)` (1086) — cells past 1024 are simply not held out, with no error; the cap is on pre-dedup entries, so >1024 entries with duplicates can drop later unique cells even when the unique set fits. `if(xs[i] < 0 || ...) return 1;` (1087-1088) approves the entire line if any single entry is off-map, even if the rest seal the town.
Trigger: a long wall line (>1024 blocks, plausible with line-build tools on a 512-wide map) whose sealing segment is at the end; or a line partially clipped off-map.
Effect: the anti-seal veto is bypassed exactly for large constructions.
Suggested fix: if `n > 1024`, either chunk/heap-allocate the held set or return 0 (fail closed); skip off-map entries instead of approving all, and only fail open if nothing remains.



### [F9] Wave birthplace index uses global spawn index, so only the first front's leader gets the site centre — Severity: Low; Category: gameplay logic; Location: 1491-1492, 1631-1641
Evidence: `mi = 1 + (i - 1) % (nm - 1);` where `i` counts all spawns across fronts (corner = rank[i % ranks]). Comment: "the leader takes the site itself; the rest fill the clearing around it, never piling on the leader" (1629-1630).
Why wrong: with ranks>1, front 2's first zombie has i=1 → mi=1, never the centre; front 1's second zombie (i=ranks) may repeat a ring slot before the ring is exhausted. Distribution is skewed per front.
Effect: cosmetic/tactical: some fronts spawn leaderless/off-centre, duplicates stack earlier than intended.
Suggested fix: track a per-corner counter array and compute mi from that.

### [F10] Named-pool lot is cached by wave number only; ranked/front queries mix lot and rank inconsistently — Severity: Low; Category: stale state/API; Location: 1189-1234, 1760-1789
Evidence: `if(h_lot_wave == target_wave) return;` (1190) — map edits, re-scouts, restart (wave resets to 0, lot_wave not reset at 2046-2059) all reuse the old draw. `td_horde_fronts(wave)` ignores `wave` for named pools (1761-1768). `td_horde_ranked_corner` falls back to `h_rank[rank]` when `rank >= h_lot_n` (1786-1788), which can duplicate a corner already returned from the lot.
Effect: after restart/edit, fronts may be drawn from anchors that are now invalid (`h_place_wave` breaks on first unanchored lot entry, 1480, shrinking the wave), and route painting can draw the same front twice (callers cycle `ranked_corner(k % pool)` at td_server.c:6719/9510, so ranks at/past `h_lot_n` are reachable).
Suggested fix: invalidate lot on recompute/restart/roam (`h_lot_wave = -1`); ranked_corner return -1 beyond lot for named pools.


### [F12] Start leaves prep unarmed; restart/stop leave stale run state — Severity: Low; Category: state machine; Location: 1973-1985, 1989-2011, 2046-2059, 1685-1690
Evidence: start sets `h_phase_until = 0.0; /* unarmed: the host's restart(now) arms the prep */` (1983), but tick in PREP does `if(now >= h_phase_until) h_begin_wave(now);` (1688) — any tick with now>=0 before restart starts wave 1 with no prep. Restart does not reset `h_placed`, `h_lot_wave/h_lot_n`, roam centres, hunt target, or anchors; stop resets none of phase/wave/hp/pending/anchors, so getters/fronts/phase_left report the dead run (and take_due still dispenses, F1). Start also leaves previous anchors visible to fronts/corner_anchor until first scout.
Effect: skipped prep if host ticks before restart; HUD/route queries show previous game's fronts/placed count after restart/stop.
Suggested fix: add an `h_armed` flag (or phase_until = +inf) until restart; centralise a reset-run-state helper used by start/stop/restart.

### [F13] Core HP bounds are not maintained — Severity: Low; Category: logic/overflow; Location: 1737-1745, 1872-1879, 1701
Evidence: `h_core_hp = h_core_hp - amount;` only clamped below at 0 — negative amount (heal; cross-file caller td_server.c:4331 passes `-heal`) can raise HP above `h_cfg.core_hp`, and the intermission mend then clamps it back down to max (1701), silently deleting the overheal. `td_horde_add_core_max_hp` with negative amount can drive `h_core_hp` to 0 without entering DEFEAT (1876-1878 vs 1741-1744). `amount == INT_MIN` makes the subtraction itself UB; `h_cfg.core_hp += amount` can overflow.
Effect: overheal behaves inconsistently; 0-HP-but-not-defeated state; UB only for extreme host inputs.
Suggested fix: clamp heal to max (or document overheal and make mend preserve it), route hp<=0 through the defeat transition, saturate additions.

### [F14] Config and wave arithmetic are unvalidated — Severity: Low; Category: input validation/overflow; Location: 1927-1986, 1811-1849, 2042-2044
Evidence: start copies `*cfg` unchecked: core/spawn coordinates, `core_hp`, durations, `spawn_interval`, `field_period`, `wave_scale` can be negative/NaN/huge. `t = 75 + 20 * (w - 10); t = t * scale / 100;` (1819-1822) overflows int for very large wave/scale (set_wave_scale accepts any int). NaN `prep_seconds` makes `now >= h_phase_until` permanently false (stuck in prep); negative `field_period` refloods on the first tick after each edit (dirty then clears); negative spawn_interval schedules the whole wave in the past.
Effect: stuck phases, instant waves, per-tick full-map Dijkstra (perf), UB on overflow — all host-config dependent, hence Low.
Suggested fix: clamp/sanitise cfg in start (finite, ranges), saturate wave_target using int64.

### [F15] Scout anchor floor need not be the reached floor — Severity: Low; Category: pathfinding/spawn logic; Location: 1269-1305, 1340-1363, 1504-1508
Evidence: a candidate passes if *any* surface is reached (`stands` scan, 1272-1278) and is scored by the minimum dist over all surfaces (1343-1345), but its recorded floor `g` is the top surface (`td_horde_ground`, 1281) or, when `ask >= 0`, the surface nearest the asked layer (1286-1295) — neither checks that specific surface's dist. `h_anchor_z[c] = rungs_g[i]` (1353/1362), and for named pools `h_place_wave` spawns at that `h_anchor_z` (1504-1505).
Why wrong: the named branch comment promises "the first reached cell at the asked layer" (1347-1349); a cell reached only on its roof (or only in a cave) satisfies the code while the asked/ground floor is sealed.
Trigger: named spawn centre near a multi-level building whose roof is walkable but whose asked ground floor is walled off (or vice versa).
Effect: the front spawns on a sealed/wrong floor and may be stuck or dig from inside, while ranking/trace (which use the best reached surface) report the front as arriving.
Suggested fix: track the surface index that produced `g`, require `fld[cell*TD_H_SURF + k] >= 0` for that surface, and score `d` from that surface.

### [F16] Hunt flood is aborted by an out-of-bounds core, and `td_horde_move_core` does not validate — Severity: Low; Category: stale/empty field, input validation; Location: 355-365, 832-845, 2030-2037
Evidence: `h_flood` clears `dist`, then returns if the core is out of bounds or held out (362-365) *before* the hunt-seeding branch (371-394), even though a hunt flood's seed is the named person, not the core. `td_horde_move_core` stores any x/y/top_z unchecked (2033-2035); start likewise copies core coords unchecked (F14).
Why wrong: hunt reach/step should depend on the hunted person's cell; an invalid/moved core silently wipes the hunt field instead of only the core fields.
Trigger: host moves the core off-map (or starts with an off-map core), then calls `td_horde_hunt_follow` with a valid person cell.
Effect: `h_hunt_dist` is all UNREACHABLE, `td_horde_hunt_reach` returns -1 everywhere and hunters fall back to straight-line pressing (F5) instead of routing around walls.
Suggested fix: apply the core bounds/held-out early return only to core-seeded floods, and bounds-check `td_horde_move_core`.

## Suspected issues / needs runtime test
### [S1] Heap push failure silently drops Dijkstra nodes — Severity: Medium (suspected); Location: 256-297
Evidence: `if(h_heap_n >= h_heap_cap && !h_heap_grow()) return;` (281); grow doubles with signed `h_heap_cap * 2` (257, overflow UB before the `cap <= h_heap_cap` check at extreme cap). Test: run under memory pressure / fault-injected realloc; field becomes partially unreachable with no signal, veto then fails open via 1075. Fix: propagate an error flag from flood; check overflow before doubling.
### [S2] 4096-cell trace cap truncates long routes used for ranking/placement — Severity: Low (suspected); Location: 1378, 1468, 982, 1029
Evidence: scout/place trace into `trace[4096]`/`road[4096]` on a 512x512 map; a winding route easily exceeds 4096 steps, so scout's `end` (1398) is mid-route and `a_arrives = end <= 1` (1415) mis-ranks the front, and place_wave only searches the first 4096 road cells for a clearing. Test: maze map with >4096-step route; compare ranking vs uncapped trace. (`end == -1` is not expected for an anchored anchor, whose trace has n>=1.)
### [S3] Wave with no anchored front auto-clears and advances toward victory — Severity: Medium (suspected); Location: 1475-1491, 1694-1704, 1889-1891
Evidence: ranks==0 → pending 0 → `td_horde_wave_cleared()` true next tick → intermission/victory, core never threatened (boss waves with ball_now>0 intentionally place 0, 1475, and rely on h_hold). Test: fully sealed map, dig disabled; observe waves ticking by. May be intended fail-open; confirm design intent.
### [S4] All state is unguarded globals; lazy surface fill mutates caches — Severity: Low (suspected); Location: 37-67, 144-151, 366
Evidence: single shared heap reset per flood (366), surf cache filled on read. Any concurrent/re-entrant call (e.g. veto from a network thread while tick floods) races. Test: confirm host threading model; if single-threaded, document it in the header.
### [S5] Only the top 4 surfaces per column exist to the horde — Severity: Low (suspected); Location: 121-142, header TD_H_SURF=4
Evidence: `if(++n == TD_H_SURF) break;` scanning z from top; a 5th floor (deep cave under stacked buildings) is invisible to fields, ground, stand_floor and seeding. Test: 5-level stacked structure; check whether core/spawn on the 5th level is reachable. May be an accepted port limit.
### [S6] Step advice uses best floor, not the walker's floor; trace picks lowest nd, not lowest nd+price — Severity: Low (suspected); Location: 679-681, 762-764, 991-1010
Evidence: next_step/hunt_step take `h_best_state` surface as footing, but neither API receives a z (the foot variant exists for the core field; there is no hunt foot variant), so this is an API limitation rather than a coding error there; trace_route minimises neighbour nd ignoring crossing price. On multi-level buildings a zombie on a lower floor gets advice priced from another floor, and traced routes can zigzag. Test: two-storey building, zombie below; compare next_step vs next_step_foot choices.

### [S7] Dig step/trace minimises nd ignoring crossing price — Severity: Low (suspected, downgraded from F7); Location: 933-970, 1021-1063
Evidence: `td_horde_next_dig_step` picks any neighbour with `nd < here` (953) with no dz test (computed `z` is `(void)z;` at 968); `td_horde_trace_dig` likewise lacks the dz check `td_horde_trace_route` has (1001-1003). However TD_H_FALL=63 and surfaces lie at z 3..63, so the dig flood's `dz > TD_H_FALL` rejection (507) can never fire, and tall climbs/drops are dig-priced (512-514) — i.e. presumably diggable — so an "uncrossable" step is not proven from this file. Residual risk: a neighbour cheap via another route but separated by an expensive discontinuity is chosen over a flat neighbour with slightly higher nd. Test: confirm host dig-movement limits at a tall face; fix by preferring lowest `nd + dig-crossing-price`.
### [S8] Flood seeding grants distance 1 to every surface of core/hunt neighbours — Severity: Low (suspected, downgraded from F8); Location: 381-394 (hunt), 417-430 (core, unnamed top)
Evidence: neighbour loops seed `dist[base + m] = 1;` for all surfaces m with no dz comparison. But this is deliberate per the comments (367-370 hunt: every neighbour surface joins at one; 396-399 core floors and the cells beside them), `td_horde_hunt_follow` receives no z, an unnamed core top has no named layer, and even the named-core branch allows `dz <= TD_H_FALL` (443), i.e. the ground far below a marker tower — so the original "check was considered and omitted" framing does not hold. Residual risk: a neighbour basement/cave surface near no seed surface still becomes distance 1 and the field floods underground from it, satisfying veto reachability and gathering hunters under a roof. Test: core/person on a roof over a sealed cave in the neighbour column; a real fix needs the actual seed z from the host (restricting to surfaces near *a* seed surface still seeds a basement when the seed column itself has one), so this is a design decision.
### [S9] `td_horde_can_build` is z-insensitive, so non-obstructing blocks may be falsely vetoed — Severity: Low (suspected); Location: 1067-1078
Evidence: z is used only for bounds (1070); the flood holds out the whole column (1072), so a block well above headroom or below the floor in the last corridor column is vetoed exactly like a doorway block. Against this, `can_build_line` is column-based by API design, suggesting a deliberate column anti-seal rule. Test: confirm design intent by placing a ceiling block over the last route; fix by modelling whether the candidate voxel obstructs a reached surface's headroom, or document the column rule and drop z (see Suggestion 1).

## Gameplay / physics / feel risks
No physics/integration in this file (host moves bodies); risks are pathing feel: F3+F5 (milling at stairs/walls, orientation-dependent stuck), S7 (diggers sent at expensive discontinuities), S8 (horde gathering underground), F9 (leaderless fronts), S3 (empty waves on sealed maps), S6 (wrong-floor advice). Spawn timing is global-index based (`now + i*spawn_interval`, 1639), so later fronts start later rather than all fronts trickling simultaneously — verify intended.

## Suggestions (not bugs)
1. Veto cost: `can_build` ignores z except bounds (1070) yet runs a full 1M-state flood per call; cross-file caller calls it twice per placement (td_server.c:5083-5084, hz-1 and hz-2) for identical results. Cache by (x,y,field generation) or expose that z is irrelevant. Benefit: removes 2 full Dijkstras per block place; risk: cache invalidation must key on edits.
2. Scout level sort: insertion sort per ring (1315-1322) over up to 1590 ring candidates (cap 1600 at 1300) x 200 rings x 10 corners; z is 0..63, so a counting histogram is O(nr+64). Benefit: scout after every recompute stops being a hitch risk on descending-height terrain.
3. `td_horde_take_due` shifts the pending array per spawn (1724-1725), O(n^2) for 250; keep a head index. Small, safe.
4. Deduplicate the three copies of greedy-step+fallback (672/753/859) into one helper parameterised by field/target/foot-z; F3/F4/F5 each exist in triplicate and fixes will drift.
5. Seed RNG with more than `time(NULL)` seconds (1958): two starts in the same second deal identical roam/lot. Mix in a counter/pid/monotonic clock.
6. `h_recompute` always floods both legs and dig fields (605-606) even when dig is disabled or no digger exists; skip dig flood when `!h_cfg.dig`, provided dig-distance/dig-step readers are also gated on dig being enabled. Halves recompute cost in that mode.

## Cross-file checks
- td_horde.h defines (grep): TD_H_W/H=512, D=64, SITES=10, SURF=4, WALK_CLIMB=2, WALK_DROP=5, STAND_HEAD=3, FALL=63, DIG_PENALTY=6, LEVEL_SHY=8, JUMP_SHY=5, WALL_SHY=2, SPAWN_SEARCH=200, ROAM_MARGIN=16, ROAM_PULL=64, ROOM_HALF=2, MAX_ZOMBIES=250, HUNT_REFRESH=1.0 — used to judge shifts, prices (F3), ring sizes (Sugg.2) and state count (512*512*4=1,048,576).
- td_server.c call sites (grep, hit lines only): can_build guarded by running() at 5083/10876/11316 but called twice per placement; on_core_damaged(-heal) at 4331 (negative amount is intentional healing, F13); trace buffers 4096 at 2995/9222 (S2); hunt_follow/ground/next_step_foot/distance_at call sites listed without visible guards (F1 severity); restart at 2222, start/stop at 11703/11568+.
- No other files read; caller-side guards beyond the hit lines were not verified.

## Coverage statement
Read lines 1-1600 and 1601-2059 (all 2059 lines) from numbered output; one batched cross-file grep for header constants and call sites as listed above. Not verified: td_horde.h contract text beyond defines/prototypes in grep hits, caller-side locking/guards/order of start-restart-tick in td_server.c, reference XRspades behaviour for parity claims, and any runtime behaviour (all findings are static). Vendored/ported code noted at lines 20-23; audited as integrated code.

## Verification pass 1
- Source lines re-read: 2059; findings checked: 20 (F1-F14, S1-S6); corrections: 15 — (1) removed F11, (2) downgraded/rewrote F7 as S7, (3) downgraded/rewrote F8 as S8, (4) F2 hunt-reflood wording, (5) F6 pre-dedup truncation note, (6) F10 ranked_corner caller evidence (td_server.c:6719/9510), (7) F14 field_period wording, (8) S2 end==-1 note, (9) S6 no-z API clarification, (10) Suggestion 2 candidate count 1590/cap 1600, (11) Suggestion 6 dig-reader caveat, (12) added F15, (13) added F16, (14) added S9, (15) coverage-table finding-ID updates.
- False positives removed/downgraded: F11 removed (z grows downward, so the larger-z level picked by `run_n >= best_n` at 1329 *is* the lower ground the comment at 1312 promises); F7 downgraded to S7 (TD_H_FALL=63 makes dz>TD_H_FALL impossible for surfaces at z 3..63, and tall dig crossings are priced, not forbidden); F8 downgraded to S8 (all-surface neighbour seeding is deliberate per comments 367-370/396-399, hunt_follow has no z, and the named branch at 443 allows drops to TD_H_FALL).
- Missed findings added: F15 (scout anchor floor need not be the reached floor), F16 (hunt flood aborted by out-of-bounds core; move_core unvalidated), S9 (can_build z-insensitive false veto, suspected).
- Coverage fixes: none to ranges — the table already tiles 1..2059 contiguously with block ranges matching the source; only finding IDs in the 325-558, 744-857, 932-971, 972-1063, 1064-1117, 1235-1453, 1454-1657 and 1924-2059 rows were updated for the removals/downgrades/additions above. Header risk/counts remain consistent (no numeric counts stated; Medium-High still supported by F1/F2).
- Remaining unverified: caller-side guards/order beyond the grep hit lines (one batched grep of td_horde.h constants/prototypes and td_server.c call sites for clear_wave/balls_standing/restart/hunt_follow/ground/can_build_line/fronts/ranked_corner; balls_standing is refreshed immediately before tick at td_server.c:9475-9476, so clear_wave not resetting h_hold was not raised), header contract text beyond sampled defines/prototypes, host threading model (S4), design intent for S3/S5/S7/S8/S9, XRspades parity, and all runtime behaviour.
