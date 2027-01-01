# Audit: src/smoke_ext_store.h
- Lines/bytes: 50 lines, 1912 bytes. Role: contract header for the store: 38-item wire catalogue, category enum, five accessors (count, item, lazy KV6 thumb, cosmetic dress model, owned tier). No bodies/globals; risk is in stated/omitted contracts plus the `short price` field.
- Verdict: LOW. Guarded, self-contained, forward-declares `kv6_t`. One confirmed Low finding (F4, price wrap); the rest are underspecified contracts, retained as suspected. Implementation/caller spot-checked via grep only.

## Block-by-block coverage
| Lines | Block/function | What it does | Verdict/finding IDs |
|---|---|---|---|
| 1-6 | File comment | 38 wire-indexed items; shelf shows weapon tiers; pak labels, server prices override | OK; motivates F4, S2 |
| 7-10 | Guard + `SMOKE_STORE_CATALOG 38` | Include guard; catalogue size macro | OK; Suggestion 3 |
| 11-17 | `enum smoke_store_category` | GUNS/PERKS/CORE = 0/1/2, CATEGORIES=3 sentinel | OK; unused as field type (S3) |
| 18-26 | `struct smoke_store_item` | sku ptr, name[64], desc[192], uchar category, short price, uchar shown | F4, S2, S3 |
| 27-29 | `smoke_ext_store_count/item` | Count + indexed accessor, undocumented | S5 |
| 30-36 | `struct kv6_t;` + `smoke_ext_store_thumb` | Lazy thumbnail on first draw; NULL cases documented, OOB index not | S5, S6, S4 |
| 37-42 | `smoke_ext_store_dress` | Highest owned tier model, gun 0-4 rifle/SMG/shotgun/spade/grenade; NULL documented | S6, S7 |
| 43-48 | `smoke_ext_store_tier` | Tier rung; 0=none named, -1=no store heard; drives clip/reserve | S7 |
| 49-50 | Blank + `#endif` | Closes guard | OK |

## Confirmed bugs
### [F4] (promoted from S1) `short price` wraps on pak-supplied prices — Severity: Low; Category: overflow / untrusted file input
- Location: 5, 24: `short price; /* the pak's own word, the server may say another */`.
- Evidence: the wrap source is the pak, not the wire: `smoke_ext_store.c:145: it->price = (short)atoi(price);` (pak `items.txt` price field, unclamped), and `:171` copies the built-in card price. Server prices never enter this field — `hud.c:2711-2714` overrides at lookup from a separate `store->priced[k].price`, falling back to `it->price`.
- Why wrong/trigger: a pak line with price 40000 (or any value >32767 or negative) wraps through the cast (40000 -> -25536); the card then shows a negative/wrong fallback price whenever the server has not priced that index. Local pak content and display-only impact keep this Low (not Medium, and not a server-charge mismatch as first reported).
- Fix: `int price;` (38 items; struct stays ~272 B class, cost noise) or clamp the assignment to [0,32767] in the implementation and state the range in the header.

## Suspected issues / needs runtime test
### [S2] name/desc termination, sku non-NULL invariants unstated in header — Severity: Low (suspected, documentation only); Category: string safety
- Location: 20-22: `const char* sku; char name[64]; char desc[192];`. Labels are pak/file-controlled (line 4).
- Verified safe in implementation: `store_copy` (`smoke_ext_store.c:103-106`) caps `len = cap-1` and writes `dst[len]='\0'`; it fills name/desc both at init (`:166-169`) and on pak reword (`:139-141`), and `sku` is assigned from the static card table (`:165`). So no termination bug is evidenced; only the header fails to guarantee NUL termination within 64/192, truncation behaviour, or sku non-NULL, which `%s`/`strcmp` consumers (e.g. building `/buy <sku>`) must take on faith.
- Fix: document the verified invariants in the header (Suggestion 5). No runtime test needed for termination.

### [S3] category/shown bare `unsigned char` — Severity: Low (suspected); Category: range validation
- Location: 23, 25 vs enum 12-17: `unsigned char category; /* the shelf the wire stands it on */`.
- Verified local-only: category/shown are assigned solely from the static card table (`smoke_ext_store.c:170,172`), never from packet data, so the wire-driven `category >= 3` shelf-index OOB first hypothesised is disproven. `shown` is consumed as a boolean (`hud.c:2875`). What remains is a type-safety nit: the field type does not enforce the enum range or `shown` in {0,1}.
- Fix: `enum smoke_store_category category;`, `_Bool shown;` if layout allows.

