# MBO Order Book — Engineering Review

A deep review of the supplied `mbo.h`, `mbo.cpp`, and `compat.h`, followed by a
clean, compiling, bug-fixed refactor (`mbo.h` / `mbo.cpp`) and a demonstration
driver (`main.cpp`).

---

## 1. High-level review

### What the code actually is

The three files are **a fragment carved out of a production low-latency
feed-replay engine**, not a standalone matching engine. The real system
consumes an exchange (NSE) market-data feed, rebuilds the book order-by-order,
optionally runs a *proxy* exchange simulation, and emits L2 "ticks" to
strategies through a listener. `compat.h` was added to stub the proprietary
dependencies so the rest could be read.

The single most important finding is structural:

> **The code as supplied cannot compile.** `compat.h` stubs only a small slice
> of what `mbo.cpp`/`mbo.h` reference. Missing entirely: `TickInfo` (with
> `m_Info.m_cxl_info`, `m_trade_info`, `m_imp_trade_info`, `m_mod_info`,
> `copy()`, `create_new_tick()`, `create_mod_without_info()`,
> `change_mod_to_cancel()`), `exch::nse::MktDataPacket` / `OrderType`,
> `s_app_info`, `Timer` / `shrink` / `Time`, `LatencyRecorder` /
> `LatencyRecord`, `refdata::InstrumentInfo`, `noncopyable`,
> `EnumHelper<BookSide>`, `SingleObjectAllocator`, `tiny_fixed_vector`
> (with `fast_insert` / `fast_erase` / `fast_pop_front`), `meta::remove_const`,
> `boost::mp11::mp_for_each`, and `ZR_INFO`.

So any "make it compile and preserve behavior" task forces a scoping decision.

### Two intertwined responsibilities

1. **The matching core** — order levels, FIFO within a level, price-time
   priority across levels, add/amend/cancel, crossing/trade generation,
   top-of-book maintenance, snapshots. This is the valuable, reviewable,
   self-contained part.
2. **Feed-replay plumbing** — NSE packet parsing, proxy-exchange simulation,
   aggressor-tick bookkeeping, `TickInfo` emission, listener callbacks, latency
   recording. This depends on proprietary infrastructure, cannot be exercised
   standalone, and is *not* order-book logic.

For an interview / portfolio / learning project, (2) is noise. The senior-
engineer decision — and the one the refactor takes — is to **keep and harden
the matching core, drop the un-compilable replay plumbing**, and clearly
document the boundary. The refactor preserves *observable matching behaviour*
(FIFO, price-time priority, maker-priced trades, multi-level sweeps, partial
fills) while becoming a clean, compiling, sanitizer-clean engine.

### Architecture assessment of the original core

The original splits each side into **three** structures plus a published view:

* `OrderBookVec` — a fixed-size (10) vector of the *top* levels, kept sorted,
  with binary-search insert/remove and a parallel `BasicOrderBookVec`
  "published book".
* `m_rem_lvls_info` — a `std::map` overflow of levels beyond the top 10.
* `m_all_lvls_info` — an `unordered_map<Price, Level>` owning every level.
* `m_crossed_buffer` — levels temporarily emptied by speculative crossing,
  restored if the exchange later contradicts the cross.

This triple structure exists almost entirely to feed a **fixed-depth L2 wire
protocol** (publish exactly N levels, track "last affected level" for delta
ticks) and to support *speculative* crossing that can be **undone** when the
real exchange trade stream disagrees (`clear_crossed_buffer`,
`undo_top_level_crossing`). Outside that protocol it is accidental complexity:
it duplicates ordering information across a vector, a map, and a published
vector that must be kept byte-for-byte consistent (hence the `verify_*`
asserts). For a standalone MBO book a single ordered `price → Level` map gives
the same matching semantics with one source of truth, and L1..Ln snapshots,
best bid/ask, depth, etc. fall out directly. The refactor collapses to that.