### [S4] Lazy load in draw; dress/tier call cost undocumented — Severity: Low (suspected); Category: frame hitch/hot path
- Location: 33-36: thumb `loaded lazily...the first time the window draws its square` -> first store open synchronously loads every shown card's KV6 in render path; hitch scales with shown tiers/storage speed. Failures are cached (`thumb_tried[]`, `smoke_ext_store.c:84,224-225`), so repeat draws do not reload.
- `dress/tier` called from player/weapon paths (`player.c:2584-2621`, `weapon.c:61,162,208,263,302,314`), plausibly per frame/shot, with no caching/cost guarantee in header.
- Test: profile first-open frame; inspect dress/tier bodies for caching. Fix: preload on store-state arrival; document O(1) cached lookups.

### [S5] (downgraded from F1) `item`/`thumb` OOB return + count/catalogue relation undocumented — Severity: Low (suspected); Category: API contract
- Location: 10, 28-29, 36. Evidence: `const struct smoke_store_item* smoke_ext_store_item(int index);` with no comment, unlike dress/tier which document NULL/-1; thumb documents NULL for no-model but not for an OOB index.
- Why it is only suspected: implementation bounds-checks thumb (`smoke_ext_store.c:220-221`) and item (body from `:209`), `count()` returns the macro (`:205-206`), and every current `item` caller NULL-checks (`hud.c:2714 it ? it->price : 0`, `:2766 if(it)`, `:2875 if(!it || !it->shown)`). No unchecked dereference exists; the earlier null-deref trigger is withdrawn. `count()` also has no callers in the tree (grep hits are only its definition/declaration), so the count/catalogue relation is currently load-bearing for nobody.
- Fix: document `/* NULL outside [0,SMOKE_STORE_CATALOG); count()==SMOKE_STORE_CATALOG */` on item and thumb, or drop `count()`.

### [S6] (downgraded from F2) Borrowed `kv6_t*` ownership/mutability/lifetime unstated — Severity: Low (suspected); Category: API contract / memory
- Location: 36, 42. Evidence: non-const `struct kv6_t* smoke_ext_store_thumb/dress(...)`, no ownership note; contrast const item accessor (29).
- Why it is only suspected: thumbnails sit in a static cache (`smoke_ext_store.c:83: static struct kv6_t store_thumbs[SMOKE_STORE_CATALOG];`, returned as `&store_thumbs[index]` at `:233`); the returned pointer must not be freed/mutated, and validity across pak reload is unstated. No caller currently frees/mutates (callers pass it to renderers: `hud.c:2901-2903`, `player.c:2584-2621`), so this is latent double-free/cache-corruption on first such refactor, not a present bug.
- Fix: return `const struct kv6_t*` if renderers allow, else `/* borrowed; do not free/mutate */`.

### [S7] (downgraded from F3) Gun domain only in dress comment; `tier` invalid-gun result and tier range unspecified; magic numbers — Severity: Low (suspected); Category: API contract / gameplay mapping
- Location: 38-42 (domain), 48 (none). Evidence: dress documents `gun: 0 rifle...4 grenade`; `int smoke_ext_store_tier(int gun);` documents only 0/-1 results, not the maximum tier or the out-of-range-gun return.
- Why it is only suspected: `weapon.c:61` passes `players[local_player_id].weapon` straight to `tier()`, so correctness silently requires the weapon enum to match 0-2 and never yield >=3 (or tier to handle it) — written nowhere. Literals `tier(4)` (`hud.c:4932`, `main.c:1318`), `dress(0..4)` (`player.c:2584-2621`) make transpositions compile cleanly. Mitigating: weapon stat paths guard both tier and gun (`weapon.c:163,209,264,303,315: tier >= 1 && tier <= 4 && gun >= 0 && gun <= 2`), and `tier(4)` callers test `>= 1`, so the documented -1 is not used as an index there; no present wrong-stat or OOB path is evidenced (tier/dress bodies beyond their entry lines unread).
- Trigger/effect if it bites: weapon-enum reorder/addition -> wrong clip/reserve ladder or cosmetic, or OOB table index inside implementation if unchecked.
- Fix: `enum smoke_store_gun{...}` 0-4, state tier's out-of-range return and maximum tier, note required weapon-enum alignment.