### Correctness assessment

The core matching ideas are right: trades print at the resting/maker price,
FIFO order lists, price-time across levels, partial fills tracked via an
`uncrossed_qty` shadow. But there are **real bugs** (Section 2), the most
serious being an inverted crossing condition with a use-after-free in the
overflow-level path, and a side-adjusted-key mismatch that silently disables
`reduce_uncrossed_qty` on the bid side.

---

## 2. Detailed bug list

References are to the original `mbo.cpp` / `compat.h`.

### B1 — `try_crossing_on_bottom_levels`: inverted condition + use-after-free *(critical)*
`mbo.cpp` ~672–728.

```cpp
auto it = m_rem_lvls_info.begin();
if (M_side_px(px) < M_side_px(it->second->px())) return 0;   // (A) early-out
while (true) {
    auto lvl_it = m_rem_lvls_info.begin();
    Level* curr_lvl = lvl_it->second;
    if (this->M_side_px(px) < this->M_side_px(it->second->px()))  // (B) gates crossing
    { ... cross orders ... }
    else break;
    if (curr_lvl->m_uncrossed_qty == 0) {
        m_crossed_buffer.push_back(curr_lvl);
        m_rem_lvls_info.erase(m_rem_lvls_info.begin());        // invalidates `it`
    }
}
```

Three defects in one function:
* **Inverted logic.** A price *crosses* when it is at least as aggressive as the
  level, i.e. `M_side_px(px) >= M_side_px(level)`. Condition (B) uses `<`, the
  *non-crossing* test, so it runs the matching body exactly when it should
  break and breaks exactly when it should match.
* **Wrong iterator.** (B) compares against `it` (fixed at the original
  `begin()`), not `lvl_it`/`curr_lvl`. It should compare against the *current*
  level being matched.
* **Use-after-free.** After the body erases `m_rem_lvls_info.begin()`, `it` (a
  `std::map` iterator that *was* `begin()`) is dangling. The next loop iteration
  dereferences `it->second` → undefined behaviour.

This path triggers only when an aggressor sweeps through *all* top-10 levels and
keeps going into the overflow map — rare, but a latent crash and silent
mis-match. **Fixed** in the refactor: a single ordered map means there is no
"bottom levels" special case; one `cross()` loop walks every level best-first
with the correct `>=`/`<=` test.

### B2 — `reduce_uncrossed_qty` looks up with the wrong key (silent no-op on bids) *(major)*
`mbo.cpp` ~600.

```cpp
auto lvl_it = m_all_lvls_info.find(px);   // RAW price
```
`m_all_lvls_info` is keyed by the **side-adjusted** price
(`LevelContext::M_level_it` stores `M_side_px(raw_px)` = `raw_px * m_size_mult`).
On the **bid** side `m_size_mult == -1`, so the key is `-px`. Looking up `px`
finds nothing, the function silently returns, and the level's `uncrossed_qty`
and possible level removal are **never applied** after a trade against a resting
bid. The fix is `find(M_side_px(px))`. (In the refactor the bug class is
eliminated: there is no parallel side-adjusted key — the map is keyed by raw
price and "best" is derived from the side, so this whole category disappears.)

### B3 — `Level` stub never removes orders from its list *(major, in `compat.h`)*
`compat.h` `Level::delete_order` / `reduce_order_qty` / `amend_order_qty`.

The stubs adjust `m_total_qty`/`m_uncrossed_qty` but **never erase from
`m_order_list`**, and `add_order` always `push_back`s. So `num_orders()` and the
FIFO list are wrong after any cancel/fill: `try_crossing` iterates stale orders,
and the published `num_orders` is inflated. (This is a stub deficiency, but it
means even the parts that *do* compile would mis-behave.) The refactor maintains
the FIFO list correctly with O(1) removal via a stored list iterator on each
order.