## Gameplay / physics / feel risks
No physics. Gameplay: S7 (wrong tier stats/cosmetic, hypothetical), F4 (wrong fallback displayed price), S4 (hitch). Documented -1 vs 0 split (45-46) enables stock fallback; verified consumers guard it (`weapon.c` tier/gun range checks, `hud.c:4932`/`main.c:1318` `>= 1` tests) rather than indexing with -1.

## Suggestions (not bugs)
1. `extern "C"` guards — C++-includable; trivial, current includers all `.c`.
2. `<stdint.h>` types (`int32_t price`, `uint8_t category/shown`) — explicit widths, addresses F4/S3 root; internal struct only.
3. `enum { SMOKE_STORE_CATALOG = 38 };` instead of macro — debugger-visible, still an ICE for arrays.
4. Named gun enum (S7) — kills magic literals at 10+ call sites; mechanical.
5. Struct invariant block (sku lifetime, termination, ranges) — makes F4/S2/S3 decidable from header.

## Cross-file checks
Batched greps over `src/` for exported symbols and implementation fields; matching lines only, no other file read whole:
- `smoke_ext_store.c:83-84` `store_thumbs`/`thumb_tried`; `:103-106` `store_copy` termination; `:139-145` pak reword + unclamped `(short)atoi` price; `:163-172` init from card table (sku/name/desc/category/price/shown).
- `smoke_ext_store.c:205-206` count returns macro; `:209` item, `:219-221` thumb bounds-check, `:233` returns `&store_thumbs[index]`; `:284-286` tier and `:431-433` dress consult store state (bodies beyond entry unread).
- `hud.c:2711-2714` server price override + NULL-checked item; `:2764-2766`, `:2873-2875` NULL-checked item; `:2901-2903` thumb render; `:4932` `tier(4)`. `player.c:2584,2599,2604,2609,2621` dress literals. `weapon.c:61,162,208,263,302,314` tier, with guards at `:163,209,264,303,315`. `main.c:1318` `tier(4)`. No `count()` callers.
- Arithmetic: struct 272 B x86-64 (8+64+192+1+pad+2+1+tail pad), which is already the minimum for its payload (268 B rounded to 8-byte alignment) — field reordering cannot shrink it. Short range +-32767 (F4).

## Coverage statement
Read all 50 lines numbered; table tiles 1-EOF, no gaps. Verified by grep: caller NULL-checks, string termination, category/shown provenance, price assignment source, count relation/callers, -1 guards. Not verified: tier/dress bodies beyond entry lines (gun bounds-check, caching), weapon-enum numbering, `weapon.c:61` downstream handling, category consumers, threading.

## Verification pass 1
- Source lines re-read: 50; findings checked: 7 (F1-F3, S1-S4); corrections: (1) header role now lists count among the five accessors; (2) F1 unchecked-deref trigger withdrawn — all item callers NULL-check, count() has no callers, thumb OOB folded in; (3) F2/F3 reclassified latent/hypothetical, weapon tier/gun guards recorded; (4) S1 price source corrected server/wire -> pak items.txt `(short)atoi` at smoke_ext_store.c:145, server prices shown to override separately in hud.c, severity Medium -> Low; (5) S2 termination verified safe via store_copy, Medium -> Low documentation-only; (6) S3 wire-category OOB disproven (static-table assignment only); (7) gameplay -1 handling verified guarded instead of unverified; (8) padding-reorder suggestion removed as impossible (272 B already minimal) and suggestions renumbered; (9) cross-file/coverage references updated to match renumbered findings.
- False positives removed/downgraded: F1, F2, F3 as confirmed bugs — downgraded to suspected S5, S6, S7 (contract gaps retained); S2/S3 hazard mechanisms disproven and downgraded in place.
- Missed findings added: none as new IDs (thumb OOB return and tier maximum-range gaps folded into S5/S7).
- Coverage fixes: none needed — table already tiled 1-50 contiguously; only finding-ID references in the table updated.
- Promoted: S1 -> F4 confirmed Low. Downgraded: F1->S5, F2->S6, F3->S7, S2 Medium->Low.
- Remaining unverified: tier/dress implementation bodies beyond entry lines (invalid-gun handling, caching cost), weapon-enum numbering vs gun domain, weapon.c:61 downstream, category consumers, threading.