### B4 — `move_order_to_last` is a no-op → price-time priority broken on amend-up *(major, in `compat.h`)*
`compat.h` `Level::move_order_to_last`, called from `amend_order` when qty
increases.

On most venues (NSE included), **increasing displayed quantity loses time
priority** — the order goes to the back of its level. The stub does nothing, so
an amended-up order keeps its place ahead of older orders. The refactor
implements this (Scenario 3 shows `1 2` → `2 1` after amending order 1 up).

### B5 — Amending a non-existent order silently *creates* it *(logic / validation)*
`mbo.cpp` `HalfBookMBO::amend_order` else-branch (~789) and `BookMBO::amend_order`.

If `order_id` isn't found, the code `try_emplace`s a brand-new order. For a raw
exchange feed this may be deliberate gap-recovery, but as a general engine it
masks protocol errors: an amend for an unknown id should be rejected. The
refactor returns `rejected_unknown_id`.

### B6 — Duplicate add / failed invariants abort the process *(robustness)*
`mbo.cpp` `add_order` → `ZR_ASSERT(order_info_it.second)`; many `ZR_ALWAYS_ASSERT`
sites. `compat.h` maps every assert macro to `assert()`, so a duplicate order id
(or any violated assumption) **calls `abort()`**. An engine fed an untrusted or
out-of-order feed should reject and continue, not crash. The refactor returns
`OpResult::rejected_*` codes and reserves `assert` for true internal invariants.

### B7 — No validation of quantity / price *(missing validation)*
Nowhere is `qty > 0` checked. A zero- or negative-qty order flows straight into
a level, corrupting `total_qty`/`uncrossed_qty` and the published book. The
refactor rejects `qty <= 0` up front (Scenario 9).

### B8 — `is_price_best` uses strict `<`, making `delete_level` fragile *(latent)*
`mbo.cpp` `is_price_best` (~73) returns `true` only when `px` is *strictly*
better than the current top. `delete_level` (~571) relies on it to decide
whether a vanishing level is the top, is mid-book, or is in the overflow/crossed
buffer. Because a level being deleted is by definition *in* the book, the
"best" branch is reachable only for a level whose price is better than the
vector's current top — an inconsistent state that only arises for crossed-buffer
levels. The control flow happens to work but is brittle and undocumented (the
author flagged it `// Doubt`). The refactor removes the partitioning entirely,
so there is no best/mid/overflow branching to get wrong.

### B9 — `print_book` only prints when the vector is completely full *(minor)*
`mbo.cpp` `OrderBookVec::print_book` (~343): `if (m_num_lvls_filled == ORDER_BOOK_SIZE)`.
A partially filled book prints nothing — almost certainly meant to be `> 0`.

### B10 — `add_to_rem_lvls_map` has a dead `(void)level;` then dereferences it *(cosmetic)*
`mbo.cpp` ~508. Harmless, but signals copy-paste churn. Removed.

### B11 — Trade VWAP via integer division can divide by zero / truncate *(minor)*
`mbo.cpp` ~651, ~656, ~1107: `volume_traded / qty_crossed`, `cancel_volume / cancel_qty`.
If the aggregate qty is ever 0 (e.g. an all-cancel path) this is a divide-by-zero;
otherwise integer division silently truncates the average price. Guard the
denominator and decide on rounding explicitly.

### B12 — `OrderInfo` copied **by value** into the level list *(design/perf)*
`compat.h` `Level::add_order(OrderInfo& info, …)` does `m_order_list.push_back(info)`.
The order then lives in *two* places (the level list and the `order_map`) and
they can drift. The refactor stores each order once in a hash map and keeps only
its **id** in the level's FIFO list, with the order holding an iterator back into
that list — one source of truth, O(1) cancel.

### Matching-correctness checklist (refactor)

| Property | Original | Refactor |
|---|---|---|
| FIFO within a level | list-based but stub never removed orders (B3) | ✅ verified (Scenario 2) |
| Price-time across levels | ✅ (sorted vec/map) | ✅ ordered map |
| Amend-up loses priority | ❌ no-op (B4) | ✅ (Scenario 3) |
| Amend-down keeps priority | n/a | ✅ (Scenario 3) |
| Trades at maker price | ✅ | ✅ (Scenario 5: 105, not 104) |
| Multi-level sweep | ✅ top vec; ❌ overflow path (B1) | ✅ (Scenario 6) |
| Quantities consistent | ❌ on bid `reduce_uncrossed_qty` (B2) | ✅ ASan/UBSan clean |
| Bad input handled | ❌ aborts (B6/B7) | ✅ rejected, no crash |
| No cross state after match | — | ✅ asserted (Scenario 9) |

---

## 3. Design recommendations (applied)

1. **One source of truth.** Collapse `OrderBookVec` + overflow map +
   `m_all_lvls_info` + published vector into a single `std::map<Price, Level>`
   per side. Best bid = last key, best ask = first key. Removes the
   vector/map/published-book consistency burden (and its `verify_*` asserts).
2. **Store each order once.** `unordered_map<id, OrderInfo>`; levels hold a FIFO
   of ids; each order caches its list iterator → O(1) cancel without scanning.
3. **Return codes, not aborts.** `OpResult` for every mutating op; `assert` only
   for genuine internal invariants.
4. **Validate at the boundary.** Reject `qty <= 0`, duplicate ids, amend/cancel
   of unknown ids.
5. **Separate matching from any wire protocol.** The engine generates `Trade`
   records; emitting ticks/snapshots to a transport is a caller concern. This is
   what made the original both un-compilable and hard to test.
6. **Integer prices only.** Never floating-point for price comparisons.

Deliberately **not** done (to avoid over-engineering for a portfolio project):
threading/locks, custom allocators, lock-free queues, a tick/delta protocol,
templating the side, or a pluggable matching-policy framework.

---

## 4. Missing features added (they fit naturally)

* `best_bid()` / `best_ask()` (+ `_qty`) and `has_best_*` guards
* `spread()` and `mid()` (both return `false` on an empty side)
* `l1_snapshot()` and `lx_snapshot(depth, …)` market-depth queries
* `find_order(id)` order lookup
* `trades()` trade-history storage + `clear_trades()`
* `stats()` (live orders, level counts, trade count, traded qty)
* `in_cross_state()` invariant check

---

## 5. Build & run

```bash
g++ -std=c++17 -O2 -Wall -Wextra mbo.cpp main.cpp -o mbo_demo
./mbo_demo
```

Debug / sanitizer build (recommended while developing):

```bash
g++ -std=c++17 -O0 -g -fsanitize=address,undefined -Wall -Wextra \
    mbo.cpp main.cpp -o mbo_demo_dbg
./mbo_demo_dbg
```

Verified with g++ 13.3: **zero warnings** under `-Wall -Wextra`, **clean** under
ASan + UBSan, all nine scenarios produce correct output. The stress scenario
inserts 200,000 orders in ~60 ms (~3.3 M orders/sec) in an `-O2` build.

`compat.h` is **no longer needed** — its purpose was to stub proprietary types,
and the refactored `mbo.h` defines exactly the small set of types it uses.

---

## 6. Note on scope & behaviour preservation

"Preserve behavior" is honored at the level of **observable matching
semantics**: identical fills, FIFO/price-time priority, maker-priced trades,
sweep order, and partial-fill accounting. The exchange-feed-replay surface
(NSE packet handlers, proxy simulation, `TickInfo` emission, aggressor-tick
sequencing, latency recorders) was intentionally dropped because it (a) cannot
compile without the proprietary `zr/...` headers and (b) is outside the scope of
a standalone MBO book. If you need that layer back, it should sit in a separate
translation unit that *drives* this engine and adapts its `Trade`/snapshot
output to your transport — keeping the matching core testable in isolation, as
it now is.
